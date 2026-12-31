import test from 'node:test';
import assert from 'node:assert/strict';
import { encode, decode } from '@msgpack/msgpack';
import { IObjectClient, SubscribeFlags } from '../dist/index.js';

// Deliver a change in the very same turn as the acknowledgement, before
// continuations after await get a chance to register a handler.
class Socket {
  requests = [];
  constructor() {
    queueMicrotask(() => this.onopen({}));
  }
  deliver(frame) {
    this.onmessage({ data: encode(frame) });
  }
  send(bytes) {
    const request = decode(bytes);
    this.requests.push(request);
    const { id, op, addr, flags, channel } = request;
    if (op === 'Connect') return this.deliver({ id, ok: true, root: 1 });
    if (op === 'CancelEvent') return this.deliver({ id, ok: true });
    assert.equal(op, 'SubscribeChannel');
    if (channel === 'bad') {
      this.deliver({ id, ok: false, error: { code: 'OperationFailed', message: 'read failed' } });
      return;
    }
    const initial = flags & SubscribeFlags.SyncOnInit ? { data: new Uint8Array() } : {};
    this.deliver({ id, ok: true, subscription: id, ...initial });
    const change = { event: 'DataChannelChanged', subscription: id, addr, channel, data: Uint8Array.of(7) };
    this.deliver({ ...change, channel: 'different' });
    this.deliver(change);
  }
  close() {}
}

async function connected(t) {
  let socket;
  class TestSocket extends Socket { constructor() { super(); socket = this; } }
  const client = await IObjectClient.connect('ws://test', { domain: 'test', WebSocket: TestSocket });
  t.after(() => client.close());
  return { root: client.root, socket };
}

test('default snapshot, including zero bytes, precedes back-to-back updates', async t => {
  const { root, socket } = await connected(t);
  const values = [];
  const sub = await root.subscribeChannel('state', bytes => values.push([...bytes]));
  assert.deepEqual(values, [[], [7]]);
  assert.equal(socket.requests.at(-1).flags, SubscribeFlags.SyncOnInit);
  await sub.cancel();
  await sub.cancel();
  assert.equal(socket.requests.filter(q => q.op === 'CancelEvent').length, 1);
  socket.deliver({ event: 'DataChannelChanged', subscription: sub.id, addr: 1, channel: 'state', data: Uint8Array.of(9) });
  assert.equal(values.length, 2);
});

test('explicit zero and combined flags survive the wire', async t => {
  const { root, socket } = await connected(t);
  const lengths = [];
  for (const flags of [SubscribeFlags.None, SubscribeFlags.Default | SubscribeFlags.SyncOnInit]) {
    const sub = await root.subscribeChannel('state', bytes => lengths.push(bytes.length), flags);
    assert.equal(socket.requests.at(-1).flags, flags);
    await sub.cancel();
  }
  assert.deepEqual(lengths, [1, 0, 1]);
});

test('invalid flags never subscribe and an initial handler failure cancels remotely', async t => {
  const { root, socket } = await connected(t);
  for (const flags of [2, -1, 1.25, 2 ** 32, true, null]) {
    await assert.rejects(root.subscribeChannel('state', () => {}, flags), { code: 'MalformedMessage' });
  }
  assert.equal(socket.requests.length, 1);
  await assert.rejects(root.subscribeChannel('bad', () => {}), { code: 'OperationFailed' });
  let calls = 0;
  await assert.rejects(root.subscribeChannel('state', () => { ++calls; throw Error('UI failed'); }), /UI failed/);
  assert.equal(calls, 1);
  assert.equal(socket.requests.at(-1).op, 'CancelEvent');
});

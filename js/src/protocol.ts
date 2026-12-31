/**
 * 协议类型定义。协议承诺所有无符号整数（id / addr / subscription）不超过 2^53，
 * 因此 JS `number` 即可无损承载，无需 BigInt。
 */

/** 对象标识 addr：对象指针的数值形式，同对象跨会话同值；0 为无效哨兵。 */
export type Addr = number;

/** 订阅 ID：会话内唯一，客户端据此精确分发事件帧。 */
export type SubscriptionId = number;

/** 请求 ID：客户端自选，会话内唯一即可，用于关联响应。 */
export type RequestId = number;

/** 通道订阅标志，可用 | 组合。None 显式关闭首次同步。 */
const syncOnInit = 1 << 0;
export const SubscribeFlags = Object.freeze({
  None: 0,
  SyncOnInit: syncOnInit,
  Default: syncOnInit,
});
export type SubscribeFlags = number;
export type ChannelHandler = (data: Uint8Array) => void;

/** 握手和会话操作。 */
export type Op =
  | "Connect"
  | "GetChildItem"
  | "GetChildren"
  | "Describe"
  | "ReadData"
  | "WriteData"
  | "Invoke"
  | "SubscribeEvent"
  | "SubscribeChannel"
  | "CancelEvent"
  | "Close";

/**
 * 下行事件帧。
 * `data` 来自事件直接载荷或通道变化时的读取快照。空字节合法。
 * 通道通知缺少快照时客户端可主动 ReadData。
 */
export interface IObjectEvent {
  event: string;
  subscription: SubscriptionId;
  addr: Addr;
  channel: string;
  data?: Uint8Array;
}

export type EventHandler = (event: IObjectEvent) => void;

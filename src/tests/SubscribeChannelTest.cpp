#include "TestCheck.hpp"
#include <iobject/Runtime.hpp>
#include <memory>
#include <stdexcept>

namespace {
using namespace iobject;
using Node = std::unique_ptr<IRuntimeObject>;

struct State {
    std::uint8_t value = 0;
    mutable int reads = 0;
    int writes = 0;
    bool readable = true;
    bool writable = true;
    bool throws = false;

    bool ReadData(DataChannelView key, DataReceiver out) const {
        ++reads;
        if (throws) throw std::runtime_error("read failed");
        if (!readable) return false;
        if (key == "empty") out({});
        else if (key == "state" || key == "replica") out(ByteView(&value, 1));
        else return false;
        return true;
    }
    bool WriteData(DataChannelView key, ByteInput bytes) {
        if (!writable) return false;
        if (key == "empty") TEST_CHECK(bytes.empty());
        else if (key == "state" || key == "replica") {
            TEST_CHECK(bytes.size() == 1);
            value = bytes[0];
        } else return false;
        ++writes;
        return true;
    }
};

void change(IRuntimeObject& node) {
    node.Publish(RuntimeEventTypes::DataChannelChanged, Runtime::make<DataChannelChangedEventData>("state"), true);
}
} // namespace

int main() {
    using F = SubscribeFlags;
    static_assert((F::None | F::SyncOnInit) == F::Default);
    static_assert((F::Default & F::SyncOnInit) != F::None);
    State source{42}, first, second, downstream;
    Node a(Runtime::fromPtr(&source, false)), b(Runtime::fromPtr(&first, false));
    Node c(Runtime::fromPtr(&second, false)), d(Runtime::fromPtr(&downstream, false));
    auto ab = b->SubscribeChannel(a.get(), "state");
    TEST_CHECK(ab.IsActive() && first.value == 42 && first.writes == 1);
    auto cd = SubscribeChannel(c.get(), "replica", d.get(), "state", F::None);
    TEST_CHECK(cd.IsActive() && !second.reads && !downstream.writes);
    auto ac = c->SubscribeChannel(a.get(), "state", "replica");
    TEST_CHECK(ac.IsActive() && second.value == 42 && downstream.value == 42);
    TEST_CHECK(first.writes == 1 && downstream.writes == 1 && source.reads == 2);
    source.value = 23;
    change(*a);
    TEST_CHECK(first.value == 23 && downstream.value == 23 && downstream.writes == 2);
    ac.Cancel();
    source.value = 24;
    change(*a);
    TEST_CHECK(second.value == 23 && downstream.writes == 2);
    auto flags = F::None;
    flags |= F::SyncOnInit;
    flags &= F::Default;
    Node ptr(Runtime::makePointer(a.get())), target(Runtime::makePointer(c.get()));
    auto rebound = target->SubscribeChannel(ptr.get(), "state", "replica", flags);
    TEST_CHECK(rebound.IsActive() && downstream.value == 24);
    rebound.Cancel();
    auto empty = SubscribeChannel(ptr.get(), "empty", target.get(), "empty");
    TEST_CHECK(empty.IsActive());
    empty.Cancel();

    const int prior = second.writes;
    TEST_CHECK(!c->SubscribeChannel(a.get(), "state", static_cast<F>(2)).IsActive());
    TEST_CHECK(!c->SubscribeChannel(a.get(), "state", "").IsActive());
    source.readable = false;
    TEST_CHECK(!c->SubscribeChannel(a.get(), "state").IsActive());
    auto later = c->SubscribeChannel(a.get(), "state", F::None);
    TEST_CHECK(later.IsActive() && second.writes == prior);
    source.readable = true;
    second.writable = false;
    TEST_CHECK(!c->SubscribeChannel(a.get(), "state").IsActive());
    second.writable = true;
    source.throws = true;
    try {
        auto failed = c->SubscribeChannel(a.get(), "state");
        TEST_CHECK(false);
    } catch (const std::runtime_error&) {}
    source.throws = false;
    change(*a);
    TEST_CHECK(second.writes == prior + 1);
    later.Cancel();

    // The source is already on the initial path. A reverse link must not write it back.
    auto reverse = a->SubscribeChannel(c.get(), "state", F::None);
    auto forward = c->SubscribeChannel(a.get(), "state");
    TEST_CHECK(forward.IsActive() && reverse.IsActive() && source.writes == 0);
    c->Release();
    TEST_CHECK(!forward.IsActive() && !reverse.IsActive() && !cd.IsActive());
    TEST_CHECK(ab.IsActive());
}

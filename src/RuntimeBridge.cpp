#include <iobject/RuntimeBridge.hpp>

#include <iobject/Runtime.hpp>

#include <map>
#include <utility>

namespace iobject {

namespace {
std::optional<std::vector<std::uint8_t>> snapshot(const IRuntimeObject& source, DataChannelView channel) {
    std::vector<std::uint8_t> bytes;
    std::size_t calls = 0;
    const bool ok = source.ReadData(channel, [&](ByteView value) {
        if (++calls == 1 && !value.empty()) bytes.assign(value.begin(), value.end());
    });
    if (!ok || calls != 1) return std::nullopt;
    return bytes;
}
} // namespace

struct RuntimeSession::Impl {
    struct EventEntry {
        IRuntimeObject* source = nullptr;
        RuntimeSubscription subscription;
        RuntimeEventType type;
    };

    IRuntimeObject* rootAnchor = nullptr;  // 非拥有，由 RuntimeDomain 持有。
    RemoteObjectHandle rootHandle = 0;     // 构造时登记的根锚点句柄。
    IRuntimeObject* relay = nullptr;       // 拥有：会话的中继订阅节点。
    RemoteEventCallback onImplicitEvent;   // 会话级强制通知（subscription=0）。
    bool open = true;
    std::uint64_t nextSubscriptionId = 1;
    std::map<IRuntimeObject*, RemoteObjectHandle> handlesByObject;
    std::map<RemoteObjectHandle, IRuntimeObject*> objectsByHandle;
    std::map<IRuntimeObject*, RuntimeSubscription> releaseWatchByObject;
    std::map<std::uint64_t, EventEntry> eventSubscriptions;

    // 句柄取对象指针的数值形式：同一对象在任何会话中都是同一 addr；
    // 未在本会话登记的 addr 不可用，登记关系仍由句柄表与 Released 失效监视管理。
    RemoteObjectHandle registerObject(IRuntimeObject* object) {
        if (!open || object == nullptr) {
            return 0;
        }
        const auto found = handlesByObject.find(object);
        if (found != handlesByObject.end()) {
            return found->second;
        }

        // 监视 Released：对象退出 IRuntimeObject 系统后句柄立即失效，
        // 并在没有客户端显式订阅 Released 时强制推送一帧隐式通知。
        // 先建立订阅并验证成功，再统一登记三张表；订阅失败则不登记句柄，避免失去失效保护。
        RuntimeSubscription watch = relay->SubscribeEvent(
            object, RuntimeEventTypes::Released,
            [this, object](const RuntimeObjectEvent&) {
                const auto found = handlesByObject.find(object);
                const RemoteObjectHandle handle =
                    found == handlesByObject.end() ? 0 : found->second;
                const bool hasExplicit =
                    hasActiveEventSubscription(object, RuntimeEventTypes::Released);
                invalidate(object);
                if (handle == 0 || hasExplicit || !onImplicitEvent) {
                    return;
                }
                // 隐式通知是尽力而为：传输异常不得破坏本地对象释放路径。
                try {
                    RemoteEventMessage message;
                    message.source = handle;
                    message.type = RuntimeEventTypes::Released;
                    onImplicitEvent(message);
                } catch (...) {
                }
            });
        if (!watch.IsActive()) {
            return 0;
        }

        const RemoteObjectHandle handle = reinterpret_cast<std::uint64_t>(object);
        handlesByObject.emplace(object, handle);
        objectsByHandle.emplace(handle, object);
        releaseWatchByObject.emplace(object, std::move(watch));
        return handle;
    }

    /// 判断该对象上是否已有指定类型的活动远程订阅（用于隐式 Released 去重）。
    std::uint64_t storeSubscription(IRuntimeObject* source, RuntimeSubscription subscription,
                                    RuntimeEventTypeView type) {
        if (!subscription.IsActive()) return 0;
        const auto id = nextSubscriptionId++;
        eventSubscriptions.emplace(id, EventEntry{source, std::move(subscription), RuntimeEventType(type)});
        return id;
    }

    bool hasActiveEventSubscription(IRuntimeObject* source,
                                    RuntimeEventTypeView type) const noexcept {
        for (const auto& [id, entry] : eventSubscriptions) {
            if (entry.source == source && entry.type == type && entry.subscription.IsActive()) {
                return true;
            }
        }
        return false;
    }

    IRuntimeObject* resolve(RemoteObjectHandle handle) const {
        if (!open) {
            return nullptr;
        }
        const auto found = objectsByHandle.find(handle);
        return found == objectsByHandle.end() ? nullptr : found->second;
    }

    void invalidate(IRuntimeObject* object) noexcept {
        const auto found = handlesByObject.find(object);
        if (found == handlesByObject.end()) {
            return;
        }
        objectsByHandle.erase(found->second);
        handlesByObject.erase(found);
        releaseWatchByObject.erase(object);  // 析构 RuntimeSubscription，幂等 Cancel。
        // 注意：此处不得抹除 eventSubscriptions 中该对象的订阅。
        // 本回调运行在 Released 同步派发期间，提前抹除会让远程端收不到 Released；
        // 内核在 Released 投递后会自动解除源侧订阅，残留条目变为不活跃，
        // 由 CancelEvent/close 时清理，安全无害。
    }

    void close() noexcept {
        if (!open) {
            return;
        }
        open = false;
        eventSubscriptions.clear();    // 句柄析构自动 Cancel。
        releaseWatchByObject.clear();
        handlesByObject.clear();
        objectsByHandle.clear();
        if (relay != nullptr) {
            relay->Release();
            delete relay;
            relay = nullptr;
        }
    }
};

RuntimeSession::RuntimeSession(IRuntimeObject* rootAnchor, IRuntimeObject* relay,
                               RemoteEventCallback onImplicitEvent)
    : impl_(std::make_unique<Impl>()) {
    impl_->rootAnchor = rootAnchor;
    impl_->relay = relay;
    impl_->onImplicitEvent = std::move(onImplicitEvent);
    impl_->rootHandle = impl_->registerObject(rootAnchor);
}

RuntimeSession::~RuntimeSession() {
    impl_->close();
}

RemoteObjectHandle RuntimeSession::ResolveRootChild(const std::string& path) {
    if (!impl_->open) {
        return 0;
    }
    return impl_->registerObject(impl_->rootAnchor->GetChildItem(path));
}

RemoteObjectHandle RuntimeSession::ResolveChild(RemoteObjectHandle handle, const std::string& path) {
    IRuntimeObject* object = impl_->resolve(handle);
    return object == nullptr ? 0 : impl_->registerObject(object->GetChildItem(path));
}

DescriptionPtr RuntimeSession::Describe(RemoteObjectHandle handle) const {
    const auto* object = impl_->resolve(handle);
    return object ? object->Describe() : nullptr;
}

bool RuntimeSession::ReadData(RemoteObjectHandle handle, DataChannelView channel,
                              DataReceiver receiver) const {
    IRuntimeObject* object = impl_->resolve(handle);
    return object != nullptr && object->ReadData(channel, std::move(receiver));
}

bool RuntimeSession::WriteData(RemoteObjectHandle handle, DataChannelView channel, ByteInput data) {
    IRuntimeObject* object = impl_->resolve(handle);
    return object != nullptr && object->WriteData(channel, data);
}

bool RuntimeSession::Invoke(RemoteObjectHandle handle, MethodView method, ByteInput args,
                            DataReceiver result) {
    IRuntimeObject* object = impl_->resolve(handle);
    return object != nullptr && object->Invoke(method, args, std::move(result));
}

std::vector<std::pair<std::string, RemoteObjectHandle>>
RuntimeSession::GetChildren(RemoteObjectHandle handle) {
    std::vector<std::pair<std::string, RemoteObjectHandle>> children;
    IRuntimeObject* object = impl_->resolve(handle);
    if (object == nullptr) {
        return children;
    }
    const RuntimeChildList childList = object->GetChildren();
    children.reserve(childList.size());
    for (const RuntimeChildView& child : childList) {
        const RemoteObjectHandle childHandle = impl_->registerObject(child.object);
        if (childHandle != 0) {
            children.emplace_back(child.name, childHandle);
        }
    }
    return children;
}

std::uint64_t RuntimeSession::SubscribeEvent(RemoteObjectHandle handle, RuntimeEventTypeView type,
                                             RemoteEventCallback callback) {
    if (!impl_->open || !callback) {
        return 0;
    }
    IRuntimeObject* source = impl_->resolve(handle);
    if (source == nullptr) {
        return 0;
    }

    RuntimeSubscription subscription = impl_->relay->SubscribeEvent(
        source, type,
        [handle, callback = std::move(callback)](const RuntimeObjectEvent& event) {
            RemoteEventMessage message;
            message.source = handle;
            message.type = event.type;
            if (event.data != nullptr) {
                if (const DataChannelChangedEventData* changed =
                        event.data->As<DataChannelChangedEventData>()) {
                    message.channel = changed->channel;
                } else if (const EventPayloadData* payload =
                        event.data->As<EventPayloadData>()) {
                    message.data = payload->bytes;
                }
            }
            // 数据快照：通道变化通知在派发窗口内同步读取源对象；读失败则不携带 data。
            if (!message.channel.empty() && event.source != nullptr) {
                message.data = snapshot(*event.source, message.channel);
            }
            callback(message);
        });
    return impl_->storeSubscription(source, std::move(subscription), type);
}

RemoteChannelSubscription RuntimeSession::SubscribeChannel(RemoteObjectHandle handle, DataChannelView channel,
                                                            RemoteEventCallback callback, SubscribeFlags flags) {
    auto* source = impl_->resolve(handle);
    if (!source || !callback || channel.empty() || !IsValidSubscribeFlags(flags)) return {};
    constexpr auto type = RuntimeEventTypes::DataChannelChanged;
    auto subscription = impl_->relay->SubscribeEvent(
        source, type, [handle, key = DataChannel(channel), callback = std::move(callback)](const RuntimeObjectEvent& e) {
            const auto* changed = e.data ? e.data->As<DataChannelChangedEventData>() : nullptr;
            if (!changed || changed->channel != key || !e.source) return;
            // Filter before ReadData, including when another channel is expensive to read.
            auto data = snapshot(*e.source, key);
            if (data) callback({handle, e.type, key, std::move(data)});
        });
    if (!subscription.IsActive()) return {};
    RemoteChannelSubscription result;
    if ((flags & SubscribeFlags::SyncOnInit) != SubscribeFlags::None) {
        result.initial = snapshot(*source, channel);
        if (!result.initial || !subscription.IsActive()) return {};
    }
    result.id = impl_->storeSubscription(source, std::move(subscription), type);
    return result;
}

void RuntimeSession::CancelEvent(std::uint64_t subscriptionId) noexcept {
    impl_->eventSubscriptions.erase(subscriptionId);  // 句柄析构自动 Cancel。
}

void RuntimeSession::Close() noexcept {
    impl_->close();
}

bool RuntimeSession::IsOpen() const noexcept {
    return impl_->open;
}

RemoteObjectHandle RuntimeSession::RootObject() const noexcept {
    return impl_->open ? impl_->rootHandle : 0;
}

bool RuntimeSession::HasObject(RemoteObjectHandle handle) const noexcept {
    return impl_->open
        && impl_->objectsByHandle.find(handle) != impl_->objectsByHandle.end();
}

std::unique_ptr<RuntimeSession> RuntimeBridgeRoot::OpenSession(
    RemoteEventCallback onImplicitEvent) {
    if (rootAnchor_ == nullptr) {
        return nullptr;
    }
    // 用 unique_ptr 守护 relay：RuntimeSession 构造抛异常时自动回收，避免泄漏。
    std::unique_ptr<IRuntimeObject> relayGuard(Runtime::make());
    return std::unique_ptr<RuntimeSession>(
        new RuntimeSession(rootAnchor_, relayGuard.release(), std::move(onImplicitEvent)));
}

} // namespace iobject

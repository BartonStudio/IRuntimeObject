#include <iobject/RuntimeBridgeProtocol.hpp>

#include <iobject/RuntimeBridge.hpp>
#include "DescriptionProtocol.hpp"

#include <msgpack11.hpp>

#include <cstdint>
#include <limits>
#include <set>
#include <string>
#include <utility>

namespace iobject {
namespace {

using msgpack11::MsgPack;

constexpr std::size_t MaxMessageSize = 1024 * 1024;  // 协议建议的单条消息上限 1 MiB。

// msgpack11 按宽度区分整数类型；int64_value 对所有整数类型可用（已核实源码 static_cast）。
// 协议承诺数值不超过 2^53，int64 范围足够；负数拒绝。
bool asUint64(const MsgPack& value, std::uint64_t& out) {
    if (!(value.type() & MsgPack::INT)) {
        return false;
    }
    const std::int64_t signedValue = value.int64_value();
    if (signedValue < 0) {
        return false;
    }
    out = static_cast<std::uint64_t>(signedValue);
    return true;
}

bool asString(const MsgPack& value, std::string& out) {
    if (!value.is_string()) {
        return false;
    }
    out = value.string_value();
    return true;
}

MsgPack okResponse(std::uint64_t id, MsgPack::object fields = {}) {
    MsgPack::object object{{"id", MsgPack(id)}, {"ok", MsgPack(true)}};
    for (auto& [key, value] : fields) {
        object.emplace(key, std::move(value));
    }
    return MsgPack(std::move(object));
}

MsgPack errorResponse(std::uint64_t id, const char* code, const std::string& message) {
    return MsgPack(MsgPack::object{
        {"id", MsgPack(id)},
        {"ok", MsgPack(false)},
        {"error", MsgPack(MsgPack::object{
            {"code", MsgPack(code)},
            {"message", MsgPack(message)}})}});
}

} // namespace

struct RuntimeBridgePeer::Impl {
    RuntimeBridgeRoot* bridgeRoot = nullptr;  // 非拥有。
    std::string domain;
    RuntimeBridgePeer::SendCallback send;
    std::unique_ptr<RuntimeSession> session;
    std::set<std::uint64_t> subscriptions;
    bool open = true;

    void sendMessage(const MsgPack& message) {
        if (!open || !send) {
            return;
        }
        const std::string frame = message.dump();
        send(ByteView(reinterpret_cast<const std::uint8_t*>(frame.data()), frame.size()));
    }

    /// 下行事件帧。subscription=0 且 implicit=true 表示会话级强制通知（无需客户端订阅）。
    void sendEventFrame(const RemoteEventMessage& message, std::uint64_t subscription,
                        bool implicit = false) {
        MsgPack::object frame{
            {"event", MsgPack(message.type)},
            {"subscription", MsgPack(subscription)},
            {"addr", MsgPack(message.source)},
            {"channel", MsgPack(message.channel)}};
        if (message.data.has_value()) {
            frame.emplace(MsgPack("data"), MsgPack(*message.data));
        }
        if (implicit) {
            frame.emplace(MsgPack("implicit"), MsgPack(true));
        }
        sendMessage(MsgPack(std::move(frame)));
    }

    void close() noexcept {
        if (!open) {
            return;
        }
        open = false;
        subscriptions.clear();
        if (session != nullptr) {
            session->Close();
            session.reset();
        }
    }

    void receive(ByteView message) {
        if (!open) {
            return;
        }
        if (message.size() > MaxMessageSize) {
            sendMessage(errorResponse(0, "MalformedMessage", "消息超过 1 MiB 上限"));
            close();
            return;
        }

        std::string parseError;
        const MsgPack request = MsgPack::parse(
            std::string(reinterpret_cast<const char*>(message.data()), message.size()),
            parseError);
        if (!parseError.empty() || !request.is_object()) {
            sendMessage(errorResponse(0, "MalformedMessage", "消息不是合法的 MessagePack map"));
            return;
        }

        std::uint64_t id = 0;
        if (!asUint64(request["id"], id) || id == 0) {
            sendMessage(errorResponse(0, "MalformedMessage", "缺少合法的 id 字段"));
            return;
        }
        std::string op;
        if (!asString(request["op"], op) || op.empty()) {
            sendMessage(errorResponse(id, "MalformedMessage", "缺少合法的 op 字段"));
            return;
        }

        if (session == nullptr && op != "Connect") {
            sendMessage(errorResponse(id, "SessionNotEstablished", "握手成功前只接受 Connect"));
            return;
        }

        if (op == "Connect") {
            handleConnect(id, request);
        } else if (op == "GetChildItem") {
            handleGetChildItem(id, request);
        } else if (op == "GetChildren") {
            handleGetChildren(id, request);
        } else if (op == "Describe") {
            handleDescribe(id, request);
        } else if (op == "ReadData") {
            handleReadData(id, request);
        } else if (op == "WriteData") {
            handleWriteData(id, request);
        } else if (op == "Invoke") {
            handleInvoke(id, request);
        } else if (op == "SubscribeEvent") {
            handleSubscribeEvent(id, request);
        } else if (op == "SubscribeChannel") {
            handleSubscribeChannel(id, request);
        } else if (op == "CancelEvent") {
            handleCancelEvent(id, request);
        } else if (op == "Close") {
            handleClose(id);
        } else {
            sendMessage(errorResponse(id, "UnknownOp", "未知操作: " + op));
        }
    }

    void handleGetChildItem(std::uint64_t id, const MsgPack& request) {
        std::uint64_t addr = 0;
        std::string childId;
        if (!asUint64(request["addr"], addr) || addr == 0
            || !asString(request["childId"], childId)) {
            sendMessage(errorResponse(id, "MalformedMessage", "缺少合法的 addr 或 childId 字段"));
            return;
        }
        if (childId.empty() || childId.find('.') != std::string::npos) {
            sendMessage(errorResponse(id, "MalformedMessage", "childId 必须是非空单层名称"));
            return;
        }
        if (!session->HasObject(addr)) {
            sendMessage(errorResponse(id, "AddrInvalid", "addr 无效或已失效"));
            return;
        }
        const RemoteObjectHandle child = session->ResolveChild(addr, childId);
        if (child == 0) {
            sendMessage(errorResponse(id, "ObjectNotFound", "子对象不存在: " + childId));
            return;
        }
        sendMessage(okResponse(id, {{"childId", MsgPack(childId)}, {"addr", MsgPack(child)}}));
    }

    void handleGetChildren(std::uint64_t id, const MsgPack& request) {
        std::uint64_t addr = 0;
        if (!asUint64(request["addr"], addr) || addr == 0) {
            sendMessage(errorResponse(id, "MalformedMessage", "缺少合法的 addr 字段"));
            return;
        }
        if (!session->HasObject(addr)) {
            sendMessage(errorResponse(id, "AddrInvalid", "addr 无效或已失效"));
            return;
        }
        const auto children = session->GetChildren(addr);
        MsgPack::array childArray;
        childArray.reserve(children.size());
        for (const auto& [name, childAddr] : children) {
            childArray.push_back(MsgPack(MsgPack::object{
                {"name", MsgPack(name)},
                {"addr", MsgPack(childAddr)}}));
        }
        sendMessage(okResponse(id, {{"children", MsgPack(std::move(childArray))}}));
    }

    void handleDescribe(std::uint64_t id, const MsgPack& request) {
        std::uint64_t addr = 0;
        if (!asUint64(request["addr"], addr) || addr == 0) {
            sendMessage(errorResponse(id, "MalformedMessage", "缺少合法的 addr 字段"));
            return;
        }
        const auto description = session->Describe(addr);
        if (!description) {
            sendMessage(errorResponse(id, "AddrInvalid", "addr 无效或已失效"));
            return;
        }
        sendMessage(okResponse(id, {{"description", detail::encodeDescription(*description)}}));
    }

    void handleReadData(std::uint64_t id, const MsgPack& request) {
        std::uint64_t addr = 0;
        std::string channel;
        if (!asUint64(request["addr"], addr) || addr == 0
            || !asString(request["channel"], channel)) {
            sendMessage(errorResponse(id, "MalformedMessage", "缺少合法的 addr 或 channel 字段"));
            return;
        }
        if (!session->HasObject(addr)) {
            sendMessage(errorResponse(id, "AddrInvalid", "addr 无效或已失效"));
            return;
        }
        MsgPack::binary bytes;
        const bool accepted = session->ReadData(addr, channel, [&bytes](ByteView view) {
            bytes.assign(view.begin(), view.end());
        });
        if (!accepted) {
            sendMessage(errorResponse(id, "OperationFailed", "对象拒绝读取通道: " + channel));
            return;
        }
        sendMessage(okResponse(id, {{"data", MsgPack(std::move(bytes))}}));
    }

    void handleWriteData(std::uint64_t id, const MsgPack& request) {
        std::uint64_t addr = 0;
        std::string channel;
        if (!asUint64(request["addr"], addr) || addr == 0
            || !asString(request["channel"], channel)) {
            sendMessage(errorResponse(id, "MalformedMessage", "缺少合法的 addr 或 channel 字段"));
            return;
        }
        const MsgPack& data = request["data"];
        if (!data.is_binary()) {
            sendMessage(errorResponse(id, "MalformedMessage", "data 字段必须是二进制"));
            return;
        }
        if (!session->HasObject(addr)) {
            sendMessage(errorResponse(id, "AddrInvalid", "addr 无效或已失效"));
            return;
        }
        const MsgPack::binary& bytes = data.binary_items();
        const bool accepted = session->WriteData(
            addr, channel, ByteView(bytes.data(), bytes.size()));
        if (!accepted) {
            sendMessage(errorResponse(id, "OperationFailed", "对象拒绝写入通道: " + channel));
            return;
        }
        sendMessage(okResponse(id));
    }

    void handleInvoke(std::uint64_t id, const MsgPack& request) {
        std::uint64_t addr = 0;
        std::string method;
        if (!asUint64(request["addr"], addr) || addr == 0
            || !asString(request["method"], method) || method.empty()) {
            sendMessage(errorResponse(id, "MalformedMessage", "缺少合法的 addr 或 method 字段"));
            return;
        }
        const MsgPack& args = request["args"];
        if (!args.is_binary()) {
            sendMessage(errorResponse(id, "MalformedMessage", "args 字段必须是二进制"));
            return;
        }
        if (!session->HasObject(addr)) {
            sendMessage(errorResponse(id, "AddrInvalid", "addr 无效或已失效"));
            return;
        }
        const MsgPack::binary& argsBytes = args.binary_items();
        MsgPack::binary result;
        const bool accepted = session->Invoke(
            addr, method, ByteView(argsBytes.data(), argsBytes.size()),
            [&result](ByteView view) {
                result.assign(view.begin(), view.end());
            });
        if (!accepted) {
            sendMessage(errorResponse(id, "OperationFailed", "对象拒绝执行方法: " + method));
            return;
        }
        sendMessage(okResponse(id, {{"result", MsgPack(std::move(result))}}));
    }

    void handleSubscribeEvent(std::uint64_t id, const MsgPack& request) {
        std::uint64_t addr = 0;
        std::string type;
        if (!asUint64(request["addr"], addr) || addr == 0
            || !asString(request["type"], type) || type.empty()) {
            sendMessage(errorResponse(id, "MalformedMessage", "缺少合法的 addr 或 type 字段"));
            return;
        }
        if (!session->HasObject(addr)) {
            sendMessage(errorResponse(id, "AddrInvalid", "addr 无效或已失效"));
            return;
        }

        // 订阅 ID 在 SubscribeEvent 返回后才知道，回调经共享单元读取。
        auto subscriptionCell = std::make_shared<std::uint64_t>(0);
        const std::uint64_t subscription = session->SubscribeEvent(
            addr, type,
            [this, subscriptionCell](const RemoteEventMessage& message) {
                sendEventFrame(message, *subscriptionCell);
            });
        if (subscription == 0) {
            sendMessage(errorResponse(id, "OperationFailed", "订阅失败"));
            return;
        }
        *subscriptionCell = subscription;
        subscriptions.insert(subscription);
        sendMessage(okResponse(id, {{"subscription", MsgPack(subscription)}}));
    }

    void handleSubscribeChannel(std::uint64_t id, const MsgPack& request) {
        std::uint64_t addr = 0;
        std::string channel;
        std::uint64_t bits = static_cast<std::uint32_t>(SubscribeFlags::Default);
        const bool hasFlags = request.object_items().count("flags") != 0;
        if (!asUint64(request["addr"], addr) || !addr || !asString(request["channel"], channel) || channel.empty()
            || (hasFlags && !asUint64(request["flags"], bits)) || bits > (std::numeric_limits<std::uint32_t>::max)()
            || !IsValidSubscribeFlags(static_cast<SubscribeFlags>(bits))) {
            sendMessage(errorResponse(id, "MalformedMessage", "通道订阅的 addr、channel 或 flags 无效"));
            return;
        }
        if (!session->HasObject(addr)) {
            sendMessage(errorResponse(id, "AddrInvalid", "addr 无效或已失效"));
            return;
        }

        // A ReadData hook can publish reentrantly. Do not emit a subscription=0
        // event or let a change overtake the response carrying the initial value.
        struct Delivery {
            std::uint64_t id = 0;
            std::vector<RemoteEventMessage> pending;
        };
        auto delivery = std::make_shared<Delivery>();
        auto result = session->SubscribeChannel(addr, channel,
            [this, delivery](const RemoteEventMessage& message) {
                if (delivery->id) sendEventFrame(message, delivery->id);
                else delivery->pending.push_back(message);
            }, static_cast<SubscribeFlags>(bits));
        if (!result.id) {
            sendMessage(errorResponse(id, "OperationFailed", "通道订阅或初始读取失败"));
            return;
        }
        subscriptions.insert(result.id);
        MsgPack::object fields{{"subscription", MsgPack(result.id)}};
        if (result.initial) fields.emplace("data", MsgPack(std::move(*result.initial)));
        sendMessage(okResponse(id, std::move(fields)));
        delivery->id = result.id;
        for (const auto& message : delivery->pending) {
            if (!subscriptions.contains(result.id)) break;
            sendEventFrame(message, result.id);
        }
        delivery->pending.clear();
    }

    void handleCancelEvent(std::uint64_t id, const MsgPack& request) {
        std::uint64_t subscription = 0;
        if (!asUint64(request["subscription"], subscription) || subscription == 0) {
            sendMessage(errorResponse(id, "MalformedMessage", "缺少合法的 subscription 字段"));
            return;
        }
        if (subscriptions.erase(subscription) == 0) {
            sendMessage(errorResponse(id, "SubscriptionInvalid", "订阅无效或已取消"));
            return;
        }
        session->CancelEvent(subscription);
        sendMessage(okResponse(id));
    }

    void handleConnect(std::uint64_t id, const MsgPack& request) {
        if (session != nullptr) {
            // 页面刷新（webview reload）会带着全新的前端上下文重新握手：
            // 旧 session 早已随旧页面消亡，这里重置后按正常流程建立新会话，
            // 而不是报错拒绝（否则刷新后整条链路都无法使用）。
            subscriptions.clear();
            session->Close();
            session.reset();
        }
        std::string domain;
        if (!asString(request["domain"], domain) || domain.empty()) {
            sendMessage(errorResponse(id, "MalformedMessage", "缺少合法的 domain 字段"));
            return;
        }
        if (domain != this->domain) {
            sendMessage(errorResponse(id, "DomainNotFound", "域不存在: " + domain));
            close();
            return;
        }
        session = bridgeRoot->OpenSession([this](const RemoteEventMessage& message) {
            sendEventFrame(message, 0, true);
        });
        if (session == nullptr || session->RootObject() == 0) {
            session.reset();
            sendMessage(errorResponse(id, "OperationFailed", "桥接不可用"));
            return;
        }
        sendMessage(okResponse(id, {{"root", MsgPack(session->RootObject())}}));
    }

    void handleClose(std::uint64_t id) {
        sendMessage(okResponse(id));
        close();
    }
};

RuntimeBridgePeer::RuntimeBridgePeer(RuntimeBridgeRoot& bridgeRoot, std::string domain,
                                     SendCallback send)
    : impl_(std::make_unique<Impl>()) {
    impl_->bridgeRoot = &bridgeRoot;
    impl_->domain = std::move(domain);
    impl_->send = std::move(send);
}

RuntimeBridgePeer::~RuntimeBridgePeer() {
    impl_->close();
}

void RuntimeBridgePeer::ReceiveMessage(ByteView message) {
    impl_->receive(message);
}

void RuntimeBridgePeer::Close() noexcept {
    impl_->close();
}

bool RuntimeBridgePeer::IsOpen() const noexcept {
    return impl_->open;
}

std::string PeekConnectDomain(ByteView message) {
    // 供传输层在握手前做路由：只提取 Connect 请求的 domain，不建立会话、不触碰对象树。
    std::string parseError;
    const MsgPack request = MsgPack::parse(
        std::string(reinterpret_cast<const char*>(message.data()), message.size()), parseError);
    if (!parseError.empty() || !request.is_object()) {
        return {};
    }
    std::string op;
    if (!asString(request["op"], op) || op != "Connect") {
        return {};
    }
    std::string domain;
    if (!asString(request["domain"], domain)) {
        return {};
    }
    return domain;
}

} // namespace iobject

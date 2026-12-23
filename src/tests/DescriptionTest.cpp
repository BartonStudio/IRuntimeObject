#include "TestCheck.hpp"

#include <iobject/Runtime.hpp>
#include <iobject/RuntimeBridge.hpp>
#include <iobject/RuntimeBridgeProtocol.hpp>
#include <iobject/RuntimeDomain.hpp>
#include <msgpack11.hpp>

#include <memory>
#include <stdexcept>

namespace {
struct Described {
    static inline int registrations = 0;
    static void RegisterDescription(iobject::DescriptionBuilder& d) {
        using namespace iobject::schema;
        ++registrations;
        d.TypeId("test.counter").Name("Counter").Summary("计数器").Version("2").Tag("test");
        d.Channel("value", "当前值", iobject::ChannelAccess::ReadWrite, MsgPack(Ref("Count")))
            .notification = "value";
        d.Type("Count", Type("uint32").Range(0, 100));
        d.Method("Reset", "归零", Void(), Void(), "command");
        d.Method("Partial", "仅说明");
        d.Method("Set", "修改", Json(Object({{"count", Ref("Count")},
                  {"label", Type("string").Optional().Default("default")}})), MsgPack(Array(Ref("Count"))));
        d.Event("value", "已更新", MsgPack(Ref("Count")));
        d.Capability("custom.counter", 3, {{"clear", "Reset"}})
            .extensions["correlation"] = iobject::MetadataValue::List{"a", "b"};
        d.Extension("vendor", iobject::MetadataValue::Map{{"enabled", true}, {"count", 42}});
    }
};

template<class Fn> void rejects(Fn fn) {
    try { fn(); } catch (const std::logic_error&) { return; }
    TEST_CHECK(false);
}
} // namespace

int main() {
    using namespace iobject;
    using msgpack11::MsgPack;
    using Node = std::unique_ptr<IRuntimeObject>;
    DescriptionPtr snapshot;
    {
        Described value;
        Node a(Runtime::make<Described>()), b(Runtime::ref(value));
        Node c(Runtime::share(std::make_shared<Described>())), d(Runtime::fromPtr(&value));
        snapshot = a->Describe();
        TEST_CHECK(snapshot && b->Describe() == snapshot && c->Describe() == snapshot && d->Describe() == snapshot);
        TEST_CHECK(Described::registrations == 1);
        TEST_CHECK(snapshot->FindChannel("value") && snapshot->FindEvent("value"));
        TEST_CHECK(snapshot->FindMethod("Partial") && !snapshot->FindMethod("Partial")->args);
        TEST_CHECK(!snapshot->FindMethod("missing"));
        TEST_CHECK(snapshot->FindCapability("custom.counter")->version == 3);
        TEST_CHECK(!a->ReadData("value", [](ByteView) {})); // 声明不授予行为
        struct Plain {};
        Node pure(Runtime::make()), plain(Runtime::make<Plain>());
        TEST_CHECK(plain->Describe() && pure->Describe()->methods.empty());
        std::unique_ptr<IRuntimeObjectPointer> ptr(Runtime::makePointer());
        TEST_CHECK(!ptr->Describe());
        TEST_CHECK(ptr->Bind(a.get()) && ptr->Describe() == snapshot);
        TEST_CHECK(ptr->Bind(pure.get()) && ptr->Describe()->name.empty());
        pure->Release();
        TEST_CHECK(!ptr->Describe() && !pure->Describe());
        a->Release();
        TEST_CHECK(!a->Describe());
    }
    TEST_CHECK(snapshot->name == "Counter");
    rejects([] { DescriptionBuilder d; d.Event(""); });
    rejects([] { DescriptionBuilder d; d.Method("A"); d.Method("A"); });
    rejects([] { DescriptionBuilder d; d.Type("a", schema::Ref("missing")).Build(); });
    rejects([] { DescriptionBuilder d; d.Type("a", schema::Type("int").Range(5, 1)).Build(); });

    RuntimeDomain domain(Runtime::make<Described>(), "demo");
    auto session = domain.BridgeRoot().OpenSession();
    const auto root = session->RootObject();
    TEST_CHECK(session->Describe(root) == snapshot);
    session->Close();
    TEST_CHECK(!session->Describe(root));

    MsgPack reply;
    RuntimeBridgePeer peer(domain.BridgeRoot(), "demo", [&](ByteView bytes) {
        std::string err;
        reply = MsgPack::parse(std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()), err);
        TEST_CHECK(err.empty());
    });
    const auto send = [&](MsgPack::object fields) {
        const auto data = MsgPack(std::move(fields)).dump();
        peer.ReceiveMessage({reinterpret_cast<const std::uint8_t*>(data.data()), data.size()});
    };
    send({{"op", "Describe"}, {"id", 1}, {"addr", root}});
    TEST_CHECK(reply["error"]["code"].string_value() == "SessionNotEstablished");
    send({{"op", "Connect"}, {"id", 2}, {"domain", "demo"}});
    TEST_CHECK(reply["ok"].bool_value());
    send({{"op", "Describe"}, {"id", 3}, {"addr", root}});
    TEST_CHECK(reply["ok"].bool_value() && reply["id"].int64_value() == 3);
    const auto& desc = reply["description"];
    TEST_CHECK(desc["schemaVersion"].int64_value() == 1 && desc["summary"].string_value() == "计数器");
    TEST_CHECK(desc["channels"][0]["read"]["encoding"].string_value() == "msgpack");
    TEST_CHECK(desc["channels"][0]["write"]["typeRef"].string_value() == "Count");
    TEST_CHECK(desc["types"]["Count"]["maximum"].number_value() == 100);
    TEST_CHECK(desc["methods"][0]["args"]["type"].string_value() == "void");
    TEST_CHECK(desc["methods"][1]["args"].is_null());
    TEST_CHECK(!desc["methods"][2]["args"]["fields"]["label"]["required"].bool_value());
    TEST_CHECK(desc["methods"][2]["result"]["items"]["typeRef"].string_value() == "Count");
    TEST_CHECK(desc["events"][0]["payload"]["typeRef"].string_value() == "Count");
    TEST_CHECK(desc["capabilities"][0]["extensions"]["correlation"][1].string_value() == "b");
    TEST_CHECK(desc["extensions"]["vendor"]["count"].int64_value() == 42);
}

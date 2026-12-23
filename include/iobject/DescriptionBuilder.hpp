#pragma once

#include "ObjectDescription.hpp"

namespace iobject {

// 按值组成可嵌套的类型。编码只在通道、参数、返回值、事件载荷的边界指定。
namespace schema {
using Type = DataTypeDescription;
inline Type Object(std::map<std::string, Type> fields = {}) {
    Type t("object");
    t.fields = std::move(fields);
    return t;
}
inline Type Array(Type item) {
    Type t("array");
    t.items = std::make_shared<const Type>(std::move(item));
    return t;
}
inline Type Ref(std::string name) {
    Type t("ref");
    t.typeRef = std::move(name);
    return t;
}
inline Type OneOf(std::vector<Type> options) {
    Type t("oneOf");
    t.alternatives = std::move(options);
    return t;
}
inline DataFormat MsgPack(Type t) { return {"msgpack", std::move(t)}; }
inline DataFormat Json(Type t) { return {"json", std::move(t)}; }
inline DataFormat Void() { return {"", Type("void")}; }
} // namespace schema

// 业务类型可选 static void RegisterDescription(DescriptionBuilder&)。
// 注册只描述公开接口，不执行读写、方法或订阅。成员引用仅供本次登记时立即补充属性。
class DescriptionBuilder final {
public:
    DescriptionBuilder& TypeId(std::string v) { data_.typeId = std::move(v); return *this; }
    DescriptionBuilder& Name(std::string v) { data_.name = std::move(v); return *this; }
    DescriptionBuilder& Summary(std::string v) { data_.summary = std::move(v); return *this; }
    DescriptionBuilder& Version(std::string v) { data_.version = std::move(v); return *this; }
    DescriptionBuilder& Tag(std::string v) { data_.tags.push_back(std::move(v)); return *this; }
    DescriptionBuilder& Extension(std::string key, MetadataValue value);
    DescriptionBuilder& Type(std::string name, DataTypeDescription type);

    ChannelDescription& Channel(std::string name, std::string summary = {},
                                ChannelAccess access = ChannelAccess::Unknown,
                                std::optional<DataFormat> format = {});
    MethodDescription& Method(std::string name, std::string summary = {},
                              std::optional<DataFormat> args = {},
                              std::optional<DataFormat> result = {}, std::string behavior = {});
    EventDescription& Event(std::string name, std::string summary = {},
                            std::optional<DataFormat> payload = {});
    CapabilityDescription& Capability(std::string id, std::uint32_t version,
                                      std::map<std::string, std::string> bindings = {});

    // 重名、无效范围、未定义的类型引用等属于注册错误，抛 std::logic_error。
    DescriptionPtr Build() const;

private:
    ObjectDescription data_;
};

} // namespace iobject

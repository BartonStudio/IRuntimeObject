#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace iobject {

// 可扩展的值只包含数据。描述不保存业务对象地址、回调或序列化库对象。
struct MetadataValue {
    using Map = std::map<std::string, MetadataValue>;
    using List = std::vector<MetadataValue>;
    std::variant<std::monostate, bool, std::int64_t, double, std::string, List, Map> value;

    MetadataValue() = default;
    MetadataValue(bool v) : value(v) {}
    MetadataValue(int v) : value(std::int64_t(v)) {}
    MetadataValue(std::int64_t v) : value(v) {}
    MetadataValue(double v) : value(v) {}
    MetadataValue(const char* v) : value(std::string(v)) {}
    MetadataValue(std::string v) : value(std::move(v)) {}
    MetadataValue(List v) : value(std::move(v)) {}
    MetadataValue(Map v) : value(std::move(v)) {}
};

using ExtensionMap = MetadataValue::Map;

// type 是逻辑类型。自定义类型、编码和扩展可以独立于 IObject 版本演进。
struct DataTypeDescription {
    std::string type;
    std::string summary;
    std::string unit;
    std::optional<double> minimum, maximum;
    std::optional<MetadataValue> defaultValue;
    bool required = true;
    bool nullable = false;
    std::map<std::string, std::string> enumValues;
    std::map<std::string, DataTypeDescription> fields;
    std::shared_ptr<const DataTypeDescription> items;
    std::string typeRef;
    std::vector<DataTypeDescription> alternatives;
    ExtensionMap extensions;

    DataTypeDescription() = default;
    explicit DataTypeDescription(std::string kind) : type(std::move(kind)) {}
    DataTypeDescription& Range(double low, double high) { minimum = low; maximum = high; return *this; }
    DataTypeDescription& Unit(std::string v) { unit = std::move(v); return *this; }
    DataTypeDescription& Summary(std::string v) { summary = std::move(v); return *this; }
    DataTypeDescription& Optional() { required = false; return *this; }
    DataTypeDescription& Default(MetadataValue v) { defaultValue = std::move(v); return *this; }
};

// 未提供格式表示未知，显式 void 才表示无参数、空返回值或无载荷。
struct DataFormat {
    std::string encoding;
    DataTypeDescription schema;
};

struct MemberDescription {
    std::string name;
    std::string summary;
    ExtensionMap extensions;
};

enum class ChannelAccess { Unknown, ReadOnly, WriteOnly, ReadWrite };

struct ChannelDescription : MemberDescription {
    ChannelAccess access = ChannelAccess::Unknown;
    std::optional<DataFormat> read, write;
    std::optional<std::string> notification; // 省略为未知，空串为不通知，否则为事件名
};

struct MethodDescription : MemberDescription {
    std::optional<DataFormat> args, result;
    std::string behavior;
};

struct EventDescription : MemberDescription {
    std::optional<DataFormat> payload;
};

struct CapabilityDescription {
    std::string id;
    std::uint32_t version = 1;
    std::map<std::string, std::string> bindings;
    ExtensionMap extensions;
};

struct ObjectDescription {
    static constexpr std::uint32_t schemaVersion = 1;
    std::string typeId, name, summary, version;
    std::vector<std::string> tags;
    std::vector<ChannelDescription> channels;
    std::vector<MethodDescription> methods;
    std::vector<EventDescription> events;
    std::map<std::string, DataTypeDescription> types;
    std::vector<CapabilityDescription> capabilities;
    ExtensionMap extensions;

    const ChannelDescription* FindChannel(std::string_view name) const noexcept;
    const MethodDescription* FindMethod(std::string_view name) const noexcept;
    const EventDescription* FindEvent(std::string_view name) const noexcept;
    const CapabilityDescription* FindCapability(std::string_view id) const noexcept;
};

using DescriptionPtr = std::shared_ptr<const ObjectDescription>;

} // namespace iobject

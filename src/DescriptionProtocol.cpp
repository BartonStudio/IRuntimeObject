#include "DescriptionProtocol.hpp"

#include <type_traits>

namespace iobject::detail {
namespace {
using msgpack11::MsgPack;
using Map = MsgPack::object;
using List = MsgPack::array;

template<class T, class F>
Map encodeMap(const std::map<std::string, T>& values, F encode) {
    Map result;
    for (const auto& [key, value] : values) result.emplace(key, encode(value));
    return result;
}

template<class T, class F>
List encodeList(const std::vector<T>& values, F encode) {
    List result;
    result.reserve(values.size());
    for (const auto& value : values) result.push_back(encode(value));
    return result;
}

MsgPack metadata(const MetadataValue& value) {
    return std::visit([](const auto& v) -> MsgPack {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, std::monostate>) return nullptr;
        else if constexpr (std::is_same_v<T, MetadataValue::Map>) return encodeMap(v, metadata);
        else if constexpr (std::is_same_v<T, MetadataValue::List>) return encodeList(v, metadata);
        else return v;
    }, value.value);
}

Map encodeType(const DataTypeDescription& t) {
    Map out{{"type", t.type}};
    if (!t.summary.empty()) out.emplace("summary", t.summary);
    if (!t.unit.empty()) out.emplace("unit", t.unit);
    if (t.minimum) out.emplace("minimum", *t.minimum);
    if (t.maximum) out.emplace("maximum", *t.maximum);
    if (t.defaultValue) out.emplace("defaultValue", metadata(*t.defaultValue));
    if (!t.required) out.emplace("required", false);
    if (t.nullable) out.emplace("nullable", true);
    if (!t.enumValues.empty()) out.emplace("enumValues", t.enumValues);
    if (!t.fields.empty()) out.emplace("fields", encodeMap(t.fields, encodeType));
    if (t.items) out.emplace("items", encodeType(*t.items));
    if (!t.typeRef.empty()) out.emplace("typeRef", t.typeRef);
    if (!t.alternatives.empty()) out.emplace("alternatives", encodeList(t.alternatives, encodeType));
    if (!t.extensions.empty()) out.emplace("extensions", encodeMap(t.extensions, metadata));
    return out;
}

void addFormat(Map& out, const char* key, const std::optional<DataFormat>& format) {
    if (!format) return;
    auto schema = encodeType(format->schema);
    if (!format->encoding.empty()) schema.emplace("encoding", format->encoding);
    out.emplace(key, std::move(schema));
}

Map member(const MemberDescription& m) {
    Map out{{"name", m.name}, {"summary", m.summary}};
    if (!m.extensions.empty()) out.emplace("extensions", encodeMap(m.extensions, metadata));
    return out;
}

Map channel(const ChannelDescription& c) {
    auto out = member(c);
    switch (c.access) {
    case ChannelAccess::ReadOnly: out.emplace("access", "read"); break;
    case ChannelAccess::WriteOnly: out.emplace("access", "write"); break;
    case ChannelAccess::ReadWrite: out.emplace("access", "readWrite"); break;
    case ChannelAccess::Unknown: out.emplace("access", "unknown"); break;
    }
    addFormat(out, "read", c.read);
    addFormat(out, "write", c.write);
    if (c.notification) out.emplace("notification", *c.notification);
    return out;
}

Map method(const MethodDescription& m) {
    auto out = member(m);
    addFormat(out, "args", m.args);
    addFormat(out, "result", m.result);
    if (!m.behavior.empty()) out.emplace("behavior", m.behavior);
    return out;
}

Map event(const EventDescription& e) {
    auto out = member(e);
    addFormat(out, "payload", e.payload);
    return out;
}

Map capability(const CapabilityDescription& c) {
    return {{"id", c.id}, {"version", c.version}, {"bindings", c.bindings},
            {"extensions", encodeMap(c.extensions, metadata)}};
}
} // namespace

MsgPack encodeDescription(const ObjectDescription& d) {
    return Map{
        {"schemaVersion", d.schemaVersion}, {"typeId", d.typeId}, {"name", d.name},
        {"summary", d.summary}, {"version", d.version}, {"tags", d.tags},
        {"channels", encodeList(d.channels, channel)}, {"methods", encodeList(d.methods, method)},
        {"events", encodeList(d.events, event)}, {"types", encodeMap(d.types, encodeType)},
        {"capabilities", encodeList(d.capabilities, capability)}, {"extensions", encodeMap(d.extensions, metadata)}
    };
}
} // namespace iobject::detail

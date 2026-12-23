#include <iobject/DescriptionBuilder.hpp>

#include <cmath>
#include <stdexcept>

namespace iobject {
namespace {
template<class T>
const T* findNamed(const std::vector<T>& entries, std::string_view name) noexcept {
    for (const auto& entry : entries)
        if (entry.name == name) return &entry;
    return nullptr;
}

void checkName(const std::string& name, bool duplicate) {
    if (name.empty()) throw std::logic_error("Empty description name");
    if (duplicate) throw std::logic_error("Duplicate description name: " + name);
}

void checkType(const DataTypeDescription& type, const ObjectDescription& owner) {
    if (type.type.empty()) throw std::logic_error("Missing description type");
    if ((type.minimum && !std::isfinite(*type.minimum)) ||
        (type.maximum && !std::isfinite(*type.maximum)) ||
        (type.minimum && type.maximum && *type.minimum > *type.maximum))
        throw std::logic_error("Invalid description range");
    if (type.type == "ref" && !owner.types.contains(type.typeRef))
        throw std::logic_error("Unknown description type: " + type.typeRef);
    if (type.type == "array" && !type.items) throw std::logic_error("Missing array item type");
    if (type.type == "oneOf" && type.alternatives.empty()) throw std::logic_error("Missing alternatives");
    for (const auto& [key, field] : type.fields) {
        checkName(key, false);
        checkType(field, owner);
    }
    if (type.items) checkType(*type.items, owner);
    for (const auto& option : type.alternatives) checkType(option, owner);
}
} // namespace

const ChannelDescription* ObjectDescription::FindChannel(std::string_view key) const noexcept {
    return findNamed(channels, key);
}
const MethodDescription* ObjectDescription::FindMethod(std::string_view key) const noexcept {
    return findNamed(methods, key);
}
const EventDescription* ObjectDescription::FindEvent(std::string_view key) const noexcept {
    return findNamed(events, key);
}
const CapabilityDescription* ObjectDescription::FindCapability(std::string_view id) const noexcept {
    for (const auto& c : capabilities)
        if (c.id == id) return &c;
    return nullptr;
}

DescriptionBuilder& DescriptionBuilder::Extension(std::string key, MetadataValue value) {
    checkName(key, data_.extensions.contains(key));
    data_.extensions.emplace(std::move(key), std::move(value));
    return *this;
}
DescriptionBuilder& DescriptionBuilder::Type(std::string key, DataTypeDescription type) {
    checkName(key, data_.types.contains(key));
    data_.types.emplace(std::move(key), std::move(type));
    return *this;
}
ChannelDescription& DescriptionBuilder::Channel(std::string name, std::string summary,
                                               ChannelAccess access, std::optional<DataFormat> format) {
    checkName(name, data_.FindChannel(name) != nullptr);
    if (format && access == ChannelAccess::Unknown)
        throw std::logic_error("Specify access when providing a channel format");
    auto& channel = data_.channels.emplace_back();
    channel.name = std::move(name);
    channel.summary = std::move(summary);
    channel.access = access;
    if (access == ChannelAccess::ReadOnly || access == ChannelAccess::ReadWrite) channel.read = format;
    if (access == ChannelAccess::WriteOnly || access == ChannelAccess::ReadWrite) channel.write = std::move(format);
    return channel;
}
MethodDescription& DescriptionBuilder::Method(std::string name, std::string summary,
                                             std::optional<DataFormat> args,
                                             std::optional<DataFormat> result, std::string behavior) {
    checkName(name, data_.FindMethod(name) != nullptr);
    auto& method = data_.methods.emplace_back();
    method.name = std::move(name);
    method.summary = std::move(summary);
    method.args = std::move(args);
    method.result = std::move(result);
    method.behavior = std::move(behavior);
    return method;
}
EventDescription& DescriptionBuilder::Event(std::string name, std::string summary,
                                           std::optional<DataFormat> payload) {
    checkName(name, data_.FindEvent(name) != nullptr);
    auto& event = data_.events.emplace_back();
    event.name = std::move(name);
    event.summary = std::move(summary);
    event.payload = std::move(payload);
    return event;
}
CapabilityDescription& DescriptionBuilder::Capability(std::string id, std::uint32_t version,
                                                      std::map<std::string, std::string> bindings) {
    checkName(id, data_.FindCapability(id) != nullptr);
    if (version == 0) throw std::logic_error("Missing capability version");
    return data_.capabilities.emplace_back(CapabilityDescription{std::move(id), version, std::move(bindings), {}});
}

DescriptionPtr DescriptionBuilder::Build() const {
    for (const auto& [name, type] : data_.types) checkType(type, data_);
    const auto check = [this](const std::optional<DataFormat>& format) {
        if (format) checkType(format->schema, data_);
    };
    for (const auto& c : data_.channels) {
        if ((c.access == ChannelAccess::WriteOnly && c.read) || (c.access == ChannelAccess::ReadOnly && c.write))
            throw std::logic_error("Conflicting channel access: " + c.name);
        check(c.read);
        check(c.write);
    }
    for (const auto& m : data_.methods) {
        check(m.args);
        check(m.result);
    }
    for (const auto& e : data_.events) check(e.payload);
    return std::make_shared<const ObjectDescription>(data_);
}

} // namespace iobject

#pragma once

#include <iobject/ObjectDescription.hpp>
#include <msgpack11.hpp>

namespace iobject::detail {
msgpack11::MsgPack encodeDescription(const ObjectDescription& description);
}

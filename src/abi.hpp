// What the sources of the engine say about its calling conventions and the types in its memory; made by tools/gen_abi.py.
#pragma once

#include "engine_instance.hpp"

namespace bunaot {

namespace generated {

// Offsets of members count from the instance; `size` is that of an element, or 0 for storage of which only the length
// is known.
using Member = EngineInstance::Member;

struct EngineLayout {
    uint32_t format_version;
    Architecture architecture;
    bool is_hardened;
    uint32_t size;
    uint32_t offset_of_constants; // realm.linkTimeConstants
    uint32_t number_of_constants;
    std::span<const uint16_t> declarations;
    std::span<const Member> members;
};

struct ConstantList {
    uint32_t format_version;
    std::span<const std::string_view> names;
};

// `preserves`: 1 if it changes only the registers of its result and r11 on x86-64, 2 if the result is a pair.
struct Operation {
    std::string_view name;
    std::string_view result;
    std::string_view parameters;
    uint8_t preserves;
};

struct Element {
    std::string_view name;
    std::string_view type; // empty for what is not an array
    uint8_t size;
};

#include "aot_abi.inc"

} // namespace generated

} // namespace bunaot

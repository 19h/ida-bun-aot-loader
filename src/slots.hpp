// How a slot of an object, of a scope or of the statics holds a value (object/AOTSlotRepresentation.h).
#pragma once

#include <array>
#include <cstdint>
#include <string_view>

namespace bunaot {

// Cell32 and its kind are references with 32 bits. The optional ones have values that say that there is none.
namespace slot {
enum Representation : uint8_t {
    JSValue, Cell, Cell32, OptionalCell32, Int32, OptionalInt32, Uint32, Int64, OptionalInt64, Double, OptionalDouble,
    Float, Boolean, OptionalBoolean, Uint8, Int8, Uint16, Int16, DeferredClosure,
};
}

struct SlotType {
    std::string_view name; // C
    uint8_t size;
};

inline constexpr std::array<SlotType, 19> slot_types { {
    { "JSValue", 8 }, { "JSValue", 8 }, { "JSCell32", 4 }, { "JSCell32", 4 }, { "int", 4 }, { "int", 4 }, { "unsigned int", 4 },
    { "__int64", 8 }, { "__int64", 8 }, { "double", 8 }, { "double", 8 }, { "float", 4 }, { "bool", 1 }, { "JSOptBool", 1 },
    { "unsigned __int8", 1 }, { "__int8", 1 }, { "unsigned __int16", 2 }, { "__int16", 2 }, { "JSClosure32", 4 },
} };

// Bytes that a slot of this representation takes; 0 for a number that is none.
constexpr unsigned size_of_slot(uint8_t representation)
{
    return representation < slot_types.size() ? slot_types[representation].size : 0;
}

// SlotData: a place and what is there, in one word
struct Slot {
    uint32_t bits;

    uint32_t offset() const { return bits & 0xffffff; }
    uint8_t representation() const { return static_cast<uint8_t>(bits >> 24); }
    bool is_function() const { return representation() == slot::DeferredClosure; } // then it has no place, but a function
};

} // namespace bunaot

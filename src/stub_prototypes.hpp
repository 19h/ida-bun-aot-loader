// Declarations for the decompiler: what a stub takes and returns in which registers, and which ones it changes.
#pragma once

#include "shared_reader.hpp"
#include "stub_effects.hpp"
#include "stub_tables.hpp"

#include <functional>

namespace bunaot {

struct Argument {
    uint8_t reg; // vector registers from 32
    std::string name;
    ValueType type;
    Space space;
    uint32_t detail; // see Numbers
    std::string_view c_type {}; // instead of what `type` and `space` say
};

struct Signature {
    std::vector<Argument> arguments;
    ValueType result { ValueType::Void };
    std::array<uint8_t, 2> results { StubSignature::no, StubSignature::no };
    bool is_flag { false };
    bool is_true_if_not_zero { false };
    bool never_returns { false };
    bool has_zero { false };     // besides the result: that it is zero or false, in the flags
    std::string_view record {};  // the type that it has together with the second result or the flags
    std::optional<Registers> changed {}; // nothing if it is not known
};

// Those that every call can change. The others have the same meaning everywhere, or a stub only takes them to save them
// where the engine looks for them after an exception.
Registers registers_of_calls(bool is_x86);

// What the number in a register of the stub is, and its detail.
using MeaningOfRegister = std::function<std::pair<Space, uint32_t>(uint8_t reg)>;

// Nothing where it is not known what the stub takes. `effects` is what its code does.
std::optional<Signature> signature_of_stub(
    const StubTables&, StubKey, Certainty, const StubEffects& effects, bool is_x86, const MeaningOfRegister&);
// Of a stub that does nothing but call an operation of the runtime.
std::optional<Signature> signature_of_operation(
    const Operations&, const SharedCodeReader::Head&, bool is_x86, const MeaningOfRegister&);
// From the code alone, for a stub that nothing else is known of.
std::optional<Signature> signature_of_code(const StubEffects&, bool is_x86, const MeaningOfRegister&);

// From what a stub takes to what a thunk in front of it takes; false if that is not possible.
bool move_arguments(Signature&, std::span<const MovedOperand>);

std::string declaration(const Signature&, bool is_x86);

std::string register_name(bool is_x86, unsigned index);

} // namespace bunaot

// Which registers code takes values in and which it changes. No table of the image says it.
#pragma once

#include "aot_image.hpp"

#include <unordered_map>

namespace bunaot {

// A set of registers: bit n for general register n, bit 32 + n for vector register n.
using Registers = uint64_t;

constexpr Registers register_bit(unsigned number) { return Registers { 1 } << number; }
constexpr unsigned first_vector_register = 32;
constexpr uint8_t no_general_register = 0xff;
constexpr uint8_t no_condition = 0xff;

struct RegisterAccess {
    Registers read { 0 };
    Registers written { 0 };
};

// One instruction, and where the code goes on.
struct CodeStep {
    enum class Flow : uint8_t { GoesOn, Branches, Jumps, Calls, CallsAway, JumpsAway, Returns, Stops };

    RegisterAccess access;
    Flow flow { Flow::GoesOn };
    uint32_t next { 0 };   // code offsets: of the instruction behind it
    uint32_t target { 0 }; // and of what it goes to, unless that is `Away`
    uint8_t condition { no_condition }; // of a jump that depends on the flags; the opposite one differs in the lowest bit
    uint8_t constant_in { no_general_register }; // the register that it puts `constant` in
    int64_t constant { 0 };
};

// Nothing at the end of the code and for bytes that are no instruction.
std::optional<CodeStep> code_step_at(const Image&, uint32_t code_offset);

// The calling conventions of compiled code: stubs/AOTStubRegisters.h, stubs/AOTConvention.h.
struct RegisterConvention {
    Registers volatiles;          // that a call can change
    Registers general_arguments;  // of all that code can be given a value in
    Registers vector_arguments;
    uint8_t stack;
    uint8_t frame;
    uint8_t count;                // of the arguments, for functions that are called through a value
    std::array<uint8_t, 8> values; // these arguments; no_general_register behind the last one

    Registers all_values() const;
    // What code reads that takes the count and all of `values`, with that many: the rest does not matter then. -1 if the
    // count is not known.
    Registers without_unused(Registers taken, int64_t arguments) const;
};
const RegisterConvention& register_convention(const Image&);

// What a stub does between its call and its return.
struct StubUse {
    Registers taken { 0 };   // read before anything is written to them; saving them does not count
    Registers changed { 0 }; // different when it returns
    bool returns { false };
    // By register: those whose values are in it when a function of the runtime is called. If that is the register itself,
    // the function may take it or not.
    std::array<Registers, 16> given {};
};

class StubUses {
public:
    explicit StubUses(const Image&);

    // Of code in any copy of the shared code. Not safe on several threads.
    const StubUse& of(uint32_t code_offset) { return *known_at(code_offset, 0); }

    // Then the rest of the stubs only count as code that can change anything.
    bool has_given_up() const { return m_work > most_work; }

private:
    struct Value;
    struct State;

    struct Known {
        StubUse use;
        bool is_final { false };
    };

    const StubUse* known_at(uint32_t code_offset, unsigned depth); // nullptr if it is not known yet
    bool walk(uint32_t start, unsigned depth, StubUse&);
    bool is_at_return(const State&) const;
    static bool unite(State&, const State& other);
    void call(const StubUse& callee, State&, StubUse&) const;
    void finish(const State&, StubUse&) const;
    static void take_registers(const State&, Registers, StubUse&);
    static void forget(State&, Registers);
    void follow_values(const CodeStep&, uint32_t at, State&, StubUse&) const;
    bool follow(const CodeStep&, uint32_t at, const StubUse& callee, State&, StubUse&) const;

    // Of all walks, in steps and in values of states that are copied. The shared code of the largest programs takes a third
    // of it.
    static constexpr size_t most_work = size_t { 1 } << 28;

    const Image& m_image;
    const RegisterConvention& m_convention;
    size_t m_work { 0 };
    const StubUse m_careful; // of what calls itself, and of what is too large: changes whatever a call can change
    std::unordered_map<uint32_t, Known> m_known; // also of the places in stubs that others can jump to
};

} // namespace bunaot

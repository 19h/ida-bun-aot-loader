// Decoder for the ARM64 instructions that compiled code consists of: what they do with general registers and memory.
#pragma once

#include <cstdint>

namespace bunaot::arm64 {

enum Register : uint8_t {
    x0,
    x9 = 9,
    x16 = 16,
    x17 = 17,
    x25 = 25,
    x26 = 26,
    x28 = 28,
    fp = 29,
    lr = 30,
    sp_or_zero = 31,
    no_register = 0xff
};

enum class Operation : uint8_t {
    Other,            // only `written` is known
    MoveConstant,     // destination = immediate (movz, movn, orr with the zero register)
    MoveKeep,         // 16 bits of destination at `shift` = immediate >> shift (movk)
    AddImmediate,     // destination = first + immediate; the immediate of a subtraction is negative
    Add,              // destination = first + (second << shift)
    Subtract,         // destination = first - (second << shift)
    And,
    Or,               // `mov` between registers is first = zero, shift = 0
    Xor,
    ShiftLeft,        // destination = first << shift
    MultiplyAdd,      // destination = third + first * second
    Load,             // destination (and second) = [first + index << shift + immediate]
    Store,            // the same with the operands as sources
    LoadLiteral,      // destination = [at + immediate]
    Address,          // destination = at + immediate (adr)
    AddressOfPage,    // destination = (at & ~0xfff) + immediate (adrp)
    Jump,
    Call,
    ConditionalJump,  // b.cond, cbz, tbz: `first` is the register that is tested, if there is one
    JumpToRegister,   // first
    CallRegister,
    Return,
    Trap,             // brk, hlt, udf
};

struct Instruction {
    Operation operation { Operation::Other };
    bool is_wide { false };      // 64 bits
    bool is_vector { false };    // a load or store of vector registers: destination and second are none
    bool is_pair { false };
    bool sets_flags { false };   // with destination = zero this is a comparison
    bool has_extension { false }; // the second operand or the index is extended from 32 bits
    uint8_t destination { no_register }; // of a store: the source
    uint8_t first { no_register };
    uint8_t second { no_register };      // of a pair: the other register
    uint8_t third { no_register };
    uint8_t index { no_register };
    uint8_t shift { 0 };
    uint8_t size { 0 };          // of a memory operand, in bytes, for one register
    uint32_t written { 0 };      // general registers that it changes, bit 31 for sp
    int64_t immediate { 0 };     // constant, displacement, or distance to a target

    bool has_memory() const { return operation == Operation::Load || operation == Operation::Store; }
    bool is_comparison() const { return sets_flags && destination == sp_or_zero; }
    bool is_move() const { return operation == Operation::Or && first == sp_or_zero && !shift; }
    // Nothing falls through to the next instruction.
    bool ends_flow() const
    {
        return operation == Operation::Jump || operation == Operation::JumpToRegister || operation == Operation::Return
            || operation == Operation::Trap;
    }
    // Of a direct jump or call and of a literal, for an instruction at `at`.
    uint64_t target(uint64_t at) const { return at + static_cast<uint64_t>(immediate); }
};

Instruction decode(uint32_t word);

namespace detail {

constexpr uint32_t bits(uint32_t word, unsigned from, unsigned count) { return word >> from & ((1u << count) - 1); }
constexpr int64_t signed_bits(uint32_t word, unsigned from, unsigned count)
{
    return static_cast<int64_t>(static_cast<uint64_t>(bits(word, from, count)) << (64 - count)) >> (64 - count);
}

} // namespace detail

} // namespace bunaot::arm64

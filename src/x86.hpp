// Decoder for the x86-64 instructions that compiled code consists of: lengths, operands and constants, no mnemonics.
#pragma once

#include <cstdint>
#include <optional>
#include <span>

namespace bunaot::x86 {

enum Register : uint8_t { rax, rcx, rdx, rbx, rsp, rbp, rsi, rdi, r8, r9, r10, r11, r12, r13, r14, r15, no_register = 0xff };

enum class Map : uint8_t { OneByte, TwoByte /* 0F */, Three38 /* 0F 38 */, Three3A /* 0F 3A */ };

struct Instruction {
    enum Prefix : uint8_t { operand_size = 1, repne = 2, repe = 4, lock = 8 };
    enum class Vector : uint8_t { None, VEX2, VEX3, EVEX };

    uint8_t length;
    uint8_t opcode;
    Map map;
    Vector vector;
    uint8_t prefixes;
    bool is_wide; // REX.W
    bool has_modrm;
    bool is_rip_relative;
    uint8_t mod;       // 3: the second operand is a register
    Register reg;      // with REX.R; reg & 7 extends the opcode of some instructions
    Register rm;       // with REX.B; the operand if mod == 3
    Register base;     // of the memory operand; no_register if it has none
    Register index;
    uint8_t scale;
    int32_t displacement;
    uint8_t immediate_size;
    int64_t immediate; // sign-extended

    bool is(uint8_t code) const { return map == Map::OneByte && opcode == code; }
    bool is_two_byte(uint8_t code) const { return map == Map::TwoByte && vector == Vector::None && opcode == code; }
    unsigned extension() const { return reg & 7; }
    bool has_memory() const { return has_modrm && mod != 3; }
    Register low_register() const { return m_low; } // of opcodes that contain one, such as B8+r

    bool is_call() const { return is(0xe8); }
    bool is_jump() const { return is(0xe9) || is(0xeb); }
    bool is_conditional_jump() const
    {
        return (map == Map::OneByte && opcode >= 0x70 && opcode <= 0x7f)
            || (map == Map::TwoByte && vector == Vector::None && opcode >= 0x80 && opcode <= 0x8f);
    }
    bool is_indirect_call() const { return is(0xff) && extension() == 2; }
    bool is_indirect_jump() const { return is(0xff) && extension() == 4; }
    bool is_return() const { return is(0xc3) || is(0xc2); }
    // hlt, udb and ud2, which the compiler puts where nothing goes on.
    bool is_trap() const { return is(0xf4) || is(0xd6) || is_two_byte(0x0b); }
    // Nothing falls through to the next instruction.
    bool ends_flow() const { return is_jump() || is_indirect_jump() || is_return() || is_trap(); }

    // Of a direct call or jump, and of a memory operand relative to rip, for an instruction at `at`.
    uint64_t target(uint64_t at) const { return at + length + static_cast<uint64_t>(immediate); }
    uint64_t address(uint64_t at) const { return at + length + static_cast<uint64_t>(static_cast<int64_t>(displacement)); }

    Register m_low;
};

// Bytes that an instruction reads or writes in memory; 0 if that is not known or it only takes the address.
unsigned width_of_memory(const Instruction&);

// The place of the memory operand among the operands, as IDA counts them; nothing for forms that do not occur here.
std::optional<uint8_t> number_of_memory_operand(const Instruction&);

// Nothing is decoded that reaches behind the end of `bytes`.
bool decode(std::span<const uint8_t> bytes, Instruction&);

} // namespace bunaot::x86

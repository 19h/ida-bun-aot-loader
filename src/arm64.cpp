#include "arm64.hpp"

#include <bit>

namespace bunaot::arm64 {

namespace {

using detail::bits;
using detail::signed_bits;

// Register 31 is the zero register in most places: nothing is written. `can_be_sp` marks the others.
constexpr uint32_t written(uint8_t reg, bool can_be_sp = false)
{
    return reg == sp_or_zero && !can_be_sp ? 0 : reg < 32 ? 1u << reg : 0;
}

// The constants of and, orr and eor: a run of ones, rotated in an element that fills the register. 0 if there is none.
constexpr uint64_t mask_of(uint32_t word)
{
    const unsigned ones = bits(word, 10, 6);
    const unsigned rotation = bits(word, 16, 6);
    const unsigned kind = bits(word, 22, 1) << 6 | (~ones & 0x3f);
    if (kind < 2)
        return 0;
    const unsigned size = 1u << (std::bit_width(kind) - 1);
    const unsigned count = (ones & (size - 1)) + 1;
    if (count == size)
        return 0;
    uint64_t element = (uint64_t { 1 } << count) - 1;
    if (const unsigned turn = rotation & (size - 1))
        element =
            (element >> turn | element << (size - turn)) & (size == 64 ? ~uint64_t { 0 } : (uint64_t { 1 } << size) - 1);
    for (unsigned width = size; width < 64; width *= 2)
        element |= element << width;
    return word >> 31 ? element : element & 0xffffffff;
}

void decode_immediate(uint32_t word, Instruction& result)
{
    const uint8_t rd = bits(word, 0, 5);
    const uint8_t rn = bits(word, 5, 5);
    result.destination = rd;
    result.is_wide = word >> 31;
    switch (bits(word, 23, 3)) {
    case 0: case 1:
        result.operation = word >> 31 ? Operation::AddressOfPage : Operation::Address;
        result.immediate = signed_bits(word, 5, 19) * 4 + bits(word, 29, 2);
        if (word >> 31)
            result.immediate *= 4096;
        result.is_wide = true;
        result.written = written(rd);
        break;
    case 2: {
        result.operation = Operation::AddImmediate;
        result.first = rn;
        result.sets_flags = bits(word, 29, 1);
        const int64_t value = int64_t { bits(word, 10, 12) } << (bits(word, 22, 1) ? 12 : 0);
        result.immediate = bits(word, 30, 1) ? -value : value;
        result.written = written(rd, !result.sets_flags);
        break;
    }
    case 4:
        result.first = rn;
        result.immediate = static_cast<int64_t>(mask_of(word));
        if (bits(word, 29, 2) == 1 && rn == sp_or_zero && result.immediate)
            result.operation = Operation::MoveConstant;
        result.sets_flags = bits(word, 29, 2) == 3;
        result.written = written(rd, !result.sets_flags);
        break;
    case 5: {
        const unsigned kind = bits(word, 29, 2);
        result.shift = static_cast<uint8_t>(bits(word, 21, 2) * 16);
        const uint64_t value = uint64_t { bits(word, 5, 16) } << result.shift;
        result.operation = kind == 3 ? Operation::MoveKeep : kind == 1 ? Operation::Other : Operation::MoveConstant;
        const uint64_t constant = kind ? value : ~value;
        result.immediate = static_cast<int64_t>(result.is_wide ? constant : constant & 0xffffffff);
        result.written = written(rd);
        break;
    }
    case 6: {
        const unsigned width = result.is_wide ? 64 : 32;
        const unsigned rotation = bits(word, 16, 6);
        const unsigned last = bits(word, 10, 6);
        result.first = rn;
        if (bits(word, 29, 2) == 2 && rotation && rotation < width && last + 1 == rotation) {
            result.operation = Operation::ShiftLeft;
            result.shift = static_cast<uint8_t>(width - rotation);
        }
        result.written = written(rd);
        break;
    }
    default:
        result.first = rn;
        result.written = written(rd, true);
        break;
    }
}

void decode_branch(uint32_t word, Instruction& result)
{
    if ((word & 0x7c000000) == 0x14000000) {
        result.operation = word >> 31 ? Operation::Call : Operation::Jump;
        result.immediate = signed_bits(word, 0, 26) * 4;
        result.written = word >> 31 ? written(lr) : 0;
    } else if ((word & 0xff000000) == 0x54000000) {
        result.operation = Operation::ConditionalJump;
        result.immediate = signed_bits(word, 5, 19) * 4;
    } else if ((word & 0x7e000000) == 0x34000000) {
        result.operation = Operation::ConditionalJump;
        result.first = bits(word, 0, 5);
        result.is_wide = word >> 31;
        result.immediate = signed_bits(word, 5, 19) * 4;
    } else if ((word & 0x7e000000) == 0x36000000) {
        result.operation = Operation::ConditionalJump;
        result.first = bits(word, 0, 5);
        result.immediate = signed_bits(word, 5, 14) * 4;
    } else if ((word & 0xfe000000) == 0xd6000000) {
        // The forms with authentication (braa and others) set bit 24.
        const unsigned kind = bits(word, 21, 3);
        result.first = bits(word, 5, 5);
        result.operation = !kind ? Operation::JumpToRegister : kind == 1 ? Operation::CallRegister : Operation::Return;
        result.written = kind == 1 ? written(lr) : 0;
    } else if ((word & 0xffe0001f) == 0xd4200000 || (word & 0xffe0001f) == 0xd4400000) {
        result.operation = Operation::Trap;
        result.immediate = bits(word, 5, 16);
    } else if ((word & 0xfff00000) == 0xd5300000) { // mrs
        result.destination = bits(word, 0, 5);
        result.written = written(result.destination);
    }
}

void decode_memory(uint32_t word, Instruction& result)
{
    const uint8_t rt = bits(word, 0, 5);
    const uint8_t rn = bits(word, 5, 5);
    const bool is_vector = bits(word, 26, 1);
    const unsigned scale = bits(word, 30, 2);
    result.is_vector = is_vector;
    auto finish = [&](bool is_load, uint8_t second = no_register) {
        result.operation = is_load ? Operation::Load : Operation::Store;
        if (!is_vector) {
            result.destination = rt;
            result.second = second;
            if (is_load)
                result.written |= written(rt) | (second == no_register ? 0 : written(second));
        }
    };
    result.first = rn;
    if ((word & 0x3b000000) == 0x18000000) {
        result.first = no_register;
        result.immediate = signed_bits(word, 5, 19) * 4;
        if (!is_vector && scale == 3)
            return; // prfm
        result.operation = Operation::LoadLiteral;
        result.size = is_vector ? static_cast<uint8_t>(4 << scale) : scale == 1 ? 8 : 4;
        result.is_wide = scale;
        if (!is_vector) {
            result.destination = rt;
            result.written = written(rt);
        }
    } else if ((word & 0x3a000000) == 0x28000000) {
        const unsigned log = is_vector ? 2 + scale : scale == 2 ? 3 : 2;
        result.is_pair = true;
        result.size = static_cast<uint8_t>(1 << log);
        result.is_wide = scale == 2 || (scale == 1 && !is_vector);
        const unsigned mode = bits(word, 23, 2);
        result.immediate = mode == 1 ? 0 : signed_bits(word, 15, 7) * (1 << log);
        if (mode & 1)
            result.written = written(rn, true);
        finish(bits(word, 22, 1), bits(word, 10, 5));
    } else if ((word & 0x3a000000) == 0x38000000) {
        const unsigned kind = bits(word, 22, 2);
        const unsigned log = is_vector && kind >= 2 ? 4 : scale;
        const bool is_prefetch = !is_vector && scale == 3 && kind == 2;
        const bool is_load = is_vector ? kind & 1 : kind;
        result.size = static_cast<uint8_t>(1 << log);
        result.is_wide = scale == 3 || (!is_vector && kind == 2);
        if (bits(word, 24, 1))
            result.immediate = int64_t { bits(word, 10, 12) } << log;
        else if (!bits(word, 21, 1)) {
            const unsigned mode = bits(word, 10, 2);
            result.immediate = mode == 1 ? 0 : signed_bits(word, 12, 9);
            if (mode & 1)
                result.written = written(rn, true);
        } else if (bits(word, 10, 2) == 2) {
            result.index = bits(word, 16, 5);
            result.shift = bits(word, 12, 1) ? static_cast<uint8_t>(log) : 0;
            result.has_extension = !bits(word, 13, 1);
        } else {
            // Atomic operations: the old value arrives in rt.
            finish(true);
            return;
        }
        if (is_prefetch)
            result.first = result.index = no_register;
        else
            finish(is_load);
    } else if ((word & 0x3f000000) == 0x08000000) {
        // Exclusive and ordered accesses, compare and swap.
        const bool is_load = bits(word, 22, 1);
        const bool is_ordered = bits(word, 23, 1) && !bits(word, 21, 1);
        result.size = static_cast<uint8_t>(1 << scale);
        result.is_wide = scale == 3;
        if (!is_ordered)
            result.written = written(bits(word, 16, 5));
        finish(is_load || (bits(word, 21, 1) && bits(word, 23, 1)));
    } else if ((word & 0x3f200000) == 0x19000000) { // ldapur, stlur
        const unsigned kind = bits(word, 22, 2);
        result.size = static_cast<uint8_t>(1 << scale);
        result.immediate = signed_bits(word, 12, 9);
        result.is_wide = scale == 3 || kind == 2;
        finish(kind);
    } else if (is_vector) { // ld1 and others
        result.operation = bits(word, 22, 1) ? Operation::Load : Operation::Store;
        if (bits(word, 23, 1))
            result.written = written(rn, true);
    }
}

void decode_registers(uint32_t word, Instruction& result)
{
    const uint8_t rd = bits(word, 0, 5);
    const uint8_t rn = bits(word, 5, 5);
    const uint8_t rm = bits(word, 16, 5);
    result.is_wide = word >> 31;
    result.destination = rd;
    result.first = rn;
    result.second = rm;
    result.written = written(rd);
    if ((word & 0x1f000000) == 0x0a000000) {
        const unsigned kind = bits(word, 29, 2);
        const bool is_plain = !bits(word, 21, 1) && !bits(word, 22, 2);
        result.sets_flags = kind == 3;
        result.shift = static_cast<uint8_t>(bits(word, 10, 6));
        if (is_plain)
            result.operation = kind == 1 ? Operation::Or : kind == 2 ? Operation::Xor : Operation::And;
    } else if ((word & 0x1f000000) == 0x0b000000) {
        const bool is_extended = bits(word, 21, 1);
        result.sets_flags = bits(word, 29, 1);
        result.shift = static_cast<uint8_t>(is_extended ? bits(word, 10, 3) : bits(word, 10, 6));
        // An extension of 64 bits (option 011) is none.
        result.has_extension = is_extended && bits(word, 13, 2) != 3;
        if (is_extended
                ? bits(word, 13, 3) == 2 || bits(word, 13, 3) == 3 || bits(word, 13, 3) == 6 || bits(word, 13, 3) == 7
                : !bits(word, 22, 2))
            result.operation = bits(word, 30, 1) ? Operation::Subtract : Operation::Add;
        result.written = written(rd, is_extended && !result.sets_flags);
    } else if ((word & 0x1fe00000) == 0x1a400000) { // ccmp
        result.destination = no_register;
        result.sets_flags = true;
        result.written = 0;
        if (bits(word, 11, 1))
            result.second = no_register;
    } else if ((word & 0x1f000000) == 0x1b000000) {
        result.third = bits(word, 10, 5);
        // madd, smaddl, umaddl
        if (!bits(word, 15, 1) && (bits(word, 21, 3) == 0 || bits(word, 21, 3) == 1 || bits(word, 21, 3) == 5))
            result.operation = Operation::MultiplyAdd;
    }
}

void decode_vector(uint32_t word, Instruction& result)
{
    result.is_vector = true;
    const uint8_t rd = bits(word, 0, 5);
    const bool converts = (word & 0x5f20fc00) == 0x1e200000 || (word & 0x5f200000) == 0x1e000000;
    // fcvtzs and others, fmov to a general register; umov, smov.
    const bool is_out = converts && bits(word, 16, 3) != 2 && bits(word, 16, 3) != 3 && bits(word, 16, 3) != 7;
    const bool is_lane = (word & 0xbfe0fc00) == 0x0e003c00 || (word & 0xbfe0fc00) == 0x0e002c00;
    if (is_out || is_lane) {
        result.destination = rd;
        result.written = written(rd);
    }
}

} // namespace

Instruction decode(uint32_t word)
{
    Instruction result;
    if (word < 0x10000) {
        result.operation = Operation::Trap; // udf
        result.immediate = word;
        return result;
    }
    switch (word >> 25 & 15) {
    case 8: case 9:
        decode_immediate(word, result);
        break;
    case 10: case 11:
        decode_branch(word, result);
        break;
    case 4: case 6: case 12: case 14:
        decode_memory(word, result);
        break;
    case 5: case 13:
        decode_registers(word, result);
        break;
    case 7: case 15:
        decode_vector(word, result);
        break;
    default:
        break;
    }
    return result;
}

} // namespace bunaot::arm64

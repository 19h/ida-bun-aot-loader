#include "x86.hpp"

#include <algorithm>
#include <cstring>

namespace bunaot::x86 {

namespace {

constexpr unsigned longest = 15;

struct Shape {
    bool is_valid;
    bool has_modrm { false };
    uint8_t immediate { 0 };
};

constexpr Shape invalid { false };

constexpr bool in(uint8_t value, uint8_t first, uint8_t last) { return value >= first && value <= last; }

// `z` is the size of an immediate that follows the operand size but has at most four bytes.
Shape shape_of_one_byte(uint8_t b, uint8_t z, bool is_wide, bool has_short_address)
{
    auto plain = [](uint8_t immediate = 0) { return Shape { true, false, immediate }; };
    auto modrm = [](uint8_t immediate = 0) { return Shape { true, true, immediate }; };
    if (b < 0x40) {
        switch (b & 7) {
        case 4: return plain(1);
        case 5: return plain(z);
        case 6: case 7: return invalid; // not in 64-bit mode
        default: return modrm();
        }
    }
    // Prefixes: they come here only behind a REX prefix, which has to be the last one.
    if (in(b, 0x40, 0x4f) || in(b, 0x64, 0x67) || b == 0xf0 || b == 0xf2 || b == 0xf3)
        return invalid;
    if (in(b, 0x50, 0x5f))
        return plain();
    if (in(b, 0x70, 0x7f) || in(b, 0xb0, 0xb7) || in(b, 0xe0, 0xe7))
        return plain(1);
    if (in(b, 0x84, 0x8f) || in(b, 0xd0, 0xd3) || in(b, 0xd8, 0xdf))
        return modrm();
    if (in(b, 0xa0, 0xa3))
        return plain(has_short_address ? 4 : 8);
    if (in(b, 0xb8, 0xbf))
        return plain(is_wide ? 8 : z);
    switch (b) {
    case 0x60: case 0x61: case 0x62: case 0x82: case 0x9a: case 0xce: case 0xd4: case 0xd5: case 0xea:
        return invalid;
    case 0x63: case 0xfe: case 0xff:
        return modrm();
    case 0x68: case 0xa9:
        return plain(z);
    case 0x69: case 0x81: case 0xc7:
        return modrm(z);
    case 0x6a: case 0xa8: case 0xcd: case 0xeb:
        return plain(1);
    case 0x6b: case 0x80: case 0x83: case 0xc0: case 0xc1: case 0xc6:
        return modrm(1);
    case 0xc2: case 0xca:
        return plain(2);
    case 0xc8:
        return plain(3);
    case 0xe8: case 0xe9:
        return plain(4);
    case 0xf6: case 0xf7:
        return modrm(); // the caller adds the immediate of `test`
    default:
        return plain();
    }
}

Shape shape_of_two_byte(uint8_t b)
{
    if (b == 0x04 || b == 0x0a || b == 0x0c || in(b, 0x24, 0x27) || b == 0x36 || b == 0x39 || in(b, 0x3b, 0x3f))
        return invalid;
    if (in(b, 0x80, 0x8f))
        return { true, false, 4 };
    bool has_no_modrm = in(b, 0x05, 0x09) || b == 0x0b || b == 0x0e || in(b, 0x30, 0x37) || b == 0x77 || in(b, 0xa0, 0xa2)
        || in(b, 0xa8, 0xaa) || in(b, 0xc8, 0xcf);
    bool has_immediate = in(b, 0x70, 0x73) || b == 0xa4 || b == 0xac || b == 0xba || b == 0xc2 || in(b, 0xc4, 0xc6);
    return { true, !has_no_modrm, static_cast<uint8_t>(has_immediate) };
}

Shape shape_of_vector(Map map, uint8_t b)
{
    bool has_immediate = map == Map::Three3A
        || (map == Map::TwoByte && (in(b, 0x70, 0x73) || b == 0xc2 || in(b, 0xc4, 0xc6)));
    return { true, !(map == Map::TwoByte && b == 0x77), static_cast<uint8_t>(has_immediate) };
}

struct Bytes {
    const uint8_t* at;
    const uint8_t* end;
    bool has(size_t count) const { return static_cast<size_t>(end - at) >= count; }
};

// VEX and EVEX, up to the opcode. `first` is the byte that says which one it is.
bool read_vector_prefix(Bytes& bytes, uint8_t first, uint8_t& rex, Instruction& result)
{
    // The fields of these prefixes are stored inverted. EVEX has three bytes of them, but its map has fewer bits.
    size_t fields = first == 0xc5 ? 1 : first == 0xc4 ? 2 : 3;
    if (!bytes.has(fields + 1))
        return false;
    rex = 0x40 | (static_cast<uint8_t>(~bytes.at[0]) >> 5 & (first == 0xc5 ? 4 : 7));
    unsigned map = 1;
    if (first == 0xc5) {
        result.vector = Instruction::Vector::VEX2;
        constexpr uint8_t implied[] { 0, Instruction::operand_size, Instruction::repe, Instruction::repne };
        result.prefixes |= implied[bytes.at[0] & 3];
    } else {
        result.vector = first == 0xc4 ? Instruction::Vector::VEX3 : Instruction::Vector::EVEX;
        map = bytes.at[0] & (first == 0xc4 ? 31 : 7);
        result.is_wide = bytes.at[1] >> 7;
    }
    // EVEX has two more maps, which hold instructions for half precision. None of them has an immediate.
    bool is_half_map = first == 0x62 && (map == 5 || map == 6);
    if (!map || (map > 3 && !is_half_map))
        return false;
    result.map = is_half_map ? Map::Three38 : static_cast<Map>(map);
    bytes.at += fields;
    result.opcode = *bytes.at++;
    return true;
}

// The byte behind the opcode, and what it asks for: a scaled index and a displacement.
bool read_operands(Bytes& bytes, uint8_t rex, Instruction& result)
{
    if (!bytes.has(1))
        return false;
    uint8_t modrm = *bytes.at++;
    result.has_modrm = true;
    result.mod = modrm >> 6;
    result.reg = static_cast<Register>((modrm >> 3 & 7) | (rex & 4) << 1);
    result.rm = static_cast<Register>((modrm & 7) | (rex & 1) << 3);
    if (result.mod != 3) {
        size_t size = result.mod == 1 ? 1 : result.mod == 2 ? 4 : 0;
        if ((modrm & 7) == 4) {
            if (!bytes.has(1))
                return false;
            uint8_t sib = *bytes.at++;
            result.scale = static_cast<uint8_t>(1 << (sib >> 6));
            if (unsigned index = (sib >> 3 & 7) | (rex & 2) << 2; index != 4)
                result.index = static_cast<Register>(index);
            if ((sib & 7) == 5 && !result.mod)
                size = 4;
            else
                result.base = static_cast<Register>((sib & 7) | (rex & 1) << 3);
        } else if ((modrm & 7) == 5 && !result.mod) {
            result.is_rip_relative = true;
            size = 4;
        } else
            result.base = result.rm;
        if (!bytes.has(size))
            return false;
        if (size == 1)
            result.displacement = static_cast<int8_t>(*bytes.at);
        else if (size)
            std::memcpy(&result.displacement, bytes.at, 4);
        bytes.at += size;
    }
    return true;
}

void read_immediate(Bytes& bytes, Instruction& result)
{
    switch (result.immediate_size) {
    case 1:
        result.immediate = static_cast<int8_t>(*bytes.at);
        break;
    case 2: {
        int16_t value;
        std::memcpy(&value, bytes.at, 2);
        result.immediate = value;
        break;
    }
    case 4: {
        int32_t value;
        std::memcpy(&value, bytes.at, 4);
        result.immediate = value;
        break;
    }
    case 8:
        std::memcpy(&result.immediate, bytes.at, 8);
        break;
    }
    bytes.at += result.immediate_size;
}

} // namespace

bool decode(std::span<const uint8_t> code, Instruction& result)
{
    Bytes bytes { code.data(), code.data() + std::min<size_t>(code.size(), longest) };

    result = {};
    result.base = result.index = result.m_low = no_register;
    bool has_short_address = false;
    uint8_t rex = 0;
    for (;; ++bytes.at) {
        if (!bytes.has(1))
            return false;
        switch (*bytes.at) {
        case 0x66: result.prefixes |= Instruction::operand_size; continue;
        case 0x67: has_short_address = true; continue;
        case 0xf2: result.prefixes |= Instruction::repne; continue;
        case 0xf3: result.prefixes |= Instruction::repe; continue;
        case 0xf0: result.prefixes |= Instruction::lock; continue;
        case 0x26: case 0x2e: case 0x36: case 0x3e: case 0x64: case 0x65: continue;
        }
        break;
    }
    if ((*bytes.at & 0xf0) == 0x40) {
        rex = *bytes.at++;
        if (!bytes.has(1))
            return false;
    }
    result.is_wide = rex & 8;

    Shape shape;
    uint8_t first = *bytes.at++;
    if (first == 0xc5 || first == 0xc4 || first == 0x62) {
        if (!read_vector_prefix(bytes, first, rex, result))
            return false;
        shape = shape_of_vector(result.map, result.opcode);
    } else if (first == 0x0f) {
        if (!bytes.has(1))
            return false;
        result.map = Map::TwoByte;
        result.opcode = *bytes.at++;
        if (result.opcode == 0x38 || result.opcode == 0x3a) {
            result.map = result.opcode == 0x38 ? Map::Three38 : Map::Three3A;
            if (!bytes.has(1))
                return false;
            result.opcode = *bytes.at++;
            shape = { true, true, static_cast<uint8_t>(result.map == Map::Three3A) };
        } else
            shape = shape_of_two_byte(result.opcode);
    } else {
        result.opcode = first;
        uint8_t z = result.prefixes & Instruction::operand_size ? 2 : 4;
        shape = shape_of_one_byte(first, z, result.is_wide, has_short_address);
        if ((first == 0xf6 || first == 0xf7) && bytes.has(1) && (*bytes.at >> 3 & 7) < 2)
            shape.immediate = first == 0xf6 ? 1 : z;
    }
    if (!shape.is_valid)
        return false;
    result.m_low = static_cast<Register>((result.opcode & 7) | (rex & 1) << 3);

    if (shape.has_modrm && !read_operands(bytes, rex, result))
        return false;
    if (!bytes.has(shape.immediate))
        return false;
    result.immediate_size = shape.immediate;
    read_immediate(bytes, result);
    result.length = static_cast<uint8_t>(bytes.at - code.data());
    return true;
}

unsigned width_of_memory(const Instruction& instruction)
{
    const uint8_t code = instruction.opcode;
    const unsigned general = instruction.is_wide ? 8 : instruction.prefixes & Instruction::operand_size ? 2 : 4;
    const bool is_single = instruction.prefixes & Instruction::repe;
    const bool is_double = instruction.prefixes & Instruction::repne;
    if (instruction.vector != Instruction::Vector::None)
        return 0;
    if (instruction.map == Map::OneByte) {
        if (code < 0x40)
            return code & 1 ? general : 1;
        switch (code) {
        case 0x63: return 4;
        case 0x80: case 0x84: case 0x86: case 0x88: case 0x8a:
        case 0xc0: case 0xc6: case 0xd0: case 0xd2: case 0xf6: case 0xfe:
            return 1;
        case 0x69: case 0x6b: case 0x81: case 0x83: case 0x85: case 0x87: case 0x89: case 0x8b:
        case 0xc1: case 0xc7: case 0xd1: case 0xd3: case 0xf7:
            return general;
        case 0x8f: return 8;
        case 0xff: return instruction.extension() < 2 ? general : 8;
        default: return 0;
        }
    }
    if (instruction.map != Map::TwoByte)
        return 0;
    if ((code & 0xf0) == 0x40 || (code >= 0xa3 && code <= 0xaf) || code == 0xb1 || code == 0xb3 || code == 0xba
        || code == 0xbb || code == 0xc1)
        return general;
    switch (code) {
    case 0xb0: case 0xb6: case 0xbe: case 0xc0: return 1;
    case 0xb7: case 0xbf: return 2;
    case 0x10: case 0x11: case 0x51: case 0x58: case 0x59: case 0x5a: case 0x5c: case 0x5d: case 0x5e: case 0x5f:
        return is_single ? 4 : is_double ? 8 : 16;
    case 0x2a: return is_single || is_double ? instruction.is_wide ? 8 : 4 : 0;
    case 0x2c: case 0x2d: return is_single ? 4 : is_double ? 8 : 0;
    case 0x2e: case 0x2f: return instruction.prefixes & Instruction::operand_size ? 8 : 4;
    case 0x6e: return instruction.is_wide ? 8 : 4;
    case 0x7e: return is_single || instruction.is_wide ? 8 : 4;
    case 0xd6: return 8;
    case 0x28: case 0x29: case 0x54: case 0x55: case 0x56: case 0x57: case 0x6f: case 0x7f: return 16;
    default: return 0;
    }
}

std::optional<uint8_t> number_of_memory_operand(const Instruction& instruction)
{
    const uint8_t code = instruction.opcode;
    if (instruction.vector != Instruction::Vector::None)
        return std::nullopt;
    if (instruction.map == Map::OneByte) {
        if (code < 0x40)
            return code >> 1 & 1;
        switch (code) {
        case 0x63: case 0x69: case 0x6b: case 0x8a: case 0x8b: case 0x8d: return 1;
        case 0x80: case 0x81: case 0x83: case 0x84: case 0x85: case 0x88: case 0x89:
        case 0xc0: case 0xc1: case 0xc6: case 0xc7: case 0xd0: case 0xd1: case 0xd2: case 0xd3:
        case 0xf6: case 0xf7: case 0xfe: case 0xff:
            return 0;
        default: return std::nullopt;
        }
    }
    if (instruction.map != Map::TwoByte)
        return std::nullopt;
    if ((code & 0xf0) == 0x40) // cmovcc
        return 1;
    if ((code & 0xf0) == 0x90) // setcc
        return 0;
    switch (code) {
    case 0x10: case 0x28: case 0x2a: case 0x2c: case 0x2d: case 0x2e: case 0x2f:
    case 0x51: case 0x54: case 0x55: case 0x56: case 0x57: case 0x58: case 0x59: case 0x5a:
    case 0x5c: case 0x5d: case 0x5e: case 0x5f: case 0x6e: case 0x6f:
    case 0xaf: case 0xb6: case 0xb7: case 0xb8: case 0xbc: case 0xbd: case 0xbe: case 0xbf:
        return 1;
    case 0x11: case 0x29: case 0x7f: case 0xa3: case 0xab: case 0xb0: case 0xb1: case 0xb3:
    case 0xba: case 0xbb: case 0xc0: case 0xc1: case 0xd6:
        return 0;
    case 0x7e: return instruction.prefixes & Instruction::repe ? 1 : 0;
    default: return std::nullopt;
    }
}

} // namespace bunaot::x86

// Codes of varying length, in which several sections of the image are written (image/AOTPrefixCode.h).
#pragma once

#include "support.hpp"

#include <span>
#include <vector>

namespace bunaot {

// Codes of varying length for bytes, up to 15 bits each (image/AOTPrefixCode.h). They start with a list of their places.
class PrefixCodes {
public:
    PrefixCodes() = default;
    // Checks everything that find() relies on. `bytes` must live as long as this.
    PrefixCodes(std::span<const uint8_t> bytes, unsigned count);

    size_t size() const { return m_size; } // in bytes; what they code usually follows

    struct Word {
        uint8_t byte;
        uint8_t length; // in bits; 0 if there is no such word
    };
    Word find(unsigned code, uint32_t next_15_bits) const
    {
        const Code& entry = m_codes[code];
        const uint8_t* word = entry.short_words + size_t { 2 } * (next_15_bits >> (15 - entry.short_bits));
        return word[1] ? Word { word[0], word[1] } : find_long(entry, next_15_bits);
    }

private:
    struct Code {
        const uint8_t* short_words; // two bytes for each number of `short_bits` bits
        const uint8_t* counts;      // of the words of each length
        const uint8_t* long_bytes;  // that the longer words stand for
        uint32_t first_long_word;
        unsigned short_bits;
    };
    static Word find_long(const Code&, uint32_t next_15_bits);

    std::vector<Code> m_codes;
    size_t m_size { 0 };
};

// Reads what is coded in bytes [begin, end) of `bytes`.
class PrefixReader {
public:
    PrefixReader(const PrefixCodes& codes, std::span<const uint8_t> bytes, uint64_t begin, uint64_t end)
        : m_codes(&codes)
        , m_bytes(bytes)
        , m_bit(begin * 8)
        , m_end(end * 8)
    {
        if (begin > end || end > bytes.size())
            fail("coded bytes 0x{:x}..0x{:x} are out of bounds", begin, end);
    }

    uint8_t byte(unsigned code);
    // LEB128. The first byte is in one code, the others are in another.
    uint64_t number(unsigned code_of_first, unsigned code_of_others);
    uint32_t number32(unsigned code_of_first, unsigned code_of_others);
    // LEB128 that is not coded, between aligned parts.
    uint64_t plain_number();
    // Goes to the end of a byte that was begun. The rest of it must be ones.
    void align();

    uint64_t place() const { return m_bit / 8; } // of the next byte, behind align()
    uint64_t end() const { return m_end / 8; }
    uint64_t bits_left() const { return m_end - m_bit; }

private:
    const PrefixCodes* m_codes;
    std::span<const uint8_t> m_bytes;
    uint64_t m_bit;
    uint64_t m_end;
};

} // namespace bunaot

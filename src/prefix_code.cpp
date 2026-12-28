#include "prefix_code.hpp"

namespace bunaot {

namespace {

constexpr unsigned longest_code_word = 15;
constexpr unsigned most_short_bits = 12;

} // namespace

PrefixCodes::PrefixCodes(std::span<const uint8_t> bytes, unsigned count)
{
    size_t end = (size_t { count } + 1) * sizeof(uint32_t);
    for (unsigned number = 0; number < count; ++number) {
        uint32_t place = load_from<uint32_t>(bytes, number * sizeof(uint32_t));
        unsigned short_bits = 64 - (place & 63);
        if (place >> 6 != end || short_bits > most_short_bits)
            fail("prefix code {} has a wrong place", number);
        size_t behind_short_words = end + (size_t { 2 } << short_bits);
        uint32_t first_long_word = load_from<uint16_t>(bytes, behind_short_words);
        uint32_t short_count = load_from<uint16_t>(bytes, behind_short_words + 2);
        size_t counts = behind_short_words + 4;
        size_t symbols = counts + longest_code_word;
        uint32_t symbol_count = 0;
        uint32_t counted_short = 0;
        for (unsigned length = 1; length <= longest_code_word; ++length) {
            uint32_t words = load_from<uint8_t>(bytes, counts + length - 1);
            symbol_count += words;
            if (length <= short_bits)
                counted_short += words;
        }
        end = symbols + symbol_count;
        if (counted_short != short_count || symbol_count > 256 || end > bytes.size())
            fail("prefix code {} has wrong numbers of words", number);
        m_codes.push_back({ bytes.data() + (place >> 6), bytes.data() + counts, bytes.data() + symbols + short_count,
            first_long_word, short_bits });
    }
    if (load_from<uint32_t>(bytes, count * sizeof(uint32_t)) >> 6 != end)
        fail("the prefix codes end at 0x{:x}", end);
    m_size = end;
}

PrefixCodes::Word PrefixCodes::find_long(const Code& code, uint32_t next_15_bits)
{
    const uint8_t* bytes = code.long_bytes;
    uint32_t first = code.first_long_word;
    for (unsigned length = code.short_bits + 1; length <= longest_code_word; ++length) {
        uint32_t word = next_15_bits >> (longest_code_word - length);
        uint32_t count = code.counts[length - 1];
        if (word >= first && word - first < count)
            return { bytes[word - first], static_cast<uint8_t>(length) };
        bytes += count;
        first = (first + count) << 1;
    }
    return { 0, 0 };
}

uint8_t PrefixReader::byte(unsigned code)
{
    const uint64_t place = m_bit / 8;
    uint32_t next = 0;
    if (place + 4 <= m_bytes.size()) {
        const uint8_t* bytes = m_bytes.data() + place;
        next = uint32_t { bytes[0] } << 24 | uint32_t { bytes[1] } << 16 | uint32_t { bytes[2] } << 8 | bytes[3];
    } else {
        for (uint64_t index = place; index < place + 4; ++index)
            next = next << 8 | (index < m_bytes.size() ? m_bytes[index] : 0xff);
    }
    PrefixCodes::Word word = m_codes->find(code, next << (m_bit & 7) >> 17);
    if (!word.length || word.length > m_end - m_bit)
        fail("bad code word at 0x{:x}", place);
    m_bit += word.length;
    return word.byte;
}

uint64_t PrefixReader::number(unsigned code_of_first, unsigned code_of_others)
{
    uint8_t next = byte(code_of_first);
    uint64_t value = next & 0x7f;
    for (unsigned shift = 7; next & 0x80; shift += 7) {
        if (shift >= 64)
            fail("number at 0x{:x} is too long", m_bit / 8);
        next = byte(code_of_others);
        value |= static_cast<uint64_t>(next & 0x7f) << shift;
    }
    return value;
}

uint32_t PrefixReader::number32(unsigned code_of_first, unsigned code_of_others)
{
    uint64_t value = number(code_of_first, code_of_others);
    if (value > 0xffffffff)
        fail("number 0x{:x} is too large", value);
    return static_cast<uint32_t>(value);
}

uint64_t PrefixReader::plain_number()
{
    uint64_t value = 0;
    for (unsigned shift = 0; shift < 64; shift += 7) {
        if (m_bit % 8 || bits_left() < 8)
            fail("number at 0x{:x} is cut off", m_bit / 8);
        uint8_t next = m_bytes[m_bit / 8];
        m_bit += 8;
        value |= static_cast<uint64_t>(next & 0x7f) << shift;
        if (!(next & 0x80))
            return value;
    }
    fail("number at 0x{:x} is too long", m_bit / 8);
}

void PrefixReader::align()
{
    unsigned used = m_bit % 8;
    if (!used)
        return;
    if (static_cast<uint8_t>(m_bytes[m_bit / 8] << used | (0xff >> (8 - used))) != 0xff)
        fail("byte 0x{:x} is not filled with ones", m_bit / 8);
    m_bit += 8 - used;
}

} // namespace bunaot

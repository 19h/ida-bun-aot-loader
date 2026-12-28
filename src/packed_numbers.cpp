#include "packed_numbers.hpp"

#include <array>
#include <limits>

namespace bunaot {

std::vector<uint8_t> unpack_varints(std::span<const uint8_t> packed)
{
    if (packed.empty())
        return {};
    constexpr uint32_t is_raw = 1u << 31;
    constexpr unsigned max_length = 15;
    uint32_t size = load_from<uint32_t>(packed, 0);
    std::span<const uint8_t> coded = packed.subspan(sizeof(uint32_t));
    if (size & is_raw) {
        size &= ~is_raw;
        if (size > coded.size())
            fail("{} packed bytes of {}", coded.size(), size);
        return { coded.begin(), coded.begin() + size };
    }
    if (size / 8 > coded.size())
        fail("{} packed bytes of {}", coded.size(), size);

    // 16 prefix codes, chosen by the two bytes in front. Behind the table for short words each has the number of words
    // of each length, and their bytes in the order of the words.
    struct Code {
        std::array<uint8_t, max_length> counts;
        uint64_t bytes;
    };
    std::array<Code, 16> codes;
    auto place = [&](size_t number) { return load_from<uint32_t>(coded, number * sizeof(uint32_t)); };
    for (size_t number = 0; number < codes.size(); ++number) {
        unsigned short_bits = 64 - (place(number) & 63);
        if (short_bits > max_length)
            fail("prefix code with {} short bits", short_bits);
        uint64_t counts = (place(number) >> 6) + (uint64_t { 2 } << short_bits) + 4;
        codes[number] = { load_from<std::array<uint8_t, max_length>>(coded, counts), counts + max_length };
    }

    uint64_t bit = uint64_t { place(codes.size()) >> 6 } * 8;
    std::vector<uint8_t> result;
    result.reserve(size);
    uint8_t previous = 0;
    uint8_t one_before = 0;
    while (result.size() < size) {
        const Code& code = codes[(previous >> 7) << 3 | (one_before >> 7) << 2 | (previous & 3)];
        uint32_t word = 0;
        uint32_t first_word = 0;
        uint32_t index = 0;
        unsigned length = 0;
        for (;; ++length) {
            if (length == max_length)
                fail("a packed byte has no value");
            word = word << 1 | (load_from<uint8_t>(coded, bit / 8) >> (7 - bit % 8) & 1);
            ++bit;
            uint32_t count = code.counts[length];
            if (word - first_word < count)
                break;
            index += count;
            first_word = (first_word + count) << 1;
        }
        one_before = previous;
        previous = load_from<uint8_t>(coded, code.bytes + index + (word - first_word));
        result.push_back(previous);
    }
    if ((bit + 7) / 8 != coded.size())
        fail("{} packed bytes end at {}", coded.size(), (bit + 7) / 8);
    return result;
}

uint32_t VarintReader::read()
{
    const uint64_t value = read64();
    if (value > std::numeric_limits<uint32_t>::max())
        fail("a packed number is too large");
    return static_cast<uint32_t>(value);
}

uint64_t VarintReader::read64()
{
    uint64_t value = 0;
    for (unsigned shift = 0; shift < 64; shift += 7) {
        uint8_t byte = load_from<uint8_t>(m_bytes, m_cursor++);
        if (shift == 63 && (byte & 0xfe))
            break;
        value |= uint64_t { byte & 0x7fu } << shift;
        if (byte < 0x80)
            return value;
    }
    fail("a packed number is too large");
}

} // namespace bunaot

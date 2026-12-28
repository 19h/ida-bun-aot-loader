// Numbers that tables of names have in a compact form: bytes in the code of image/AOTPrefixCode.cpp, which are LEB128.
#pragma once

#include "support.hpp"

#include <span>
#include <vector>

namespace bunaot {

std::vector<uint8_t> unpack_varints(std::span<const uint8_t> packed);

class VarintReader {
public:
    explicit VarintReader(std::span<const uint8_t> bytes)
        : m_bytes(bytes)
    {
    }

    bool at_end() const { return m_cursor >= m_bytes.size(); }
    uint32_t read();
    uint64_t read64();
    int64_t read_signed() { return zigzag(read()); }

private:
    std::span<const uint8_t> m_bytes;
    size_t m_cursor { 0 };
};

} // namespace bunaot

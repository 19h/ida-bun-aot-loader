// Texts that code compares in pieces of 1 to 8 bytes (codegen/AOTStringEmitterComparisons.cpp: branchOnBytesAt).
#pragma once

#include "function_walk.hpp"
#include "numbers.hpp"

#include <functional>
#include <string>

namespace bunaot {

// All strings of an image with 2 to 4 characters, to tell a comparison with a text from one with another number. They are
// numbers here, ascending.
std::vector<uint64_t> read_short_texts(const Image&, const Numbers&);

// Of one function.
class ComparedTexts {
public:
    // Of a piece of memory with a constant, which can be a piece of a text.
    struct Comparison {
        uint32_t at;
        uint32_t equal;     // where the code goes on after it finds equality; `none` if it does not branch
        uint32_t different;
        uint32_t object;
        uint32_t index;
        int64_t displacement;
        uint64_t constant;
        uint8_t scale;
        uint8_t width;
        uint8_t number; // of the operand
        uint8_t base;   // register
        bool is_used;
        uint32_t place; // of the constant in the code; `none` if it is a part of the instruction
    };

    // `short_texts` as read_short_texts() gives them.
    ComparedTexts(std::span<const uint8_t> code, bool is_x86, std::span<const uint64_t> short_texts)
        : m_code(code)
        , m_is_x86(is_x86)
        , m_short_texts(short_texts)
    {
    }

    void clear() { m_compared.clear(); }
    // `jump` is the conditional jump behind it, or nullptr.
    void add(const walk::Step&, const bunaot::Comparison&, uint64_t constant, const walk::Step* jump);
    // Gives every text once, at its first comparison, and all comparisons that are not with a text. `is_part` says that
    // the code compares the same place again, with all of a text.
    void find(const std::function<void(const Comparison&, const std::optional<std::string>& text, bool is_part)>& visit);

private:
    // Whether what is there first makes a value of the last comparison, so that ways that lead there still differ.
    bool uses_comparison(uint32_t at) const;
    bool continues(const Comparison& piece, const Comparison& next, int64_t start) const;
    // False if it does not agree with the bytes that are there already.
    bool append_piece(const Comparison&, size_t offset);
    // All comparisons that belong to the text whose first one is `first`: m_chain, and their bytes.
    void follow(size_t first);
    std::optional<std::string> text_of_bytes() const;

    std::span<const uint8_t> m_code;
    bool m_is_x86;
    std::span<const uint64_t> m_short_texts;
    std::vector<Comparison> m_compared;
    std::vector<uint8_t> m_bytes;
    std::vector<size_t> m_chain;
};

} // namespace bunaot

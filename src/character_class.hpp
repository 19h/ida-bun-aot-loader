// Sets of characters, and how a pattern writes them.
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace bunaot {

struct CharacterClass {
    std::array<uint64_t, 4> latin1 {};                 // a bit for each character below 256
    std::vector<std::pair<uint32_t, uint32_t>> ranges; // of the others, first and last character, ascending
    bool is_latin1_only { false };                     // nothing is known about the others
    bool is_cut { false };                             // there are more ranges

    bool has(uint32_t character) const { return character < 256 && (latin1[character / 64] >> character % 64 & 1); }
    void add(uint32_t character) { latin1[character / 64] |= uint64_t { 1 } << character % 64; }
};

// What is between ranges, from 256 on; up to the last one if there are more of them.
std::vector<std::pair<uint32_t, uint32_t>> gaps_between(const std::vector<std::pair<uint32_t, uint32_t>>& ranges, bool is_cut);

// [\w$], or the character alone if there is only one.
std::string text_of(const CharacterClass&);

} // namespace bunaot

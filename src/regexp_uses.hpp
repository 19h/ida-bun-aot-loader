// Where the code of regular expressions tests characters against tables behind it, and what it passes to shared routines.
#pragma once

#include "aot_image.hpp"

namespace bunaot {

struct RegExpUse {
    enum class Kind : uint8_t {
        Bit,          // tests `bits` of the byte that `table` has for a character
        CallWithTable, // calls `routine` with the address of `table`
        CallWithValue, // calls `routine` with `sought`
    };

    uint32_t at; // code offsets
    Kind kind;
    uint8_t bits { 0 };
    uint32_t table { 0 };
    uint32_t routine { 0 };
    uint32_t alternative { 0 };
    uint64_t sought { 0 };
};

// In the code from `start` to `end`, of one regular expression. Routines are in [first_routine, end_of_routines).
void find_regexp_uses(const Image&, uint32_t start, uint32_t end, uint32_t first_routine, uint32_t end_of_routines,
    std::vector<RegExpUse>&);

} // namespace bunaot

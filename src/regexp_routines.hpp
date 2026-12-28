// Code that compiled regular expressions share: searches for the next place where a match can start, and the like.
#pragma once

#include "aot_image.hpp"

namespace bunaot {

struct RegExpRoutine {
    enum class Kind : uint8_t { Unknown, FindClass, IsInClass, FindPrefix, ReadCharacter, FindPair, FindEither, ClearGroups, IsSameLetter };
    // What a character that is searched for stands for.
    enum class Unit : uint8_t { One, BothCases, OneOfTwo };

    Kind kind { Kind::Unknown };
    bool is_wide { false };                 // for strings of 16-bit characters
    // FindClass
    bool takes_address { false };           // of 128 bits for the ASCII characters; otherwise it takes the lower or upper 64
    bool takes_upper_half { false };
    bool finds_all_above_ascii { false };
    // FindPair
    std::array<Unit, 2> units {};
    uint32_t distance { 0 };                // from the first to the second

    std::string name() const;
    std::string comment() const;
    std::string prototype {}; // empty if one declaration cannot say it
};

// yarr/YarrSharedRoutines.cpp. The routines are generated and nothing names them, but each kind has instructions that no
// other has.
RegExpRoutine describe_regexp_routine(const Image&, uint32_t start, uint32_t end);

// What a routine looks for, as in a pattern. `sought` is the argument that has it, `alternative` the other half of a unit
// that stands for two. Empty for routines that do not take characters like that.
std::string text_of_search(const RegExpRoutine&, uint64_t sought, uint32_t alternative);
// The same from the 128 bits that some take the address of.
std::string text_of_search(const RegExpRoutine&, const std::array<uint64_t, 2>& members);

// Of a test in place (image/AOTRegExpMatcher.cpp).
std::string prototype_of_matcher(const Image&, uint32_t start, uint32_t end);

} // namespace bunaot

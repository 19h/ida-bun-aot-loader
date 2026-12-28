#include "character_class.hpp"

#include "support.hpp"

#include <algorithm>
#include <format>
#include <string_view>

namespace bunaot {

namespace {

constexpr uint32_t last_character = 0x10ffff;

struct Shorthand {
    std::string_view text;
    std::array<uint64_t, 4> latin1;
};

constexpr Shorthand shorthands[] {
    { "\\w", { 0x03ff000000000000, 0x07fffffe87fffffe, 0, 0 } },
    { "\\d", { 0x03ff000000000000, 0, 0, 0 } },
    { "\\s", { 0x0000000100003e00, 0, 0x0000000100000000, 0 } },
};

void append_character(std::string& text, uint32_t character, bool is_alone = false)
{
    const std::string_view escaped = is_alone ? "\\[.*+?(){}|/^$" : "\\[]^-";
    constexpr std::string_view controls = "tnvfr"; // from 9 on
    if (character >= 9 && character < 9 + controls.size())
        (text += '\\') += controls[character - 9];
    else if (character < 0x20 || (character >= 0x7f && character < 0xa1) || character == 0xad)
        text += std::format("\\x{:02x}", character);
    else if (character >= 0x10000)
        text += std::format("\\u{{{:x}}}", character);
    else if (character >= 0x100)
        text += std::format("\\u{:04x}", character);
    else {
        if (character < 0x80 && escaped.contains(static_cast<char>(character)))
            text += '\\';
        append_utf8(text, character);
    }
}

void append_range(std::string& text, uint32_t first, uint32_t last)
{
    constexpr uint32_t fewest_for_range = 4;
    if (last < first)
        return;
    if (last - first + 1 < fewest_for_range) {
        for (uint32_t character = first; character <= last; ++character)
            append_character(text, character);
        return;
    }
    append_character(text, first);
    text += '-';
    append_character(text, last);
}

} // namespace

std::vector<std::pair<uint32_t, uint32_t>> gaps_between(const std::vector<std::pair<uint32_t, uint32_t>>& ranges, bool is_cut)
{
    std::vector<std::pair<uint32_t, uint32_t>> result;
    uint32_t next = 256;
    for (const auto& [first, last] : ranges) {
        if (first > next)
            result.emplace_back(next, first - 1);
        next = std::max(next, std::min(last, last_character) + 1);
    }
    if (next <= last_character && !is_cut)
        result.emplace_back(next, last_character);
    return result;
}

namespace {

CharacterClass inverted(const CharacterClass& set)
{
    CharacterClass result;
    result.is_latin1_only = set.is_latin1_only;
    for (size_t word = 0; word < set.latin1.size(); ++word)
        result.latin1[word] = ~set.latin1[word];
    result.ranges = gaps_between(set.ranges, set.is_latin1_only);
    return result;
}

std::string text_in_brackets(CharacterClass rest, std::string_view begin)
{
    std::string text(begin);
    for (const Shorthand& shorthand : shorthands) {
        const bool is_whole = std::ranges::equal(
            shorthand.latin1, rest.latin1, [](uint64_t part, uint64_t all) { return (part & all) == part; });
        // \s has members above 255 too.
        if (!is_whole || (shorthand.text == "\\s" && !rest.is_latin1_only))
            continue;
        text += shorthand.text;
        for (size_t word = 0; word < rest.latin1.size(); ++word)
            rest.latin1[word] &= ~shorthand.latin1[word];
    }
    for (uint32_t character = 0; character < 256; ++character) {
        if (!rest.has(character))
            continue;
        uint32_t last = character;
        while (rest.has(last + 1))
            ++last;
        const uint32_t next = last + 1;
        if (last == 255 && !rest.ranges.empty() && rest.ranges.front().first == 256) {
            last = rest.ranges.front().second;
            rest.ranges.erase(rest.ranges.begin());
        }
        append_range(text, character, last);
        character = next;
    }
    for (const auto& [first, last] : rest.ranges)
        append_range(text, first, last);
    if (text == "[\\w" || text == "[\\d" || text == "[\\s")
        return text.substr(1);
    return text + (rest.is_cut ? "…]" : "]");
}

} // namespace

std::string text_of(const CharacterClass& set)
{
    unsigned count = 0;
    uint32_t only = 0;
    for (uint32_t character = 0; character < 256; ++character) {
        if (set.has(character)) {
            ++count;
            only = character;
        }
    }
    if (set.ranges.size() == 1 && set.ranges[0].first == set.ranges[0].second) {
        ++count;
        only = set.ranges[0].first;
    } else if (!set.ranges.empty())
        count = 2;
    if (count == 1 && !set.is_cut) {
        std::string text;
        append_character(text, only, true);
        return text == " " ? "[ ]" : text;
    }
    std::string text = text_in_brackets(set, "[");
    if (set.is_cut)
        return text;
    // What is not in the class, if that is clearly shorter.
    std::string others = text_in_brackets(inverted(set), "[^");
    return others.size() * 4 < text.size() * 3 ? others : text;
}

} // namespace bunaot

#include "options.hpp"

#include <algorithm>
#include <charconv>
#include <iterator>
#include <ranges>

namespace bunaot {

namespace {

// In the order of the enum Topic.
constexpr std::string_view topics[] { "source", "property", "argument", "call", "control", "data", "note" };

constexpr std::pair<std::string_view, bool Options::*> groups[] {
    { "pseudocode", &Options::pseudocode },
    { "handlers", &Options::handlers },
    { "lines", &Options::lines },
    { "operands", &Options::operands },
    { "types", &Options::types },
    { "prototypes", &Options::prototypes },
    { "registers", &Options::registers },
    { "references", &Options::references },
    { "folders", &Options::folders },
    { "strings", &Options::strings },
    { "patches", &Options::patches },
};

bool leave_out(Options& options, std::string_view group)
{
    if (group == "comments") {
        options.topics = 0;
        return true;
    }
    if (auto topic = std::ranges::find(topics, group); topic != std::end(topics)) {
        options.topics &= ~(1u << (topic - topics));
        return true;
    }
    auto known = std::ranges::find(groups, group, [](const auto& entry) { return entry.first; });
    if (known == std::end(groups))
        return false;
    options.*known->second = false;
    return true;
}

bool set_base(Options& options, std::string_view digits)
{
    uint64_t base = 0;
    if (digits.starts_with("0x"))
        digits.remove_prefix(2);
    auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), base, 16);
    if (error != std::errc() || end != digits.data() + digits.size() || base & 0xfff)
        return false;
    options.base = base;
    return true;
}

bool apply(Options& options, std::string_view word)
{
    if (word == "executable")
        return options.executable = true;
    if (word.starts_with("base="))
        return set_base(options, word.substr(5));
    if (word.starts_with("no-"))
        return leave_out(options, word.substr(3));
    return word.empty();
}

} // namespace

Options Options::parse(std::string_view text, std::vector<std::string>& unknown)
{
    Options options;
    for (auto part : text | std::views::split(',')) {
        std::string_view word(part.begin(), part.end());
        if (!apply(options, word))
            unknown.emplace_back(word);
    }
    return options;
}

} // namespace bunaot

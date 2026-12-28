// What the calls and branches of the code show that no table of the image says: which functions never return, and which
// parts of a function a decompiler only shows if they are functions of their own.
#pragma once

#include "annotations.hpp"
#include "aot_image.hpp"
#include "side_table_reader.hpp"

#include <optional>

namespace bunaot {

class CodeParts {
public:
    // With `separates_handlers`, a handler of exceptions becomes a function. Nothing in the code leads to it, so a
    // decompiler leaves it out otherwise.
    CodeParts(const Image&, bool separates_handlers);

    // Completes a list of all functions, which is ascending and has their ends. Afterwards the end of a function that was
    // taken apart is that of its first piece. Places in functions that others call or that exceptions lead to get a name.
    // That of a handler, js_load__catch_4b, says what the comment of SideTables at its start says.
    void complete(std::vector<CodeItem>&, Annotations&) const;

    // The pieces of functions that are not the first ones, ascending.
    const std::vector<CodeTail>& tails() const { return m_tails; }

    // For each function that is left, places outside of it where it goes. Some can lead back into the same one.
    const std::vector<CodeExit>& exits() const { return m_exits; }

    // ARM64: words behind calls that are numbers for the callee, which returns behind them. On x86-64 they are part of
    // a `test eax, number`.
    const std::vector<uint32_t>& numbers() const { return m_numbers; }

    // Code in units that no code leads to, such as where a function goes on after an `await`.
    const std::vector<uint32_t>& unreached() const { return m_unreached; }

private:
    enum class Then : uint8_t { GoesOn, Stops, Unknown };
    struct Call {
        uint32_t target;
        Then then;
        auto operator<=>(const Call&) const = default;
    };
    // Second entry of a unit, a few bytes behind the first: direct calls skip the instructions that load what the caller
    // has in registers already.
    struct Entry {
        uint32_t at;
        bool is_recursive; // the unit itself calls it
        auto operator<=>(const Entry&) const = default;
    };
    enum class HandlerKind : uint8_t { Catch, Finally, Unclear };
    struct Handler {
        uint32_t at;
        HandlerKind kind;
    };
    struct Results;
    class UnitWalk;

    void read_unit(size_t index, const SideTableReader*, Results&) const;
    std::optional<uint32_t> read_calls(uint32_t start, uint32_t end, Results&) const;
    bool is_inside_unit(uint32_t place) const;
    static void find_unreached(uint32_t start, uint32_t end, Results&);
    void read_handlers(uint32_t unit, uint32_t start, uint32_t end, const SideTableReader&, Results&) const;
    void find_functions_without_return(std::vector<Call>);
    std::vector<Handler> handlers_with_kinds(const Annotations&) const;
    CodeItem part_of(const CodeItem& unit, const CodeTail& first, std::span<const Handler>) const;

    const Image& m_image;
    std::vector<uint32_t> m_without_return;
    std::vector<uint32_t> m_numbers;
    std::vector<uint32_t> m_unreached;
    std::vector<Entry> m_entries; // ascending, like all of these
    std::vector<Handler> m_handlers;
    std::vector<CodeTail> m_firsts; // the first pieces of the functions that units were divided into
    std::vector<CodeTail> m_tails;
    std::vector<CodeExit> m_exits;
};

// A regular expression puts the addresses where it goes on after a failed match on the stack and jumps to them from there.
// These are the only addresses of code that it takes. Code offsets.
std::vector<uint32_t> targets_in_regexps(const Image&, std::span<const CodeItem>);

} // namespace bunaot

#include "code_parts.hpp"

#include "arm64.hpp"
#include "x86.hpp"

#include <algorithm>
#include <array>
#include <iterator>
#include <optional>
#include <utility>

namespace bunaot {

namespace {

enum class Transfer : uint8_t {
    Call,
    Branch, // or the next instruction
    Jump,
    Stop,   // return, or a jump to where a register says
    Trap,
};

// x86-64: emitUnreachable in image/AOTRelocation.cpp. No disassembler knows this byte.
constexpr uint8_t unknown_trap = 0xd6;

struct Step {
    Transfer transfer;
    uint32_t start; // code offsets
    uint32_t end;   // of the instruction and of the numbers behind it
    uint32_t target { none };
};

// Calls visit(step) for the calls and branches in [start, end), and start_at(offset) for every instruction. False if there
// is something else than instructions.
template<typename Start, typename Visit>
bool walk_x86(std::span<const uint8_t> code, uint32_t start, uint32_t end, Start&& start_at, Visit&& visit)
{
    x86::Instruction instruction;
    for (uint32_t at = start; at < end; at += instruction.length) {
        if (!x86::decode(code.subspan(at, end - at), instruction))
            return false;
        start_at(at);
        const uint32_t next = at + instruction.length;
        const auto target = static_cast<uint32_t>(instruction.target(at));
        if (instruction.is_call())
            visit(Step { Transfer::Call, at, next, target });
        else if (instruction.is_conditional_jump())
            visit(Step { Transfer::Branch, at, next, target });
        else if (instruction.is_jump())
            visit(Step { Transfer::Jump, at, next, target });
        else if (instruction.is_trap())
            visit(Step { Transfer::Trap, at, next });
        else if (instruction.ends_flow())
            visit(Step { Transfer::Stop, at, next });
    }
    return true;
}

// Whether a function finds a number behind its call and returns behind that (stubs/AOTStubsConstants.cpp:
// generateCreateConstantAtSite). Other words that are no instructions are traps.
bool takes_number(std::span<const uint8_t> code, uint32_t function)
{
    constexpr uint32_t skip_number = 0x910013de; // add x30, x30, 4
    constexpr uint32_t size_of_search = 0x100;
    for (uint32_t at = function; at + 4 <= code.size() && at - function < size_of_search; at += 4) {
        const uint32_t word = load_from<uint32_t>(code, at);
        if (word == skip_number)
            return true;
        if (arm64::decode(word).ends_flow())
            return false;
    }
    return false;
}

template<typename Start, typename Visit>
void walk_arm64(std::span<const uint8_t> code, uint32_t start, uint32_t end, Start&& start_at, Visit&& visit)
{
    using arm64::Operation;
    constexpr uint32_t end_of_udf = 0x10000;
    for (uint32_t at = start; at + 4 <= end; at += 4) {
        const arm64::Instruction instruction = arm64::decode(load_from<uint32_t>(code, at));
        start_at(at);
        const auto target = static_cast<uint32_t>(instruction.target(at));
        switch (instruction.operation) {
        case Operation::Call: {
            const bool is_udf = at + 8 <= end && load_from<uint32_t>(code, at + 4) < end_of_udf;
            const bool has_number = is_udf && takes_number(code, target);
            visit(Step { Transfer::Call, at, at + (has_number ? 8 : 4), target });
            at += has_number ? 4 : 0;
            break;
        }
        case Operation::ConditionalJump: visit(Step { Transfer::Branch, at, at + 4, target }); break;
        case Operation::Jump: visit(Step { Transfer::Jump, at, at + 4, target }); break;
        case Operation::Trap: visit(Step { Transfer::Trap, at, at + 4 }); break;
        default:
            if (instruction.ends_flow())
                visit(Step { Transfer::Stop, at, at + 4 });
            break;
        }
    }
}

template<typename T>
void sort_unique(std::vector<T>& values)
{
    std::ranges::sort(values);
    const auto repeated = std::ranges::unique(values);
    values.erase(repeated.begin(), repeated.end());
}

template<typename T>
void append(std::vector<T>& target, const std::vector<T>& source)
{
    target.insert(target.end(), source.begin(), source.end());
}

} // namespace

// What one thread finds.
struct CodeParts::Results {
    // Of the unit at hand: every instruction, and every call and branch.
    std::vector<uint32_t> instructions;
    std::vector<Step> steps;
    std::vector<uint32_t> targets;
    SideTable side_table;

    std::vector<Call> calls;
    std::vector<uint32_t> numbers;
    std::vector<uint32_t> unreached;
    std::vector<Entry> entries;
    std::vector<Handler> handlers;
    std::vector<CodeTail> firsts;
    std::vector<CodeTail> tails;
    std::vector<CodeExit> exits;
};

// Takes a unit apart: the code that only exceptions lead to becomes one function for each handler, and the code behind an
// entry that the unit itself calls another one, since the decompiler refuses a function that calls its own middle.
class CodeParts::UnitWalk {
public:
    UnitWalk(uint32_t start, uint32_t end, Results& results)
        : m_start(start)
        , m_end(end)
        , m_starts(results.instructions)
        , m_steps(results.steps)
        , m_results(results)
    {
    }

    void divide(std::optional<uint32_t> second_entry, std::span<const Handler> handlers)
    {
        if (!find_blocks(second_entry, handlers))
            return;
        if (second_entry && is_trap(index_of(*second_entry)))
            second_entry.reset(); // no function starts with one
        follow(m_start, in_function, 0);
        if (second_entry)
            follow(*second_entry, in_function, 0);
        for (const Handler& handler : handlers)
            follow(handler.at, in_handler, in_function);
        // What neither the start nor a handler leads to can still be reached, through a table of addresses.
        for (size_t index = 0; index < m_blocks.size(); ++index) {
            if (!m_blocks[index].marks && !is_trap(index))
                follow(m_blocks[index].start, in_function, 0);
        }
        for (const Handler& handler : handlers) {
            if (Block& block = m_blocks[index_of(handler.at)]; !(block.marks & in_function) && block.owner == none)
                own(handler.at);
        }
        for (Block& block : m_blocks) {
            if (block.owner == none && block.marks & in_function)
                block.owner = second_entry && block.start >= *second_entry ? *second_entry : m_start;
        }
        write();
    }

private:
    static constexpr uint8_t in_function = 1;
    static constexpr uint8_t in_handler = 2;

    struct Block {
        uint32_t start;
        uint32_t step { none }; // the branch at its end
        uint8_t marks { 0 };
        uint32_t owner { none }; // start of the function that it will be in
    };

    bool find_blocks(std::optional<uint32_t> second_entry, std::span<const Handler> handlers)
    {
        std::vector<uint32_t> places { m_start };
        if (second_entry)
            places.push_back(*second_entry);
        for (const Handler& handler : handlers)
            places.push_back(handler.at);
        for (const Step& step : m_steps) {
            if (step.transfer == Transfer::Call)
                continue;
            if (step.end < m_end)
                places.push_back(step.end);
            if (step.target >= m_start && step.target < m_end)
                places.push_back(step.target);
        }
        sort_unique(places);
        auto start = m_starts.begin();
        auto step = m_steps.begin();
        for (size_t index = 0; index < places.size(); ++index) {
            start = std::lower_bound(start, m_starts.end(), places[index]);
            if (start == m_starts.end() || *start != places[index])
                return false; // it is in the middle of an instruction
            Block block { places[index] };
            const uint32_t end = index + 1 < places.size() ? places[index + 1] : m_end;
            for (; step != m_steps.end() && step->start < end; ++step) {
                if (step->transfer != Transfer::Call)
                    block.step = static_cast<uint32_t>(step - m_steps.begin());
            }
            m_blocks.push_back(block);
        }
        return true;
    }

    // Of the block that starts at one of the places above.
    size_t index_of(uint32_t place) const
    {
        return static_cast<size_t>(std::ranges::lower_bound(m_blocks, place, {}, &Block::start) - m_blocks.begin());
    }

    bool is_trap(size_t index) const
    {
        const Block& block = m_blocks[index];
        return block.step != none && m_steps[block.step].transfer == Transfer::Trap && m_steps[block.step].start == block.start;
    }

    // Calls visit(block) for the block at `from` and all that it leads to, as long as that returns true.
    template<typename Visit>
    void walk(uint32_t from, Visit&& visit)
    {
        m_open.assign(1, index_of(from));
        while (!m_open.empty()) {
            const size_t index = m_open.back();
            m_open.pop_back();
            if (index >= m_blocks.size() || !visit(m_blocks[index]))
                continue;
            const Step* step = m_blocks[index].step != none ? &m_steps[m_blocks[index].step] : nullptr;
            if (!step || step->transfer == Transfer::Branch)
                m_open.push_back(index + 1);
            if (step && step->target >= m_start && step->target < m_end)
                m_open.push_back(index_of(step->target));
        }
    }

    void follow(uint32_t from, uint8_t mark, uint8_t limits)
    {
        walk(from, [&](Block& block) {
            if (block.marks & (mark | limits))
                return false;
            block.marks |= mark;
            return true;
        });
    }

    void own(uint32_t handler)
    {
        walk(handler, [&](Block& block) {
            if (block.marks & in_function || block.owner != none)
                return false;
            block.owner = handler;
            return true;
        });
    }

    void write()
    {
        if (std::ranges::all_of(m_blocks, [&](const Block& block) { return block.owner == none || block.owner == m_start; }))
            return;
        // What nothing leads to stays with the code in front of it. So does a trap: a function made of nothing else helps
        // nobody, and IDA has no instruction for some of them.
        for (size_t index = 1; index < m_blocks.size(); ++index) {
            if (m_blocks[index].owner == none || is_trap(index))
                m_blocks[index].owner = m_blocks[index - 1].owner;
        }
        for (const Block& block : m_blocks) {
            const uint32_t target = block.step != none ? m_steps[block.step].target : none;
            if (target < m_start || target >= m_end)
                continue;
            if (const size_t index = index_of(target); m_blocks[index].owner != block.owner)
                m_results.exits.push_back({ m_steps[block.step].start, target, is_trap(index) });
        }
        for (size_t index = 0; index < m_blocks.size();) {
            const uint32_t start = m_blocks[index].start;
            const uint32_t owner = m_blocks[index].owner;
            while (++index < m_blocks.size() && m_blocks[index].owner == owner && m_blocks[index].start != owner) { }
            const uint32_t end = index < m_blocks.size() ? m_blocks[index].start : m_end;
            (start == owner ? m_results.firsts : m_results.tails).push_back({ start, end, owner });
        }
    }

    uint32_t m_start;
    uint32_t m_end;
    std::span<const uint32_t> m_starts;
    std::span<const Step> m_steps;
    Results& m_results;
    std::vector<Block> m_blocks;
    std::vector<size_t> m_open;
};

CodeParts::CodeParts(const Image& image, bool separates_handlers)
    : m_image(image)
{
    const std::span<const uint32_t> starts = image.function_starts();
    std::optional<SideTableReader> side_tables;
    if (separates_handlers) {
        try {
            side_tables.emplace(image);
        } catch (const FormatError&) {
            // SideTables tells about it.
        }
    }
    std::vector<Results> results(max_workers);
    parallel_for(starts.size(), [&](size_t first, size_t last, unsigned worker) {
        Results& result = results[worker];
        for (size_t index = first; index < last; ++index)
            read_unit(index, side_tables ? &*side_tables : nullptr, result);
        sort_unique(result.calls);
        sort_unique(result.exits);
    });

    std::vector<Call> calls;
    for (const Results& result : results) {
        append(calls, result.calls);
        append(m_numbers, result.numbers);
        append(m_unreached, result.unreached);
        append(m_entries, result.entries);
        append(m_handlers, result.handlers);
        append(m_firsts, result.firsts);
        append(m_tails, result.tails);
        append(m_exits, result.exits);
    }
    find_functions_without_return(std::move(calls));
    std::ranges::sort(m_entries, [](const Entry& left, const Entry& right) {
        return left.at != right.at ? left.at < right.at : left.is_recursive > right.is_recursive;
    });
    auto repeated = std::ranges::unique(m_entries, {}, &Entry::at);
    m_entries.erase(repeated.begin(), repeated.end());
}

void CodeParts::read_unit(size_t index, const SideTableReader* side_tables, Results& results) const
{
    // The last one of the starts is an end. The shared code, where calls go on as well, takes its turn.
    const std::span<const uint32_t> starts = m_image.function_starts();
    const bool is_unit = index + 1 < starts.size();
    const uint32_t start = is_unit ? starts[index] : 0;
    const uint64_t limit = is_unit ? starts[index + 1] : m_image.header().shared_code_size;
    const auto end = static_cast<uint32_t>(std::min<uint64_t>(limit, m_image.code().size()));
    if (start >= end)
        return;
    results.instructions.clear();
    results.steps.clear();
    auto start_at = [&](uint32_t at) { results.instructions.push_back(at); };
    auto visit = [&](const Step& step) { results.steps.push_back(step); };
    bool is_code = true;
    if (m_image.is_x86())
        is_code = walk_x86(m_image.code(), start, end, start_at, visit);
    else
        walk_arm64(m_image.code(), start, end, start_at, visit);

    for (const Step& step : results.steps) {
        if (step.transfer != Transfer::Jump && step.transfer != Transfer::Branch)
            continue;
        if (m_image.is_x86() && step.target < end && m_image.code()[step.target] == unknown_trap) {
            results.exits.push_back({ step.start, step.target, true });
        } else if (is_unit && (step.target < start || step.target >= end) && is_inside_unit(step.target)) {
            // A call at the end of a function, which skips the start of the callee like others.
            results.exits.push_back({ step.start, step.target, false });
            results.entries.push_back({ step.target, false });
        }
    }
    std::optional<uint32_t> second_entry = read_calls(start, end, results);
    if (!is_unit)
        return;
    // Some checks of arguments have the jump for all that fail in front of them, and calls skip it. A decompiler starts there
    // and sees nothing else.
    if (!results.steps.empty()) {
        const Step& first = results.steps.front();
        const bool is_away = first.transfer == Transfer::Jump && (first.target < start || first.target >= end);
        const bool is_followed_by_trap = results.steps.size() > 1 && results.steps[1].transfer == Transfer::Trap
            && results.steps[1].start == first.end;
        if (is_away && first.start == start && first.end < end && !is_followed_by_trap) {
            second_entry = first.end;
            results.entries.push_back({ first.end, false });
        }
    }
    if (is_code)
        find_unreached(start, end, results);
    const size_t first_handler = results.handlers.size();
    if (side_tables && index < side_tables->count())
        read_handlers(static_cast<uint32_t>(index), start, end, *side_tables, results);
    const std::span<const Handler> handlers = std::span(results.handlers).subspan(first_handler);
    if (is_code && (second_entry || !handlers.empty()))
        UnitWalk(start, end, results).divide(second_entry, handlers);
}

// Whether it is neither the start of a unit nor in the code that all units share.
bool CodeParts::is_inside_unit(uint32_t place) const
{
    const std::span<const uint32_t> starts = m_image.function_starts();
    return place >= starts.front() && place < starts.back() && !std::ranges::binary_search(starts, place);
}

void CodeParts::find_unreached(uint32_t start, uint32_t end, Results& results)
{
    const std::vector<Step>& steps = results.steps;
    results.targets.clear();
    for (const Step& step : steps) {
        if (step.target >= start && step.target < end)
            results.targets.push_back(step.target);
    }
    std::ranges::sort(results.targets);
    for (size_t index = 0; index < steps.size(); ++index) {
        const Step& step = steps[index];
        const bool goes_on = step.transfer == Transfer::Call || step.transfer == Transfer::Branch;
        if (goes_on || step.end >= end || std::ranges::binary_search(results.targets, step.end))
            continue;
        const Step* next = index + 1 < steps.size() ? &steps[index + 1] : nullptr;
        if (!next || next->transfer != Transfer::Trap || next->start != step.end)
            results.unreached.push_back(step.end);
    }
}

// Returns the first place of the unit that the unit itself calls.
std::optional<uint32_t> CodeParts::read_calls(uint32_t start, uint32_t end, Results& results) const
{
    const std::vector<Step>& steps = results.steps;
    std::optional<uint32_t> second_entry;
    for (size_t index = 0; index < steps.size(); ++index) {
        const Step& step = steps[index];
        if (step.transfer != Transfer::Call)
            continue;
        if (!m_image.is_x86() && step.end - step.start > 4)
            results.numbers.push_back(step.start + 4);
        const bool is_trapped = index + 1 < steps.size() && steps[index + 1].transfer == Transfer::Trap
            && steps[index + 1].start == step.end;
        results.calls.push_back({ step.target, step.end >= end ? Then::Unknown : is_trapped ? Then::Stops : Then::GoesOn });
        if (!is_inside_unit(step.target))
            continue;
        const bool is_recursive = step.target > start && step.target < end;
        results.entries.push_back({ step.target, is_recursive });
        if (is_recursive)
            second_entry = std::min(second_entry.value_or(step.target), step.target);
    }
    return second_entry;
}

void CodeParts::read_handlers(
    uint32_t unit, uint32_t start, uint32_t end, const SideTableReader& side_tables, Results& results) const
{
    const size_t first = results.handlers.size();
    try {
        side_tables.read(unit, results.side_table);
        for (const HandlerRow& row : results.side_table.handlers) {
            if (row.target && row.target < end - start)
                results.handlers.push_back({ start + row.target, HandlerKind::Unclear });
        }
    } catch (const FormatError&) {
        results.handlers.resize(first);
    }
    auto added = std::ranges::subrange(results.handlers.begin() + static_cast<ptrdiff_t>(first), results.handlers.end());
    std::ranges::stable_sort(added, {}, &Handler::at);
    auto repeated = std::ranges::unique(added, {}, &Handler::at);
    results.handlers.erase(repeated.begin(), repeated.end());
}

// The compiler puts a trap (emitUnreachable) or padding (emitPadding, both in image/AOTRelocation.cpp) behind the call of a
// function that does not return. The image has all callers, so a function counts if no call of it goes on. A call at the end
// of a unit says nothing: it can return into the next unit, such as the body of an async function.
void CodeParts::find_functions_without_return(std::vector<Call> calls)
{
    std::ranges::sort(calls); // of each target, a call that goes on comes first, and one that says nothing last
    for (size_t index = 0; index < calls.size(); ++index) {
        const bool is_first = !index || calls[index - 1].target != calls[index].target;
        if (is_first && calls[index].then == Then::Stops)
            m_without_return.push_back(calls[index].target);
    }
}

// Of a function that is not where the unit starts.
CodeItem CodeParts::part_of(const CodeItem& unit, const CodeTail& first, std::span<const Handler> handlers) const
{
    CodeItem part { .code_start = first.code_start, .code_end = first.code_end, .index = unit.index, .kind = ItemKind::Part };
    part.folder = unit.folder;
    const std::string of_unit = unit.name.empty() ? "the function in front of this" : unit.name;
    auto handler = std::ranges::lower_bound(handlers, first.code_start, {}, &Handler::at);
    if (handler == handlers.end() || handler->at != first.code_start) {
        auto entry = std::ranges::lower_bound(m_entries, first.code_start, {}, &Entry::at);
        const bool is_recursive = entry != m_entries.end() && entry->at == first.code_start && entry->is_recursive;
        part.comment = is_recursive ? "the rest of the function in front of this, which calls it from here on"
                                    : "the checks of " + of_unit + ", which is only the jump that they take when one fails";
        return part;
    }
    part.kind = ItemKind::Handler;
    part.handler_kind = static_cast<uint8_t>(handler->kind);
    part.prototype = m_image.is_x86()
        ? "__int64 __usercall f@<rax>(char *frame@<rbp>, AOTInstancePointer inst@<r13>, JSCell *cage@<r14>)"
        : "__int64 __usercall f@<X0>(char *frame@<X29>, AOTInstancePointer inst@<X26>, JSCell *cage@<X25>, __int64 numberTag@<X27>, "
          "__int64 notCellMask@<X28>)";
    constexpr std::string_view kinds[] { "catch", "finally", "catch or finally" };
    part.comment = std::format("{} of {}, in whose frame it runs", kinds[static_cast<size_t>(handler->kind)], of_unit);
    return part;
}

// The type in the side tables does not tell `catch` from `finally` in functions that suspend. SideTables finds that out, as
// far as it can, and says it in a comment at the handler.
std::vector<CodeParts::Handler> CodeParts::handlers_with_kinds(const Annotations& notes) const
{
    std::vector<Handler> handlers = m_handlers;
    const uint64_t code = m_image.place_of_code(0);
    for (const Comment& comment : notes.comments) {
        if (comment.topic != Topic::Control || comment.at < code)
            continue;
        auto handler = std::ranges::lower_bound(handlers, comment.at - code, {}, &Handler::at);
        if (handler == handlers.end() || handler->at != comment.at - code)
            continue;
        if (comment.text.starts_with("finally"))
            handler->kind = HandlerKind::Finally;
        else if (comment.text.starts_with("catch") && !comment.text.starts_with("catch or"))
            handler->kind = HandlerKind::Catch;
    }
    return handlers;
}

void CodeParts::complete(std::vector<CodeItem>& code, Annotations& notes) const
{
    for (CodeItem& item : code)
        item.noreturn |= std::ranges::binary_search(m_without_return, item.code_start);

    auto unit_at = [&](uint32_t place) -> CodeItem* {
        auto next = std::ranges::upper_bound(code, place, {}, &CodeItem::code_start);
        return next != code.begin() && place < std::prev(next)->code_end ? &*std::prev(next) : nullptr;
    };
    const std::vector<Handler> handlers = handlers_with_kinds(notes);
    std::vector<CodeItem> parts;
    for (const CodeTail& first : m_firsts) {
        if (const CodeItem* unit = unit_at(first.code_start); unit && unit->code_start != first.code_start)
            parts.push_back(part_of(*unit, first, handlers));
    }
    auto name = [&](uint32_t place, std::string text) {
        auto part = std::ranges::lower_bound(parts, place, {}, &CodeItem::code_start);
        const bool is_part = part != parts.end() && part->code_start == place;
        if (is_part)
            part->name = std::move(text);
        else
            notes.names.push_back({ m_image.place_of_code(place), std::move(text) });
        return is_part;
    };
    const CodeItem* last = nullptr;
    for (const Entry& entry : m_entries) {
        CodeItem* unit = unit_at(entry.at);
        if (!unit || unit->code_start == entry.at || unit->name.empty())
            continue;
        const bool is_first = unit != std::exchange(last, unit);
        std::string text = unit->name + (is_first ? "__inner" : std::format("__inner_{:X}", entry.at - unit->code_start));
        if (name(entry.at, text) && !entry.is_recursive)
            unit->comment += (unit->comment.empty() ? "" : "\n") + ("only the jump for what fails, the checks are in " + text);
    }
    constexpr size_t most_handlers = 8;
    size_t count = 0; // of the handlers of `last` that are functions
    last = nullptr;
    for (const Handler& handler : handlers) {
        CodeItem* unit = unit_at(handler.at);
        if (!unit || unit->name.empty())
            continue;
        constexpr std::string_view words[] { "catch", "finally", "handler" };
        const std::string_view word = words[static_cast<size_t>(handler.kind)];
        std::string text = std::format("{}__{}_{:x}", unit->name, word, handler.at - unit->code_start);
        if (!name(handler.at, text))
            continue;
        count = unit == std::exchange(last, unit) ? count + 1 : 1;
        if (count == 1)
            unit->comment += (unit->comment.empty() ? "" : "\n") + ("handlers, which its pseudocode does not have: " + text);
        else if (count <= most_handlers)
            unit->comment += ", " + text;
        else if (count == most_handlers + 1)
            unit->comment += ", ...";
    }

    for (const CodeTail& first : m_firsts) {
        auto unit = std::ranges::lower_bound(code, first.code_start, {}, &CodeItem::code_start);
        if (unit != code.end() && unit->code_start == first.code_start)
            unit->code_end = first.code_end;
    }
    code.insert(code.end(), std::make_move_iterator(parts.begin()), std::make_move_iterator(parts.end()));
    std::ranges::sort(code, {}, &CodeItem::code_start);
}

std::vector<uint32_t> targets_in_regexps(const Image& image, std::span<const CodeItem> items)
{
    std::vector<uint32_t> targets;
    for (const CodeItem& item : items) {
        const uint64_t end = std::min<uint64_t>(item.code_end, image.code().size());
        if (item.kind != ItemKind::RegExp || item.code_start >= end)
            continue;
        const std::span<const uint8_t> code = image.code().subspan(item.code_start, end - item.code_start);
        auto add = [&](uint64_t target) {
            if (target < code.size())
                targets.push_back(item.code_start + static_cast<uint32_t>(target));
        };
        if (!image.is_x86()) {
            for (uint32_t at = 0; at + 4 <= code.size(); at += 4) {
                const arm64::Instruction word = arm64::decode(load_from<uint32_t>(code, at));
                if (word.operation == arm64::Operation::Address)
                    add(word.target(at));
            }
            continue;
        }
        x86::Instruction instruction;
        for (uint32_t at = 0; at < code.size() && x86::decode(code.subspan(at), instruction); at += instruction.length) {
            if (instruction.is(0x8d) && instruction.is_rip_relative) // lea
                add(instruction.address(at));
        }
    }
    return targets;
}

} // namespace bunaot

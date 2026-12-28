#include "side_tables.hpp"

#include "register_use.hpp"
#include "control_flow.hpp"
#include "x86.hpp"

#include <algorithm>
#include <atomic>
#include <map>
#include <mutex>
#include <tuple>
#include <utility>

namespace bunaot {

namespace {

constexpr uint16_t no_builtin = 0xffff;
// What the program compiles from text while it runs has lines of its own, from here on.
constexpr uint32_t first_line_of_text = 1u << 30;

// "a, b, c and 5 more"
std::string joined(const std::vector<std::string>& parts, size_t most)
{
    std::string result;
    size_t shown = std::min(parts.size(), most);
    for (size_t index = 0; index < shown; ++index)
        (result += index ? ", " : "") += parts[index];
    if (parts.size() > shown)
        result += std::format(" and {} more", parts.size() - shown);
    return result;
}

// Chains of calls are long. Their end is what is called here, their start is what it is about.
std::string shortened(std::string_view text)
{
    constexpr size_t longest = 110;
    constexpr size_t longest_end = 44;
    if (text.size() <= longest)
        return printable(text, longest);
    size_t end = text.size() - longest_end;
    while (end < text.size() && (static_cast<uint8_t>(text[end]) & 0xc0) == 0x80)
        ++end;
    return printable(text, longest - longest_end) + printable(text.substr(end), longest);
}

std::string name_of_file(std::string_view path)
{
    size_t slash = path.rfind('/');
    // There are many index.js.
    if (slash != std::string_view::npos && slash && path.substr(slash + 1).starts_with("index."))
        slash = path.rfind('/', slash - 1);
    return printable(slash == std::string_view::npos ? path : path.substr(slash + 1), 80);
}

// rt_Throw_of_rax, stub_CallOperation_VoidWithInstanceWithoutPoll__operationAOTThrow, but not rt_ThrowNotIterable.
bool is_throw(std::string_view entry)
{
    return entry == "rt_Throw" || entry.starts_with("rt_Throw_") || entry.ends_with("__operationAOTThrow");
}

// Stubs of operators such as + and ===. What it converts first for them has the same place (stubs/AOTStubFamilies.def).
bool takes_two_operands(std::string_view entry)
{
    if (entry.starts_with("stub_"))
        entry.remove_prefix(5);
    static constexpr std::array<std::string_view, 7> families {
        "BinaryOperation", "BinaryWithDouble", "Concatenate", "Equal", "StringEquals", "DistinctStringsAreEqual", "ToString",
    };
    return std::ranges::any_of(families, [&](std::string_view family) { return entry.starts_with(family); });
}

} // namespace

// All that is known about one function.
struct SideTables::Unit {
    uint32_t number;
    uint32_t code_start;
    uint32_t code_end;
    const SideTable& table;
    std::vector<SourcePosition> positions {}; // by the numbers of the sites; empty if there are none
};

struct SideTables::Handler {
    uint32_t target;
    HandlerType type;
    std::vector<std::pair<uint32_t, uint32_t>> ranges {}; // offsets in the unit
    std::string_view name {};
};

// Nothing for the ranges whose instructions are not found.
std::vector<SideTables::Handler> SideTables::handlers_of(const Unit& unit) const
{
    const SideTable& table = unit.table;
    std::vector<Handler> result;
    std::map<uint32_t, size_t> numbers; // of the handlers, by their targets
    // Indices in `sites`; the last is still open, by handler.
    std::vector<std::vector<std::pair<uint32_t, uint32_t>>> covered;
    for (const HandlerRow& row : table.handlers) {
        const uint64_t before = uint64_t { table.sites_without_code } + 1;
        if (row.end_site <= before || row.end_site - before > table.sites.size())
            continue;
        const auto first = static_cast<uint32_t>(std::max<uint64_t>(row.first_site, before) - before);
        const auto end = static_cast<uint32_t>(row.end_site - before);
        auto [known, is_new] = numbers.try_emplace(row.target, result.size());
        if (is_new) {
            result.push_back({ row.target, row.type });
            covered.emplace_back();
        }
        std::vector<std::pair<uint32_t, uint32_t>>& ranges = covered[known->second];
        // The read of a callee is not covered, but it has the place of the call behind it, which is.
        constexpr uint32_t longest_gap = 64;
        bool goes_on = !ranges.empty() && ranges.back().second <= first && first - ranges.back().second <= longest_gap;
        for (uint32_t site = goes_on ? ranges.back().second : first; goes_on && site < first; ++site)
            goes_on = table.sites[site].kind == CallSiteKind::FirstRead;
        if (goes_on)
            ranges.back().second = end;
        else
            ranges.emplace_back(first, end);
    }
    for (size_t index = 0; index < result.size(); ++index) {
        for (auto [first, end] : covered[index]) {
            if (first >= end)
                continue;
            auto start_place = m_instructions->find(unit.code_start + table.sites[first].return_offset);
            auto end_place = m_instructions->find(unit.code_start + table.sites[end - 1].return_offset);
            if (start_place && end_place && start_place->start >= unit.code_start && end_place->end <= unit.code_end)
                result[index].ranges.emplace_back(start_place->start - unit.code_start, end_place->end - unit.code_start);
        }
    }
    // What closes an iterator is in a `finally` that the compiler adds.
    std::vector<std::pair<uint32_t, bool>> starts; // of the handlers, and whether each is a `finally`
    for (const Handler& handler : result)
        starts.emplace_back(start_of_body(unit, handler),
            handler.type == HandlerType::Finally || handler.type == HandlerType::SynthesizedFinally);
    std::ranges::sort(starts);
    for (Handler& handler : result) {
        const bool is_in_finally = std::ranges::any_of(handler.ranges, [&](const auto& range) {
            constexpr uint32_t longest_way = 128;
            const auto behind = std::ranges::upper_bound(starts, range.first, {}, &std::pair<uint32_t, bool>::first);
            if (behind != starts.begin() && std::prev(behind)->second)
                return range.first - std::prev(behind)->first <= longest_way;
            // Where a generator stands still in a loop, throw() of it closes the iterator of that as well.
            return suspends(unit.number) && is_throw(shared_code_called_at(unit.code_start + range.first));
        });
        handler.name = name_of(unit, handler, is_in_finally);
    }
    return result;
}

// On ARM64 handlers are a jump to the code that they stand for.
uint32_t SideTables::start_of_body(const Unit& unit, const Handler& handler) const
{
    uint32_t place = unit.code_start + handler.target;
    for (unsigned count = 0; count < 2; ++count) {
        const std::optional<CodeStep> step = code_step_at(m_image, place);
        if (!step || step->flow == CodeStep::Flow::Calls)
            break;
        if (step->flow == CodeStep::Flow::Jumps)
            return step->target >= unit.code_start && step->target < unit.code_end ? step->target - unit.code_start : handler.target;
        place = step->next;
    }
    return handler.target;
}

std::string_view SideTables::name_of(const Unit& unit, const Handler& handler, bool is_in_finally) const
{
    switch (handler.type) {
    case HandlerType::Catch: break;
    case HandlerType::SynthesizedCatch:
        return is_in_finally && throws_at_once(unit.code_start + handler.target) ? "catch while closing an iterator"
                                                                : "catch without a value";
    case HandlerType::Finally: case HandlerType::SynthesizedFinally: return "finally"; // the latter does not return
    }
    using Kind = CaughtExceptions::Kind;
    if (!suspends(unit.number))
        return "catch";
    const auto known = m_caught.find(unit.code_start + handler.target);
    const Kind kind = known != m_caught.end() ? known->second : Kind::Unclear;
    return kind == Kind::Catch ? "catch" : kind == Kind::Finally ? "finally" : "catch or finally";
}

// What closes an iterator because of an error drops those of its own and throws the first one again.
bool SideTables::throws_at_once(uint32_t handler) const
{
    constexpr unsigned longest_way = 16;
    bool has_error = false; // a call at the start takes the one that is caught
    for (unsigned count = 0; count < longest_way; ++count) {
        const std::optional<CodeStep> step = code_step_at(m_image, handler);
        if (!step)
            return false;
        using Flow = CodeStep::Flow;
        if (step->flow == Flow::Calls || step->flow == Flow::Jumps) {
            const SharedEntry* entry = m_shared.entry(step->target);
            if (entry && is_throw(entry->name))
                return has_error;
            if (step->flow == Flow::Calls && std::exchange(has_error, true))
                return false;
        } else if (step->flow != Flow::GoesOn)
            return false;
        handler = step->flow == Flow::Jumps ? step->target : step->next;
    }
    return false;
}

bool SideTables::suspends(uint32_t unit) const
{
    const FunctionKind kind = unit < m_functions.units().size() ? m_functions.units()[unit].kind : FunctionKind {};
    return kind.is_async() || kind.is_generator();
}

void SideTables::find_cleanups()
{
    const CaughtExceptions exceptions(m_image, m_shared);
    const std::span<const uint32_t> starts = m_image.function_starts();
    std::array<std::vector<std::pair<uint32_t, CaughtExceptions::Kind>>, max_workers> found;
    parallel_for(m_tables->count(), [&](size_t first, size_t last, unsigned worker) {
        SideTable table;
        for (auto unit = static_cast<uint32_t>(first); unit < last; ++unit) {
            // Where a plain generator returns, it can go on elsewhere.
            if (!suspends(unit) || !m_functions.units()[unit].kind.is_async())
                continue;
            try {
                m_tables->read(unit, table);
                if (table.frame == none || !std::ranges::contains(table.handlers, HandlerType::Catch, &HandlerRow::type))
                    continue;
                std::vector<uint32_t> places;
                for (const HandlerRow& row : table.handlers)
                    places.push_back(starts[unit] + row.target);
                std::ranges::sort(places);
                places.erase(std::ranges::unique(places).begin(), places.end());
                const std::vector<CaughtExceptions::Kind> kinds
                    = exceptions.classify({ starts[unit], starts[unit + 1] }, frame_of(m_image, table).size * 16u, places);
                for (size_t index = 0; index < places.size(); ++index)
                    found[worker].emplace_back(places[index], kinds[index]);
            } catch (const FormatError&) {
                continue; // the loop over all functions tells about it
            }
        }
    });
    for (const auto& part : found)
        m_caught.insert(part.begin(), part.end());
}

// What went wrong on the threads, for one warning.
struct SideTables::Failures {
    std::mutex mutex {};
    size_t count { 0 };
    uint32_t first { none };
    std::string text {};

    void add(uint32_t unit, const FormatError& error)
    {
        std::lock_guard lock(mutex);
        ++count;
        if (unit < first) {
            first = unit;
            text = error.what();
        }
    }
    void warn(std::string_view what, std::vector<std::string>& warnings) const
    {
        if (count)
            warnings.push_back(
                std::format("cannot read the {} of {} functions; the first is {}: {}", what, count, first, text));
    }
};

SideTables::SideTables(
    const Image& image, const Modules& modules, const Functions& functions, const Builtins& builtins, const SharedCode& shared)
    : m_image(image)
    , m_functions(functions)
    , m_builtins(builtins)
    , m_shared(shared)
{
    try {
        m_tables.emplace(image);
    } catch (const FormatError& error) {
        m_warnings.push_back(std::format("cannot read the side tables: {}", error.what()));
        return;
    }
    try {
        m_faults = read_fault_sites(image);
    } catch (const FormatError&) {
        // RuntimeMaps tells about it.
    }
    try {
        if (!image.header().is_obfuscated() && !image.section(Section::Positions).empty()) {
            m_positions.emplace(image, m_tables->count());
            for (const Module& module : modules.modules())
                m_modules.push_back(name_of_file(module.path));
        }
    } catch (const FormatError& error) {
        m_warnings.push_back(std::format("cannot read the positions in the source: {}", error.what()));
        m_positions.reset();
    }

    try {
        m_quotes.emplace(image);
        m_quotes->check();
    } catch (const FormatError& error) {
        m_warnings.push_back(std::format("cannot read the quoted sources: {}", error.what()));
        m_quotes.reset();
    }
    m_instructions.emplace(image, m_faults);
    find_cleanups();
    describe_functions();
}

// Counts as well how many sites have an instruction that fits, which tells whether the tables are understood.
void SideTables::describe_functions()
{
    const std::span<const uint32_t> starts = m_image.function_starts();
    std::atomic<uint64_t> site_count { 0 };
    std::atomic<uint64_t> unknown_sites { 0 };
    Failures bad_tables;
    Failures bad_positions;
    m_descriptions.resize(m_tables->count());
    parallel_for(m_tables->count(), [&](size_t first, size_t last, unsigned) {
        SideTable table;
        uint64_t unknown = 0;
        uint64_t sites = 0;
        for (auto number = static_cast<uint32_t>(first); number < last; ++number) {
            Unit unit { number, starts[number], starts[number + 1], table };
            try {
                m_tables->read(number, table);
            } catch (const FormatError& error) {
                bad_tables.add(number, error);
                continue;
            }
            try {
                if (m_positions)
                    unit.positions = m_positions->of_sites(number, table);
            } catch (const FormatError& error) {
                bad_positions.add(number, error);
            }
            for (const CallSite& site : table.sites)
                unknown += !m_instructions->find(unit.code_start + site.return_offset);
            sites += table.sites.size();
            try {
                m_descriptions[number] = describe(unit);
            } catch (const FormatError& error) {
                bad_tables.add(number, error);
            }
        }
        site_count += sites;
        unknown_sites += unknown;
    });
    bad_tables.warn("side tables", m_warnings);
    bad_positions.warn("positions in the source", m_warnings);
    m_knows_instructions = unknown_sites * 100 <= site_count;
    if (!m_knows_instructions)
        m_warnings.push_back(
            std::format("{} of {} call sites have no call in front of them", unknown_sites.load(), site_count.load()));
}

std::string SideTables::name_of(uint32_t function) const
{
    if (function >= m_tables->function_count())
        return m_builtins.name(function - m_tables->function_count());
    return m_functions.label(function);
}

uint32_t SideTables::unit_called_at(uint32_t start) const
{
    const std::optional<CodeStep> step = code_step_at(m_image, start);
    if (!step || step->flow != CodeStep::Flow::Calls)
        return none;
    const uint32_t target = step->target;
    const std::span<const uint32_t> starts = m_image.function_starts();
    const auto unit = std::ranges::lower_bound(starts, target);
    return unit != starts.end() && *unit == target && unit - starts.begin() < m_tables->count()
        ? static_cast<uint32_t>(unit - starts.begin()) : none;
}

std::string_view SideTables::shared_code_called_at(uint32_t start) const
{
    const std::optional<CodeStep> step = code_step_at(m_image, start);
    const bool goes_there = step && (step->flow == CodeStep::Flow::Calls || step->flow == CodeStep::Flow::Jumps);
    const SharedEntry* entry = goes_there ? m_shared.entry(step->target) : nullptr;
    return entry ? std::string_view(entry->name) : "";
}

std::string SideTables::text_of_unnamed(const Unit& unit, uint32_t function) const
{
    const std::string text = m_image.record_of(function).kind.describe();
    auto has_line = [&](const SourcePosition& position) {
        return position.module < m_modules.size() && !m_modules[position.module].empty()
            && position.line < first_line_of_text;
    };
    if (const std::span<const uint32_t> units = m_functions.units_of(function); m_positions && !units.empty()) {
        try {
            if (const SourcePosition start = m_positions->of_unit(units.front()); has_line(start))
                return text + std::format(" at {}:{}", m_modules[start.module], start.line);
        } catch (const FormatError&) {
        }
    }
    // One that has no code of its own only has the places of its calls, which are at its start or behind it.
    std::optional<SourcePosition> first;
    for (const CallSite& site : unit.table.sites) {
        if (!site.inline_frame || site.number >= unit.positions.size()
            || unit.table.inline_frames[site.inline_frame - 1].function != function)
            continue;
        const SourcePosition& position = unit.positions[site.number];
        if (has_line(position) && (!first || (position.module == first->module && position.line < first->line)))
            first = position;
    }
    return first ? text + std::format(" around {}:{}", m_modules[first->module], first->line) : std::format("f{}", function);
}

std::string SideTables::text_of(const SourcePosition& position) const
{
    if (position.module >= m_modules.size() || m_modules[position.module].empty())
        return {};
    const std::string& file = m_modules[position.module];
    return position.line < first_line_of_text ? std::format("{}:{}:{}", file, position.line, position.column) : file;
}

std::string SideTables::describe(uint32_t unit) const { return unit < m_descriptions.size() ? m_descriptions[unit] : ""; }

std::string SideTables::describe(const Unit& unit) const
{
    constexpr size_t most_handlers = 8;
    constexpr size_t most_ranges = 4;
    const SideTable& table = unit.table;
    std::string result;
    auto line = [&](std::string_view text) {
        if (!text.empty())
            (result += result.empty() ? "" : "\n") += text;
    };

    // A decompiler does not show the code of handlers, since nothing in the code leads there.
    const std::vector<Handler> handlers = table.handlers.empty() ? std::vector<Handler>() : handlers_of(unit);
    for (size_t index = 0; index < std::min(handlers.size(), most_handlers); ++index) {
        std::vector<std::string> ranges;
        for (auto [start, end] : handlers[index].ranges)
            ranges.push_back(std::format("+0x{:x}..+0x{:x}", start, end));
        line(std::format("{} at +0x{:x}{}{}", handlers[index].name, handlers[index].target,
            ranges.empty() ? "" : " for ", joined(ranges, most_ranges)));
    }
    if (handlers.size() > most_handlers)
        line(std::format("and {} more handlers", handlers.size() - most_handlers));

    line(describe_inlined(unit));
    line(describe_frame(table));
    return result;
}

// Functions of the program and of the engine, in the order in which the code has them.
std::string SideTables::describe_inlined(const Unit& unit) const
{
    constexpr size_t most_inlined = 12;
    const SideTable& table = unit.table;
    std::vector<std::pair<uint32_t, uint32_t>> inlined; // and how often
    std::map<uint32_t, size_t> places;
    auto count = [&](uint32_t function) {
        auto [known, is_new] = places.try_emplace(function, inlined.size());
        if (is_new)
            inlined.emplace_back(function, 0);
        ++inlined[known->second].second;
    };
    for (const InlineFrame& frame : table.inline_frames)
        count(frame.function);
    const CallSite* last = nullptr;
    for (const CallSite& site : table.sites) {
        if (site.builtin != no_builtin && !(last && last->builtin == site.builtin && last->inline_frame == site.inline_frame))
            count(m_tables->function_count() + site.builtin);
        last = &site;
    }
    // The ones with a name come first.
    const size_t count_of_inlined = inlined.size();
    std::vector<std::string> names;
    for (bool wants_name : { true, false }) {
        for (auto [function, times] : inlined) {
            if (names.size() == most_inlined)
                break;
            std::string name = name_of(function);
            if (name.empty() == wants_name)
                continue;
            if (!wants_name)
                name = text_of_unnamed(unit, function);
            names.push_back(times > 1 ? std::format("{} (x{})", name, times) : std::move(name));
        }
    }
    if (names.empty())
        return {};
    const std::string more
        = count_of_inlined > names.size() ? std::format(" and {} more", count_of_inlined - names.size()) : "";
    return "inlined: " + joined(names, most_inlined) + more;
}

std::string SideTables::describe_frame(const SideTable& table) const
{
    static constexpr std::array<std::string_view, 16> names_on_x86 {
        "rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi", "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15",
    };
    if (table.frame == none)
        return {};
    const FrameRow frame = frame_of(m_image, table);
    std::vector<std::string> parts;
    if (frame.size)
        parts.push_back(std::format("frame of 0x{:x} bytes", frame.size * 16));
    std::string registers;
    for (unsigned number = 0; number < 32; ++number) {
        if (!(frame.saved_registers >> number & 1))
            continue;
        registers += ' ';
        if (number < 16)
            registers += m_image.is_x86() ? std::string(names_on_x86[number]) : std::format("x{}", number + 16);
        else
            registers += std::format("{}{}", m_image.is_x86() ? "xmm" : "d", number - 16);
    }
    if (!registers.empty())
        parts.push_back("saves" + registers);
    if (!table.prologue_checks.empty())
        parts.push_back("checks for a stack overflow");
    return joined(parts, parts.size());
}

void SideTables::annotate(Annotations& notes) const
{
    if (!m_instructions || !m_knows_instructions)
        return;
    const std::span<const uint32_t> starts = m_image.function_starts();
    std::array<Annotations, max_workers> results;
    parallel_for(m_tables->count(), [&](size_t first, size_t last, unsigned worker) {
        SideTable table;
        for (auto number = static_cast<uint32_t>(first); number < last; ++number) {
            Unit unit { number, starts[number], starts[number + 1], table };
            try {
                m_tables->read(number, table);
            } catch (const FormatError&) {
                continue; // describe_functions() told about it, as about the next one
            }
            try {
                if (m_positions)
                    unit.positions = m_positions->of_sites(number, table);
            } catch (const FormatError&) {
                unit.positions.clear();
            }
            if (!table.handlers.empty())
                annotate_handlers(unit, results[worker]);
            annotate_sites(unit, annotate_polls(unit, results[worker]), results[worker]);
        }
    });
    for (Annotations& result : results)
        notes.append(std::move(result));
}

void SideTables::annotate_handlers(const Unit& unit, Annotations& notes) const
{
    constexpr size_t most_ranges = 4;
    struct Edge {
        uint32_t at;
        bool is_start;
        uint32_t other; // the end of the range or its start
        uint32_t handler;
        std::string_view name;
    };
    auto place = [&](uint32_t offset) { return m_image.place_of_code(uint64_t { unit.code_start } + offset); };
    std::vector<Edge> edges;
    for (const Handler& handler : handlers_of(unit)) {
        const std::string_view name = handler.name;
        std::vector<std::string> ranges;
        for (auto [start, end] : handler.ranges) {
            ranges.push_back(std::format("+0x{:x}..+0x{:x}", start, end));
            edges.push_back({ start, true, end, handler.target, name });
            edges.push_back({ end, false, start, handler.target, name });
            notes.references.push_back({ place(start), place(handler.target), ReferenceKind::Jump });
        }
        notes.comment(place(handler.target), Topic::Control,
            ranges.empty() ? std::string(name) : std::format("{} for {}", name, joined(ranges, most_ranges)));
    }
    // At one address, blocks end before others start; the inner one ends first and starts last.
    std::ranges::stable_sort(edges, {}, [](const Edge& edge) { return std::tuple(edge.at, edge.is_start, ~edge.other); });
    for (const Edge& edge : edges) {
        if (edge.is_start)
            notes.lines.push_back({ place(edge.at), std::format("try {{ // {} at +0x{:x}", edge.name, edge.handler) });
        else if (unit.code_start + edge.at < unit.code_end)
            notes.lines.push_back({ place(edge.at), "} // try" });
    }
}

// Loops ask whether they must stop, and so does code in front of a tail call and in a `try` block behind what can have
// used up the memory (codegen/AOTHintEmitter.cpp). Returns the tail calls by the places of their polls.
std::map<uint32_t, uint32_t> SideTables::annotate_polls(const Unit& unit, Annotations& notes) const
{
    std::vector<uint32_t> polls;
    for (auto fault = std::ranges::lower_bound(m_faults, unit.code_start, {}, &FaultSite::offset);
         fault != m_faults.end() && fault->offset < unit.code_end; ++fault) {
        if (fault->is_loop_poll)
            polls.push_back(fault->offset);
    }
    if (polls.empty())
        return {};
    std::vector<FlowEdge> edges;
    const uint64_t first_site = uint64_t { unit.table.sites_without_code } + 1;
    for (const HandlerRow& row : unit.table.handlers) {
        for (uint64_t number = std::max<uint64_t>(row.first_site, first_site);
            number < std::min<uint64_t>(row.end_site, first_site + unit.table.sites.size()); ++number) {
            const auto place = m_instructions->find(unit.code_start + unit.table.sites[number - first_site].return_offset);
            if (place && place->start >= unit.code_start)
                edges.push_back({ place->start, unit.code_start + row.target });
        }
    }
    const CodeRange range { unit.code_start, unit.code_end };
    const std::vector<bool> loops = find_loops(m_image, range, edges, polls);
    std::map<uint32_t, uint32_t> tail_calls;
    for (size_t index = 0; index < polls.size(); ++index) {
        std::string_view text = "loop";
        if (!loops[index]) {
            const uint32_t jump = find_tail_call(m_image, range, polls[index]);
            text = jump == none ? "poll" : "poll in front of the tail call";
            if (jump != none)
                tail_calls.emplace(polls[index], jump);
        }
        notes.comment(m_image.place_of_code(polls[index]), Topic::Control, std::string(text));
    }
    return tail_calls;
}

// `tail_calls`: the jumps of those whose site is their poll.
void SideTables::annotate_sites(const Unit& unit, const std::map<uint32_t, uint32_t>& tail_calls, Annotations& notes) const
{
    const SideTable& table = unit.table;
    auto constructed = table.constructed_callees.begin();
    size_t end_of_frame = 0; // the sites up to here are of the same inline frame as the last one
    size_t end_of_builtin = 0;
    SourcePosition last_position { 0, 0, none };
    std::string_view last_quote;
    std::vector<std::string_view> chain; // calls that continue each other: a.b(), a.b().c()
    // Says how far it goes if that is more than one site.
    auto comment_on_range = [&](uint64_t at, std::string text, size_t first, size_t end) {
        while (end > first + 1 && table.sites[end - 1].kind == CallSiteKind::FirstRead)
            --end;
        auto last = m_instructions->find(unit.code_start + table.sites[end - 1].return_offset);
        if (end > first + 1 && last)
            text += std::format(", up to +0x{:x}", last->end - unit.code_start);
        notes.comment(at, Topic::Call, std::move(text));
    };
    for (size_t index = 0; index < table.sites.size(); ++index) {
        const CallSite& site = table.sites[index];
        while (constructed != table.constructed_callees.end() && constructed->first < site.number)
            ++constructed;
        if (site.kind == CallSiteKind::FirstRead)
            continue; // it has the place of the next site
        auto found = m_instructions->find(unit.code_start + site.return_offset);
        if (!found)
            continue;
        const auto tail_call = tail_calls.find(found->start);
        const uint64_t at = m_image.place_of_code(tail_call != tail_calls.end() ? tail_call->second : found->start);

        if (site.number < unit.positions.size()) {
            const SourcePosition& position = unit.positions[site.number];
            if (position != last_position) {
                std::string text = text_of(position);
                last_quote = m_quotes ? m_quotes->find(position) : "";
                while (!chain.empty() && !last_quote.starts_with(chain.back()))
                    chain.pop_back();
                // The start of a chain of calls is there already, at the call that made it.
                const size_t known = chain.empty() ? 0 : chain.back().size();
                const bool continues = known && last_quote.substr(known).starts_with('.');
                if (!last_quote.empty() && !text.empty())
                    (text += continues ? " ..." : " ") += shortened(last_quote.substr(continues ? known + 1 : 0));
                // An operator has the place of its left operand, which is all that the image quotes there.
                if (!last_quote.empty() && !last_quote.ends_with(')')
                    && takes_two_operands(shared_code_called_at(found->start)))
                    text += " ...";
                if (last_quote.ends_with(')'))
                    chain.push_back(last_quote);
                notes.comment(at, Topic::Source, std::move(text));
            }
            last_position = position;
        }

        if (index >= end_of_frame) {
            end_of_frame = index + 1;
            while (end_of_frame < table.sites.size() && table.sites[end_of_frame].inline_frame == site.inline_frame)
                ++end_of_frame;
            std::string name = site.inline_frame ? name_of(table.inline_frames[site.inline_frame - 1].function) : "";
            if (!name.empty())
                comment_on_range(at, "inlined: " + name, index, end_of_frame);
        }
        if (index >= end_of_builtin) {
            end_of_builtin = index + 1;
            while (end_of_builtin < end_of_frame && table.sites[end_of_builtin].builtin == site.builtin)
                ++end_of_builtin;
            if (site.builtin != no_builtin)
                comment_on_range(at, "inside " + m_builtins.name(site.builtin), index, end_of_builtin);
        }

        const bool is_constructed = constructed != table.constructed_callees.end() && constructed->first == site.number;
        if (std::string text = text_of_call(site.kind, found->start, is_constructed ? constructed->second : none);
            !text.empty()) {
            // `super()` makes an object of the class that `new` was used for, not of the one that is called.
            if (last_quote.starts_with("super(") && text.starts_with("new"))
                text = text.size() > 4 ? "super: " + text.substr(4) : "";
            notes.comment(at, Topic::Call, std::move(text));
        }
    }
}

// What is special about a call at a code offset, "" if nothing is. `constructed`: FunctionID that the table names.
std::string SideTables::text_of_call(CallSiteKind kind, uint32_t start, uint32_t constructed) const
{
    switch (kind) {
    case CallSiteKind::TailCall: return "tail call";
    case CallSiteKind::AwaitedCall: return "awaited call";
    case CallSiteKind::Construct:
    case CallSiteKind::TailConstruct:
    case CallSiteKind::ConstructInsideBuiltin:
    case CallSiteKind::ConstructInsideBuiltinCallee: break;
    default: return {};
    }
    const uint32_t called = unit_called_at(start);
    if (constructed == none && called < m_image.function_ids().size())
        constructed = m_image.function_ids()[called];
    const std::string name = constructed == none ? "" : name_of(constructed);
    // Stubs that construct say so in their names.
    return !name.empty() ? "new " + name : called != none ? "new" : "";
}

} // namespace bunaot

#include "functions.hpp"

#include "packed_numbers.hpp"
#include "side_tables.hpp"

#include <algorithm>
#include <array>
#include <numeric>

namespace bunaot {

template<typename Step>
void Functions::attempt(std::string_view what, Step&& step)
{
    try {
        step();
    } catch (const FormatError& error) {
        m_warnings.push_back(std::format("cannot read the {}: {}", what, error.what()));
    }
}

Functions::Functions(const Image& image, const Builtins& builtins, const Modules& modules, const Objects& objects)
    : m_image(image)
    , m_builtins(builtins)
    , m_modules(modules)
    , m_objects(objects)
    , m_fact_numbers(image.table("closureFactNumbers"))
    , m_facts(image.table("closureFacts"))
    , m_large_counts(image.table("functionsWithLargeCounts"))
{
    attempt("functions", [&] { read_records(); });
    attempt("roles of the functions", [&] { read_roles(); });
    attempt("closures", [&] { read_closures(); });
    attempt("modules of the functions", [&] { read_owners(); });
    attempt("names of captured variables", [&] { read_captures(); });
    attempt("source of the functions", [&] { read_source_texts(); });
    attempt("facts about functions", [&] { read_facts(); });
    attempt("names of the functions", [&] { read_names(); });
}

namespace {

bool is_member(FunctionKind kind) { return kind.is_method() || kind.is_getter() || kind.is_setter(); }

} // namespace

// ---- What the tables say ------------------------------------------------------

void Functions::read_records()
{
    std::span<const uint32_t> starts = m_image.function_starts();
    std::span<const uint32_t> ids = m_image.function_ids();
    if (starts.empty())
        return;
    m_units.reserve(starts.size() - 1);
    for (size_t index = 0; index + 1 < starts.size(); ++index)
        m_units.push_back({ starts[index], starts[index + 1] });
    if (ids.size() < m_units.size())
        return; // the image has warned about that

    // From here on every number below the count has a source function.
    const Table records = m_image.table("functionRecordNumbers");
    const uint32_t first = m_image.first_closure();
    if (records.count)
        m_image.element(records, records.count - 1, 1);
    std::vector<uint32_t> sources(records.count - first);
    parallel_for(sources.size(), [&](size_t begin, size_t end, unsigned) {
        for (size_t index = begin; index < end; ++index) {
            sources[index] = m_image.source_of(first + static_cast<uint32_t>(index));
            if (sources[index] >= first)
                fail("function {} is from {}", first + index, sources[index]);
        }
    });
    m_sources = std::move(sources);
    m_known.resize(first);

    std::array<uint32_t, max_workers> unreadable {};
    parallel_for(m_units.size(), [&](size_t begin, size_t end, unsigned worker) {
        for (size_t index = begin; index < end; ++index) {
            Unit& unit = m_units[index];
            try {
                FunctionRecord record = m_image.record_of(ids[index]);
                unit.source = source_of(ids[index]);
                unit.function = unit.source != none ? ids[index] : none;
                unit.kind = record.kind;
                unit.trace = record.trace;
            } catch (const FormatError&) {
                ++unreadable[worker];
            }
        }
    });
    if (uint32_t count = std::accumulate(unreadable.begin(), unreadable.end(), uint32_t { 0 }))
        m_warnings.push_back(std::format("{} functions have no record", count));
    m_units_by_source.resize(m_units.size());
    std::iota(m_units_by_source.begin(), m_units_by_source.end(), 0);
    std::ranges::sort(
        m_units_by_source, {}, [&](uint32_t unit) { return std::pair(m_units[unit].source, m_units[unit].function); });
    uint32_t repeated = 0;
    for (size_t index = 1; index < m_units_by_source.size(); ++index) {
        const uint32_t function = m_units[m_units_by_source[index]].function;
        repeated += function != none && function == m_units[m_units_by_source[index - 1]].function;
    }
    if (repeated)
        m_warnings.push_back(std::format("{} functions have the FunctionID of another one", repeated));
}

// No table states the roles; they follow from the order that image/AOTNumberFunctions.cpp numbers the functions in.
void Functions::read_roles()
{
    const uint32_t first = m_image.first_closure();
    const uint32_t closures = m_image.end_of_closures() - first;
    m_roles.assign(m_sources.size(), Role::Other);
    if (m_sources.empty())
        return;
    std::fill_n(m_roles.begin(), closures, Role::CallEntry);

    const Table constructors = m_image.table("constructEntrypoints");
    for (uint32_t row = 0; row < constructors.count; ++row) {
        constexpr uint32_t allocates = 1u << 31;
        uint64_t place = m_image.element(constructors, row, 8);
        uint32_t closure = m_image.load<uint32_t>(place);
        uint32_t entry = m_image.load<uint32_t>(place + 4);
        if (entry == none)
            continue; // `new` has nothing to run
        uint32_t target = entry & ~allocates;
        if (closure >= closures || target >= closures || m_sources[closure] != m_sources[target])
            fail("closure {} is constructed by {}", closure, target);
        m_roles[target] = entry & allocates ? Role::AllocatingConstructEntry : Role::ConstructEntry;
    }

    // Behind the closure entries: the other units of each function, then those that virtual calls go to. The latter
    // begin where the source functions start from the front again.
    enum Visibility : unsigned { Visible, OnlyOnTop, Hidden };
    auto visibility
        = [&](size_t index) { return m_image.record_of(first + static_cast<uint32_t>(index)).trace.visibility(); };
    auto is_hidden_in_program
        = [&](size_t index) { return m_image.record_of(m_sources[index]).trace.visibility() == Hidden; };
    size_t end = closures;
    while (end < m_sources.size() && (end == closures || m_sources[end - 1] <= m_sources[end])
        && (visibility(end) != Hidden || is_hidden_in_program(end)))
        ++end;
    std::vector<Role> roles(m_sources.size() - closures, Role::Other);
    for (size_t index = closures; index < end;) {
        FunctionRecord record = m_image.record_of(m_sources[index]);
        std::array<Role, 4> order;
        size_t count = 0;
        if (record.kind.is_async() || record.kind.is_generator())
            order[count++] = Role::CoroutineBody;
        if (record.trace.is_module_code())
            order[count++] = Role::ModuleStart;
        order[count++] = Role::SlowBody;
        order[count++] = Role::ParameterGuard;
        for (size_t first_of_function = index; index < end && m_sources[index] == m_sources[first_of_function]; ++index) {
            if (index - first_of_function == count)
                fail("function {} has more than {} further units", m_sources[index], count);
            roles[index - closures] = order[index - first_of_function];
        }
    }
    for (size_t index = end; index < m_sources.size(); ++index)
        roles[index - closures] = visibility(index) == Hidden ? Role::TableLookup : Role::TableEntry;

    // What stack traces show of a unit depends on its role, which proves the order.
    for (size_t index = closures; index < m_sources.size(); ++index) {
        Role role = roles[index - closures];
        unsigned seen = visibility(index);
        bool may_be_seen = role == Role::CoroutineBody || role == Role::SlowBody;
        if (role != Role::TableLookup && !is_hidden_in_program(index) && seen != OnlyOnTop
            && !(may_be_seen && seen == Visible))
            fail("function {} does not look like what its number says", first + index);
    }
    std::ranges::copy(roles, m_roles.begin() + closures);
    for (Unit& unit : m_units) {
        if (unit.function != none && unit.function >= first)
            unit.role = m_roles[unit.function - first];
    }
}

void Functions::read_closures()
{
    // The section leaves out what nothing can ask for: functions in front of the first closure.
    const uint32_t first = m_image.first_closure();
    const uint32_t omitted = m_image.program_word(64);
    const uint32_t count = m_image.end_of_closures() - first;
    if (omitted > first)
        fail("{} words of {} are left out", omitted, first);
    if (!count || m_sources.size() < count)
        return;
    m_closure_words
        = m_image.section_offset(Section::ClosureWords, uint64_t { first - omitted } * 8, uint64_t { count } * 8);
    m_image.element(m_fact_numbers, count - 1, 2);
    m_closure_count = count;
    m_closures_by_source.resize(count);
    std::iota(m_closures_by_source.begin(), m_closures_by_source.end(), 0);
    std::ranges::stable_sort(m_closures_by_source, {}, [&](uint32_t closure) { return m_sources[closure]; });
}

// object/AOTClosureWord.h, object/AOTFunctionData.h: ClosureFacts
std::optional<Closure> Functions::closure(uint32_t number) const
{
    if (number >= m_closure_count)
        return std::nullopt;
    try {
        uint64_t word = m_image.load<uint64_t>(m_closure_words + uint64_t { number } * 8);
        uint32_t upper = static_cast<uint32_t>(word >> 32);
        constexpr uint32_t numbers = 0x3fffff;
        constexpr uint32_t always_set = 1u << 30;
        uint64_t start = (word & 0xffffffff) * (m_image.is_x86() ? 1 : 4);
        if ((upper & numbers) != (number & numbers) || !(upper & always_set) || start >= m_image.header().executable_size)
            return std::nullopt;

        constexpr uint8_t is_large = 0xff;
        uint64_t facts = m_image.element(m_facts, m_image.load<uint16_t>(m_image.element(m_fact_numbers, number, 2)), 4);
        const uint32_t function = m_image.first_closure() + number;
        Closure result { .number = number,
            .function = function,
            .code_start = static_cast<uint32_t>(start),
            .parameters = static_cast<uint8_t>(15 - (upper >> 26 & 15)),
            .takes_new_target = (upper >> 25 & 1) != 0,
            .needs_new = upper >> 31 != 0,
            .is_slim = false,
            .kind = { m_image.load<uint16_t>(facts) },
            .length = m_image.load<uint8_t>(facts + 2),
            .captures = 0 };
        result.is_slim = result.kind.is_slim();
        uint8_t counts = m_image.load<uint8_t>(facts + 3);
        result.captures = counts >> 4;
        if (result.length == is_large || counts == is_large) {
            // {FunctionID:24, references:8, captures:8, length:16}, ascending
            uint32_t low = 0;
            uint32_t high = m_large_counts.count;
            while (low < high) {
                uint32_t middle = low + (high - low) / 2;
                (m_image.number24(m_image.element(m_large_counts, middle, 7)) < function ? low = middle + 1 : high = middle);
            }
            uint64_t row = m_image.element(m_large_counts, low, 7);
            if (m_image.number24(row) != function)
                return std::nullopt;
            result.captures = m_image.load<uint8_t>(row + 4);
            result.length = m_image.load<uint16_t>(row + 5);
        }
        return result;
    } catch (const FormatError&) {
        return std::nullopt;
    }
}

uint32_t Functions::closure_count() const { return m_closure_count; }

std::span<const uint32_t> Functions::closures_of(uint32_t source) const
{
    auto range
        = std::ranges::equal_range(m_closures_by_source, source, {}, [&](uint32_t closure) { return m_sources[closure]; });
    return { range.begin(), range.end() };
}

// Those that Modules leaves open: section Positions tells them for functions that have code.
void Functions::read_owners()
{
    if (m_image.header().is_obfuscated())
        read_owners_in_runtime();
    else
        read_owners_from_positions();
    for (Unit& unit : m_units)
        unit.module = unit.source != none ? module_of(unit.source) : none;
}

void Functions::read_owners_from_positions()
{
    if (m_image.section(Section::Positions).empty())
        return;
    const PositionReader positions(m_image, static_cast<uint32_t>(m_units.size()));
    std::unordered_map<uint32_t, uint32_t> stated;
    size_t equal = 0;
    size_t different = 0;
    for (uint32_t index = 0; index < m_units.size(); ++index) {
        const uint32_t source = m_units[index].source;
        if (source == none)
            continue;
        const SourcePosition position = positions.of_unit(index);
        if (position.module >= m_modules.modules().size())
            continue;
        const uint32_t module = m_modules.module_of(source);
        if (module == none)
            stated.emplace(source, position.module);
        else
            ++(module == position.module ? equal : different);
    }
    if (different > equal / 100)
        fail("the positions of {} functions of {} are in other modules", different, equal + different);
    m_stated_modules = std::move(stated);
}

// An obfuscated image has only the modules of functions of the runtime; image/AOTObfuscatedSites.cpp leaves out those
// without code, so the rows are not right for them.
void Functions::read_owners_in_runtime()
{
    struct Row {
        uint32_t first;
        uint32_t module;
    };
    std::vector<Row> rows;
    const uint32_t count = m_image.header().section(Section::Positions).size / 8;
    for (uint32_t index = 0; index < count; ++index) {
        rows.push_back({ m_image.section_word(Section::Positions, uint64_t { index } * 2),
            m_image.section_word(Section::Positions, uint64_t { index } * 2 + 1) });
        if (index && rows[index - 1].first >= rows[index].first)
            fail("module rows {} and {} do not ascend", index - 1, index);
    }
    std::unordered_map<uint32_t, uint32_t> stated;
    for (const Unit& unit : m_units) {
        if (unit.source == none)
            continue;
        const uint32_t known = m_modules.module_of(unit.source);
        auto next = std::ranges::upper_bound(rows, unit.source, {}, &Row::first);
        if (next == rows.begin() || std::prev(next)->module >= m_modules.modules().size())
            continue;
        const uint32_t module = std::prev(next)->module;
        if (known != none && known != module)
            fail("function {} is of module {} and of module {}", unit.source, known, module);
        if (known == none)
            stated.emplace(unit.source, module);
    }
    m_stated_modules = std::move(stated);
}

// object/AOTFunctionData.h: forEachNamedCapture
void Functions::read_captures()
{
    const Table table = m_image.table("namedCaptures");
    if (!table.count || !m_closure_count)
        return;
    m_image.element(table, table.count - 1, 1);
    std::vector<uint8_t> bytes = unpack_varints(m_image.bytes().subspan(table.offset, table.count));
    VarintReader reader(bytes);
    constexpr size_t most_recent = 64;
    std::vector<uint32_t> recent; // lists, the last one first
    uint64_t closure = 0;
    while (!reader.at_end()) {
        closure += reader.read();
        if (closure >= m_closure_count)
            fail("captures of closure {} of {}", closure, m_closure_count);
        uint64_t word = reader.read64();
        uint32_t list;
        if (word & 1) {
            const uint64_t earlier = word >> 1;
            if (earlier >= recent.size())
                fail("closure {} has the captures of the one {} in front", closure, earlier);
            list = recent[earlier];
            recent.erase(recent.begin() + static_cast<ptrdiff_t>(earlier));
        } else {
            std::vector<Capture> captures;
            if (uint64_t slots = word >> 1) {
                for (uint32_t slot = 0; slots; ++slot, slots >>= 1) {
                    if (slots & 1)
                        captures.push_back({ slot, reader.read() });
                }
            } else {
                for (uint32_t left = reader.read(); left; --left) {
                    constexpr uint32_t is_variable_of_module = 256; // which is no capture
                    uint32_t slot = reader.read();
                    uint32_t name = reader.read();
                    if (!(slot & is_variable_of_module))
                        captures.push_back({ slot, name });
                }
            }
            list = static_cast<uint32_t>(m_capture_lists.size());
            m_capture_lists.push_back(std::move(captures));
        }
        recent.insert(recent.begin(), list);
        if (recent.size() > most_recent)
            recent.pop_back();
        m_captures.emplace(static_cast<uint32_t>(closure), list);
    }
}

// The texts for Function.prototype.toString().
void Functions::read_source_texts()
{
    const Table table = m_image.table("functionSources");
    if (!table.count || !m_closure_count)
        return;
    uint64_t record = m_image.element(table, 0, 16);
    const uint32_t count = m_image.load<uint32_t>(record);
    const uint32_t size = m_image.load<uint32_t>(record + 12);
    constexpr uint64_t size_of_entry = 11;
    const uint64_t entries
        = m_image.section_offset(Section::ProgramTables, m_image.load<uint32_t>(record + 4), count * size_of_entry);
    const uint64_t text = m_image.section_offset(Section::ProgramTables, m_image.load<uint32_t>(record + 8), size);
    std::vector<SourceText> texts;
    for (uint32_t index = 0; index < count; ++index) {
        uint64_t entry = entries + index * size_of_entry;
        uint32_t function = m_image.number24(entry);
        uint32_t start = m_image.load<uint32_t>(entry + 3);
        uint32_t end = m_image.load<uint32_t>(entry + 7);
        if (start >= end || end > size || function < m_image.first_closure()
            || function - m_image.first_closure() >= m_closure_count)
            fail("the source of function {} is from {} to {}", function, start, end);
        texts.push_back({ function - m_image.first_closure(), text + start, text + end });
        if (index && texts[index - 1].closure >= texts[index].closure)
            fail("rows {} and {} do not ascend", index - 1, index);
    }
    m_source_texts = std::move(texts);

    // The text around that of a function is of the function around it. Texts are only in there once, so if one belongs
    // to several functions it is open which of them that is.
    struct Around {
        SourceText text;
        bool has_one_owner;
    };
    std::vector<Around> around;
    for (const SourceText& next : texts_by_place()) {
        while (!around.empty() && around.back().text.end < next.end)
            around.pop_back();
        const uint32_t source = m_sources[next.closure];
        if (!around.empty() && around.back().text.start == next.start && around.back().text.end == next.end) {
            around.back().has_one_owner &= m_sources[around.back().text.closure] == source;
            continue;
        }
        if (!around.empty() && around.back().has_one_owner) {
            const uint32_t parent = m_sources[around.back().text.closure];
            if (kind_of(parent).is_constructor() && is_member(kind_of(source)))
                m_class_around.emplace(source, parent);
            else
                suggest_parent(source, parent);
        }
        around.push_back({ next, true });
    }
}

// What contains others comes in front of them.
std::vector<Functions::SourceText> Functions::texts_by_place() const
{
    std::vector<SourceText> texts = m_source_texts;
    std::ranges::sort(texts, {}, [](const SourceText& text) { return std::tuple(text.start, ~text.end, text.closure); });
    return texts;
}

// ---- Lookups -----------------------------------------------------------------

uint32_t Functions::unit_at(uint32_t code_offset) const
{
    auto next = std::ranges::upper_bound(m_units, code_offset, {}, &Unit::code_start);
    if (next == m_units.begin() || code_offset >= std::prev(next)->code_end)
        return none;
    return static_cast<uint32_t>(std::prev(next) - m_units.begin());
}

std::span<const uint32_t> Functions::units_of(uint32_t source) const
{
    return
        std::ranges::equal_range(m_units_by_source, source, {}, [&](uint32_t unit) { return m_units[unit].source; });
}

uint32_t Functions::source_of(uint32_t function) const
{
    if (function < m_known.size())
        return function;
    size_t index = function - m_known.size();
    return index < m_sources.size() ? m_sources[index] : none;
}

FunctionKind Functions::kind_of(uint32_t source) const
{
    try {
        return m_image.record_of(source).kind;
    } catch (const FormatError&) {
        return {};
    }
}

uint32_t Functions::module_of(uint32_t function) const
{
    uint32_t source = source_of(function);
    if (source == none)
        return none;
    if (uint32_t module = m_modules.module_of(source); module != none)
        return module;
    auto stated = m_stated_modules.find(source);
    return stated != m_stated_modules.end() ? stated->second : none;
}

std::string Functions::capture_name(uint32_t closure, uint32_t slot) const
{
    const auto list = m_captures.find(closure);
    if (list == m_captures.end())
        return {};
    const std::vector<Capture>& captures = m_capture_lists[list->second];
    const auto found = std::ranges::find(captures, slot, &Capture::slot);
    return found != captures.end() ? printable(m_image.string(found->name).value_or(""), 100) : "";
}

uint32_t Functions::parent_of(uint32_t source) const
{
    auto found = m_parents.find(source);
    return found != m_parents.end() ? found->second : none;
}

} // namespace bunaot

// What the database shows of the functions: their comments and folders, and what the tables with their numbers mean.
#include "functions.hpp"

#include "register_use.hpp"
#include "shared_code.hpp"
#include "side_tables.hpp"
#include "x86.hpp"

#include <algorithm>
#include <array>
#include <unordered_set>

namespace bunaot {

namespace {

std::string plural(uint32_t count, std::string_view what)
{
    return std::format("{} {}{}", count, what, count == 1 ? "" : "s");
}

std::string_view describe_role(const Unit& unit)
{
    switch (unit.role) {
    case Role::Body:
        return "body";
    case Role::CallEntry:
        return "entry for calls";
    case Role::ConstructEntry:
        return "entry for new";
    case Role::AllocatingConstructEntry:
        return "entry for new that makes this";
    case Role::CoroutineBody:
        return unit.kind.is_generator() ? "generator body" : "async body";
    case Role::ModuleStart:
        return "start of the module";
    case Role::SlowBody:
        return "body for arguments of unexpected types";
    case Role::ParameterGuard:
        return "check of the argument types";
    case Role::TableEntry:
        return "entry for virtual calls";
    case Role::TableLookup:
        return "virtual call";
    case Role::Other:
        break;
    }
    return "derived unit";
}

std::string_view explain(NameSource source)
{
    switch (source) {
    case NameSource::Field:
    case NameSource::Stored:
        return " (the property that holds it)";
    case NameSource::Put:
        return " (the property that it is defined as)";
    case NameSource::Export:
        return " (its export)";
    default:
        return "";
    }
}

// Where the first call in a function goes, if there is no jump in front of it; `none` otherwise.
uint32_t target_of_first_call(const Image& image, const Unit& unit)
{
    constexpr unsigned most_in_front = 12;
    uint32_t at = unit.code_start;
    for (unsigned count = 0; count < most_in_front && at < unit.code_end; ++count) {
        const std::optional<CodeStep> step = code_step_at(image, at);
        if (!step || (step->flow != CodeStep::Flow::GoesOn && step->flow != CodeStep::Flow::Calls))
            return none;
        if (step->flow == CodeStep::Flow::Calls)
            return step->target;
        at = step->next;
    }
    return none;
}

std::string describe_record(const FunctionRecord& record)
{
    static constexpr std::array<std::string_view, 3> visibilities { "visible", "only on top", "hidden" };
    const std::string kind = record.kind.describe();
    const std::string_view visibility = record.trace.visibility() < visibilities.size()
        ? visibilities[record.trace.visibility()] : "unknown";
    return std::format("{}{}, trace {}", kind.empty() ? "function" : kind, record.trace.is_module_code() ? " (module code)" : "", visibility);
}

} // namespace

// What only its unit tells about a function, for the comments.
struct Functions::Details {
    Details(const Image& image, uint32_t unit_count, const SharedCode& shared_code)
        : shared(shared_code)
    {
        // Others warn about sections that cannot be read.
        try {
            if (!image.header().is_obfuscated() && !image.section(Section::Positions).empty())
                positions.emplace(image, unit_count);
        } catch (const FormatError&) {
        }
        try {
            tables.emplace(image);
        } catch (const FormatError&) {
        }
    }

    const SharedCode& shared;
    std::optional<PositionReader> positions;
    std::optional<SideTableReader> tables;
};

// main.ts:12:5, or only the module if the image does not say more.
std::string Functions::describe_place(uint32_t index, const Details& details) const
{
    // What the program compiles from text while it runs has lines of its own, from here on.
    constexpr uint32_t first_line_of_text = 1u << 30;
    const Unit& unit = m_units[index];
    uint32_t module = unit.module;
    if (details.positions) {
        try {
            const SourcePosition position = details.positions->of_unit(index);
            if (position.module < m_modules.modules().size() && position.line < first_line_of_text)
                return std::format("{}:{}:{}", m_modules.label(position.module), position.line, position.column);
            if (module == none)
                module = position.module;
        } catch (const FormatError&) {
        }
    }
    const std::string label = m_modules.label(module);
    return label.empty() ? "" : "module " + label;
}

// async function main, main.ts:8:1
std::string Functions::describe_heading(uint32_t index, const Details& details) const
{
    const Unit& unit = m_units[index];
    const Name& known = m_known[unit.source];
    if (known.source == NameSource::Module)
        return known.label;
    std::string result = unit.kind.describe();
    std::string_view label = known.label;
    const std::string_view key = label.starts_with("static ") ? label.substr(7) : label;
    if (!unit.kind.is_arrow() && (key.starts_with("get ") || key.starts_with("set ")))
        result.clear();
    else if (label.starts_with("static ")) {
        result = "static " + result;
        label.remove_prefix(7);
    }
    if (known.source == NameSource::Callback)
        result += std::format(" ({})", label);
    else if (!label.empty())
        result += std::format("{}{}{}", result.empty() ? "" : " ", label, explain(known.source));
    if (const std::string place = describe_place(index, details); !place.empty())
        result += ", " + place;
    return result;
}

std::string Functions::describe_captures(const Closure& closure) const
{
    if (!closure.captures)
        return {};
    const auto named = m_captures.find(closure.number);
    if (named == m_captures.end() || m_capture_lists[named->second].empty())
        return "captures " + plural(closure.captures, "value");
    constexpr size_t most = 12;
    std::string result = "captures ";
    const std::vector<Capture>& captures = m_capture_lists[named->second];
    for (size_t index = 0; index < captures.size() && index < most; ++index)
        (result += index ? ", " : "") += printable(m_image.string(captures[index].name).value_or("?"), 60);
    if (captures.size() > most)
        result += std::format(" and {} more", captures.size() - most);
    return result;
}

const Functions::SourceText* Functions::text_of(uint32_t closure) const
{
    const auto text = std::ranges::lower_bound(m_source_texts, closure, {}, &SourceText::closure);
    return text != m_source_texts.end() && text->closure == closure ? &*text : nullptr;
}

std::string_view Functions::source_text(const Closure& closure) const
{
    const SourceText* text = text_of(closure.number);
    if (!text)
        return {};
    const std::span<const uint8_t> bytes = m_image.bytes().subspan(text->start, text->end - text->start);
    return { reinterpret_cast<const char*>(bytes.data()), bytes.size() };
}

// The list in the source, if the text has one that fits the length of the function.
std::optional<std::vector<SourceParameter>> Functions::written_parameters(const Closure& closure) const
{
    std::optional<std::vector<SourceParameter>> written = parameters_in(source_text(closure), closure.kind.is_constructor());
    if (!written)
        return std::nullopt;
    const auto first_optional = std::ranges::find_if(
        *written, [](const SourceParameter& next) { return next.has_default || next.is_rest; });
    return first_optional - written->begin() == closure.length ? written : std::nullopt;
}

std::vector<std::string> Functions::parameter_names(uint32_t number) const
{
    // The other parameters of functions, and what the prototypes call the function itself.
    static constexpr std::array<std::string_view, 9> taken_by_engine {
        "callee", "argc", "inst", "cage", "newTarget", "this_", "numberTag", "notCellMask", "f",
    };
    std::vector<std::string> result;
    const std::optional<Closure> value = closure(number);
    const std::optional<std::vector<SourceParameter>> written = value ? written_parameters(*value) : std::nullopt;
    if (!written || written->size() + (value->takes_new_target && value->needs_new) < value->parameters)
        return result;
    std::unordered_set<std::string> taken;
    for (const SourceParameter& next : *written) {
        std::string name = next.is_rest || next.name.empty() ? "" : identifier_from("", printable(next.name, 60));
        if (is_reserved_in_c(name) || std::ranges::contains(taken_by_engine, name) || name.starts_with("__"))
            name += '_';
        const size_t start = name.find_first_not_of('_'); // the parser drops underscores in front
        const bool is_new = start != name.npos && taken.insert(name.substr(start)).second;
        result.push_back(is_new ? std::move(name) : "");
    }
    return result;
}

// object/AOTClosureWord.h, codegen/AOTEntryEmitter.cpp: numberOfRegisterParameters
std::string Functions::describe_parameters(const Closure& closure, const Details& details) const
{
    const uint32_t most_in_registers = m_image.is_x86() ? 4 : 8;
    const uint32_t in_registers = closure.parameters - std::min<uint32_t>(closure.parameters, closure.takes_new_target && closure.needs_new);
    // Functions with a rest array, or that use `arguments`, find all of them side by side. Then only the length is known.
    bool takes_list = false;
    if (const uint32_t unit = unit_at(closure.code_start); details.tables && unit < details.tables->count()) {
        SideTable table;
        details.tables->read(unit, table, SideTableReader::Parts::Head);
        takes_list = table.flags & SideTable::SpillsArgumentRegisters;
    }
    const bool is_exact = !takes_list && closure.parameters < most_in_registers;
    const std::string length = std::format(", length {}", closure.length);

    if (const std::optional<std::vector<SourceParameter>> written = written_parameters(closure)) {
        const auto has_rest = static_cast<uint32_t>(!written->empty() && written->back().is_rest);
        const auto count = static_cast<uint32_t>(written->size()) - has_rest;
        if (is_exact ? count == in_registers && !has_rest : count >= closure.length) {
            std::string result = count || !has_rest ? count ? plural(count, "parameter") : "no parameters" : "";
            if (has_rest)
                result += result.empty() ? "a rest array" : " and a rest array";
            else if (takes_list)
                result += " and `arguments`";
            if (closure.length != count)
                result += length;
            // The text of a class does not start with them.
            if (closure.kind.is_constructor() && !written->empty()) {
                result += ": ";
                for (const SourceParameter& next : *written)
                    (result += &next == &written->front() ? "" : ", ") += printable(next.text, 60);
            }
            return printable(result, 200);
        }
    }
    if (is_exact) {
        return (in_registers ? plural(in_registers, "parameter") : "no parameters")
            + (closure.length != in_registers ? length : "");
    }
    const uint32_t least = takes_list ? closure.length : std::max(in_registers, closure.length);
    return std::format("{}{}{}", least ? "at least " + plural(least, "parameter") : "",
        !takes_list ? "" : least ? " and the list of all (a rest array or `arguments`)" : "a rest array or `arguments`",
        !takes_list && closure.length != least ? length : "");
}

// The start of the source on one line.
std::string Functions::excerpt(const Closure& closure) const
{
    constexpr size_t longest = 100;
    std::string result;
    bool is_space = false;
    for (const char character : source_text(closure)) {
        if (character == ' ' || character == '\n' || character == '\t' || character == '\r') {
            is_space = !result.empty();
            continue;
        }
        if (is_space)
            result += ' ';
        is_space = false;
        result += character;
        if (result.size() > longest)
            break;
    }
    return printable(result, longest);
}

std::string Functions::describe_parent(uint32_t parent) const
{
    // Nothing in the database has the number of one that was only compiled into others. Those around it have lower ones.
    constexpr unsigned most_around = 32;
    for (unsigned count = 0; m_known[parent].label.empty() && units_of(parent).empty(); ++count) {
        const uint32_t around = parent_of(parent);
        if (around == none || around >= parent || count == most_around)
            return {};
        parent = around;
    }
    const Name& known = m_known[parent];
    if (known.source == NameSource::Module)
        return {}; // that is said already
    if (!known.label.empty())
        return known.source == NameSource::Parent ? known.label : "inside " + known.label;
    // Then what it is called in the database, where one can look for it.
    const auto first
        = std::ranges::lower_bound(m_units_by_source, parent, {}, [&](uint32_t other) { return m_units[other].source; });
    if (first == m_units_by_source.end() || m_units[*first].source != parent || *first >= m_names.size() || m_names[*first].empty())
        return std::format("inside function #{}", parent);
    std::string_view name = m_names[*first];
    if (const std::string end = suffix(m_units[*first]); name.ends_with(end))
        name.remove_suffix(end.size());
    return std::format("inside {}", name);
}

// An entry that the compiler has found to be unreachable only stops the program.
bool Functions::is_unused_entry(const Unit& unit, const SharedCode& shared) const
{
    if (unit.role != Role::CallEntry && unit.role != Role::ConstructEntry && unit.role != Role::AllocatingConstructEntry)
        return false;
    const uint32_t target = target_of_first_call(m_image, unit);
    if (target == none)
        return false;
    const SharedEntry* entry = shared.entry(shared.offset_in_first_copy(target));
    return entry && entry->noreturn && entry->name.starts_with("throw_type_check_failed_parameter");
}

std::string Functions::describe(uint32_t index, const Details& details) const
{
    const Unit& unit = m_units[index];
    if (unit.function == none)
        return {};
    std::string result;
    auto line = [&](std::string_view text) {
        if (!text.empty())
            (result += result.empty() ? "" : "\n") += text;
    };
    const Name& known = m_known[unit.source];
    const std::string heading = describe_heading(index, details);
    if (unit.role == Role::TableLookup && known.source < NameSource::Callback) {
        line(std::format("virtual call, finds the method of the object: {} or the same of another class", known.label));
        return result;
    }

    // The rest once for each source function, at its first unit; that is the body unless there is none.
    const auto first = std::ranges::lower_bound(
        m_units_by_source, unit.source, {}, [&](uint32_t other) { return m_units[other].source; });
    if (*first != index) {
        line(std::format("{}: {}", describe_role(unit), heading));
        if (is_unused_entry(unit, details.shared))
            line("never used, calls go to " + m_names[*first] + " directly");
        return result;
    }
    line(heading);
    if (known.source == NameSource::Module) {
        line(unit.module != none ? m_modules.describe(unit.module) : "");
        return result;
    }
    const std::span<const uint32_t> closures = closures_of(unit.source);
    const std::optional<Closure> value = closures.empty() ? std::nullopt : closure(closures.front());
    const std::string text = value ? excerpt(*value) : "";
    line(text);
    if (const auto constructor = m_class_of_constructor.find(unit.source); constructor != m_class_of_constructor.end()) {
        const Class* next = m_objects.find_class(constructor->second);
        if (next && !unit.kind.is_constructor() && known.label != m_objects.class_label(next->index))
            line("with `new` it makes a " + m_objects.class_label(next->index));
        else if (next && next->parent != none && text.empty())
            line(std::format("class {} extends {}", m_objects.class_label(next->index), m_objects.class_label(next->parent)));
    }
    if (const uint32_t parent = parent_of(unit.source); parent != none && known.source != NameSource::Parent)
        line(describe_parent(parent));
    if (value) {
        std::string call = describe_parameters(*value, details);
        if (const std::string captures = describe_captures(*value); !captures.empty())
            call += ", " + captures;
        line(call);
    }
    if (const auto getter = m_field_of_getter.find(unit.source); getter != m_field_of_getter.end())
        line("only returns this" + printable(m_image.access(getter->second), 100));
    if (m_without_await.contains(unit.source))
        line("never awaits");
    return result;
}

std::string Functions::numbers_of(uint32_t index) const
{
    const Unit& unit = m_units[index];
    if (unit.function == none)
        return std::format("fn {}", index);
    return std::format("fn {}, id {}{}, {}", index, unit.function,
        unit.source != unit.function ? std::format(" of {}", unit.source) : "", describe_role(unit));
}

// functions/src/tools/bash.ts
std::string Functions::folder(uint32_t module) const
{
    std::string result = "functions";
    if (module == none || module >= m_modules.modules().size())
        return result + "/unknown module";
    // A file can be several modules, main.ts and main.ts (#12).
    std::string_view path = m_modules.modules()[module].title;
    if (const size_t number = path.rfind(" (#"); number != path.npos && path.ends_with(')'))
        path = path.substr(0, number);
    if (path.starts_with('#'))
        return result + "/unnamed modules/" + printable(path, 60);
    std::vector<std::string> parts;
    while (!path.empty()) {
        // node:fs/promises
        size_t length = std::min(path.find_first_of(parts.empty() ? "/:" : "/"), path.size());
        if (std::string_view part = path.substr(0, length); !part.empty() && part != "." && part != "..")
            parts.push_back(printable(part, 60));
        path.remove_prefix(std::min(length + 1, path.size()));
    }
    constexpr size_t deepest = 6;
    for (size_t index = 0; index < parts.size(); ++index) {
        // The end says more than the start.
        if (parts.size() > deepest && index == 1) {
            result += "/...";
            index = parts.size() - deepest + 1;
        }
        (result += '/') += parts[index];
    }
    return result;
}

void Functions::add_code(std::vector<CodeItem>& items, const SharedCode& shared) const
{
    const Details details(m_image, static_cast<uint32_t>(m_units.size()), shared);
    std::vector<std::string> comments(m_units.size());
    parallel_for(m_units.size(), [&](size_t first, size_t last, unsigned) {
        for (size_t index = first; index < last; ++index) {
            try {
                comments[index] = describe(static_cast<uint32_t>(index), details);
            } catch (const FormatError&) {
                comments[index].clear();
            }
        }
    });
    std::unordered_map<uint32_t, std::string> folders;
    for (uint32_t index = 0; index < m_units.size(); ++index) {
        const Unit& unit = m_units[index];
        auto [path, is_new] = folders.try_emplace(unit.module);
        if (is_new)
            path->second = folder(unit.module);
        items.push_back({ .code_start = unit.code_start,
            .code_end = unit.code_end,
            .index = index,
            .kind = ItemKind::Function,
            .name = index < m_names.size() ? m_names[index] : "",
            .comment = std::move(comments[index]),
            .folder = path->second });
    }
}

void Functions::annotate(Annotations& notes) const
{
    const uint32_t first = m_image.first_closure();
    auto refer_to_code = [&](uint64_t from, uint32_t code) {
        notes.references.push_back({ from, m_image.place_of_code(code), ReferenceKind::Data });
    };
    for (uint32_t number = 0; number < m_closure_count; ++number) {
        std::optional<Closure> next = closure(number);
        if (!next)
            continue;
        uint64_t place = m_closure_words + uint64_t { number } * 8;
        refer_to_code(place, next->code_start);
        notes.comment(place, Topic::Data, mention(next->function));
    }

    // Tables with a FunctionID in the first word of each row.
    struct Rows {
        std::string_view table;
        uint32_t size;
        uint32_t offset; // of the FunctionID
    };
    static constexpr Rows tables[] { { "constructors", 8, 0 }, { "implementedBuiltins", 8, 0 },
        { "closurePropertyNames", 8, 0 }, { "fieldGetters", 12, 0 }, { "asyncFunctionsWithoutAwait", 4, 0 },
        { "compiledRuntimeFunctions", 12, 4 }, { "functionVariables", 8, 4 } };
    for (const Rows& rows : tables) {
        const Table table = m_image.table(rows.table);
        for (uint32_t row = 0; row < table.count; ++row) {
            uint64_t place = m_image.element(table, row, rows.size);
            uint32_t function = m_image.load<uint32_t>(place + rows.offset);
            notes.comment(place, Topic::Data, mention(function));
            if (std::optional<Closure> next = function >= first ? closure(function - first) : std::nullopt)
                refer_to_code(place, next->code_start);
            else if (std::span<const uint32_t> units = units_of(function); function < first && !units.empty())
                refer_to_code(place, m_units[units.front()].code_start);
        }
    }

    // Construct entry points, records of functions that are not shared, and functions whose counts are large.
    {
        const Table table = m_image.table("constructEntrypoints");
        for (uint32_t row = 0; row < table.count; ++row) {
            const uint64_t place = m_image.element(table, row, 8);
            const uint32_t function = m_image.load<uint32_t>(place);
            const uint32_t word = m_image.load<uint32_t>(place + 4);
            const uint32_t entry = word & 0x7fffffff;
            notes.comment(place, Topic::Data,
                std::format("construct entry point of {}: {}, {}", mention(function),
                    entry == 0x7fffffff ? std::string("none") : mention(entry),
                    word >> 31 ? "allocates this" : "does not allocate this"));
            if (std::optional<Closure> next = entry >= first ? closure(entry - first) : std::nullopt)
                refer_to_code(place, next->code_start);
            else if (std::span<const uint32_t> units = units_of(entry); entry < first && !units.empty())
                refer_to_code(place, m_units[units.front()].code_start);
        }
    }
    {
        const Table table = m_image.table("unsharedFunctionRecords");
        for (uint32_t row = 0; row < table.count; ++row) {
            const uint64_t place = m_image.element(table, row, 8);
            const uint32_t function = m_image.load<uint32_t>(place);
            const FunctionRecord record = m_image.load<FunctionRecord>(place + 4);
            notes.comment(place, Topic::Data,
                std::format("unshared function record of {}: {}", mention(function), describe_record(record)));
            if (std::span<const uint32_t> units = units_of(function); function < first && !units.empty())
                refer_to_code(place, m_units[units.front()].code_start);
        }
    }
    {
        const Table table = m_image.table("functionsWithLargeCounts");
        for (uint32_t row = 0; row < table.count; ++row) {
            const uint64_t place = m_image.element(table, row, 7);
            const uint32_t function = m_image.number24(place);
            const uint8_t references = m_image.load<uint8_t>(place + 3);
            const uint8_t captures = m_image.load<uint8_t>(place + 4);
            const uint16_t length = m_image.load<uint16_t>(place + 5);
            notes.comment(place, Topic::Data,
                std::format("{}: {} references, {} captures, length {}", mention(function), references, captures, length));
            if (std::span<const uint32_t> units = units_of(function); function < first && !units.empty())
                refer_to_code(place, m_units[units.front()].code_start);
            else if (std::optional<Closure> next = function >= first ? closure(function - first) : std::nullopt)
                refer_to_code(place, next->code_start);
        }
    }

    // The records that functions share, and the records of the functions that do not share.
    try {
        const Table records = m_image.table("functionRecords");
        for (uint32_t row = 0; row < records.count; ++row) {
            const uint64_t place = m_image.element(records, row, 4);
            const FunctionRecord record = m_image.load<FunctionRecord>(place);
            notes.comment(place, Topic::Data, std::format("function record {}: {}", row, describe_record(record)));
            notes.names.push_back({ place, std::format("funcrecord_{}", row) });
        }
    } catch (const FormatError&) {
    }
    try {
        const Table numbers = m_image.table("functionRecordNumbers");
        const Table records = m_image.table("functionRecords");
        for (uint32_t function = 0; function < numbers.count; ++function) {
            const uint64_t place = m_image.element(numbers, function, 1);
            const uint8_t number = m_image.load<uint8_t>(place);
            if (number == 0xff) {
                notes.comment(place, Topic::Data, std::format("function {}: own record", function));
                continue;
            }
            notes.comment(place, Topic::Data, std::format("function {}: shared record {}", function, number));
            if (number < records.count)
                notes.references.push_back({ place, m_image.element(records, number, 4), ReferenceKind::Data });
        }
    } catch (const FormatError&) {
    }
    try {
        const Table names = m_image.table("functionNames");
        for (uint32_t row = 0; row < names.count; ++row) {
            const uint64_t place = m_image.element(names, row, 3);
            const uint32_t id = m_image.number24(place);
            std::string text;
            try {
                text = id < m_image.header().end_of_identifiers ? m_image.key(id) : m_image.string(id).value_or({});
            } catch (const FormatError&) {
            }
            notes.comment(place, Topic::Data,
                std::format("function name {}: StringID 0x{:x} {}", row, id, text.empty() ? "(no text)" : text));
            notes.names.push_back({ place, std::format("funcname_{}", row) });
        }
    } catch (const FormatError&) {
    }
    try {
        const Table groups = m_image.table("functionNameGroups");
        const Table names = m_image.table("functionNames");
        for (uint32_t row = 0; row + 1 < groups.count; row += 2) {
            const uint64_t place = m_image.element(groups, row, 4);
            const uint32_t named = m_image.load<uint32_t>(place);
            const uint32_t first_name = m_image.load<uint32_t>(place + 4);
            notes.comment(place, Topic::Data,
                std::format("names of source functions {}..{}: mask 0x{:08x}, {} named, names from #{}",
                    row / 2 * 32, row / 2 * 32 + 31, named, std::popcount(named), first_name));
            if (first_name < names.count)
                notes.references.push_back({ place + 4, m_image.element(names, first_name, 3), ReferenceKind::Data });
        }
    } catch (const FormatError&) {
    }
    try {
        const Table facts = m_image.table("closureFacts");
        for (uint32_t row = 0; row < facts.count; ++row) {
            const uint64_t place = m_image.element(facts, row, 4);
            const FunctionKind kind { m_image.load<uint16_t>(place) };
            const uint8_t length = m_image.load<uint8_t>(place + 2);
            const uint8_t counts = m_image.load<uint8_t>(place + 3);
            notes.comment(place, Topic::Data,
                std::format("closure facts {}: {}, length {}, {} captures, {} references", row,
                    kind.describe().empty() ? "function" : kind.describe(), length, counts >> 4, counts & 15));
            notes.names.push_back({ place, std::format("closurefacts_{}", row) });
        }
    } catch (const FormatError&) {
    }

    // Rows of modules, and the steps that run their bodies.
    const Table modules = m_image.table("modules");
    for (uint32_t index = 0; index < m_modules.modules().size(); ++index) {
        uint32_t body = m_modules.modules()[index].body_source;
        if (std::span<const uint32_t> units = body != none ? units_of(body) : std::span<const uint32_t>(); !units.empty())
            refer_to_code(m_image.element(modules, index, 40), m_units[units.front()].code_start);
    }
    const Table steps = m_image.table("moduleStartSteps");
    for (uint32_t index = 0; index < steps.count; ++index) {
        constexpr uint32_t call_body = 2;
        uint64_t place = m_image.element(steps, index, 4);
        uint32_t step = m_image.load<uint32_t>(place);
        if ((step & 15) != call_body || step >> 5 >= m_units.size())
            continue;
        const Unit& unit = m_units[step >> 5];
        refer_to_code(place, unit.code_start);
        notes.comment(place, Topic::Call, "run " + mention(unit.function));
    }

    // A text contains those of the functions in it, so only the outermost ones become strings.
    uint64_t end = 0;
    for (const SourceText& text : texts_by_place()) {
        notes.comment(text.start, Topic::Data, "source of " + mention(first + text.closure));
        // The other way round, IDA shows the start of the text at the first instruction, as if that used it.
        if (std::span<const uint32_t> units = units_of(m_sources[text.closure]); !units.empty())
            refer_to_code(text.start, m_units[units.front()].code_start);
        if (text.start < end)
            continue;
        end = text.end;
        notes.data.push_back({ text.start, "char", static_cast<uint32_t>(text.end - text.start) });
    }
}

} // namespace bunaot

#include "objects.hpp"

#include "class_places.hpp"
#include "functions.hpp"
#include "instance.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <unordered_map>
#include <unordered_set>

namespace bunaot {

namespace {

// ---- object/AOTLayoutData.h ------------------------------------------------

constexpr uint64_t size_of_field = 12;
constexpr uint64_t size_of_operands_of_field = 12;
constexpr uint64_t size_of_method = 8;
constexpr uint64_t size_of_class_data = 56;
constexpr uint64_t size_of_extension_data = 16;
constexpr uint64_t size_of_environment = 28;
constexpr uint64_t size_of_variable = 8;
constexpr uint64_t size_of_allocation_row = 6;
constexpr uint64_t size_of_allocation_form = 10;
constexpr uint64_t size_of_constructed_allocation = 6;

constexpr uint32_t offset_of_first_field = 16;    // of an object
constexpr uint32_t offset_of_first_variable = 8;  // of an environment
constexpr uint32_t offset_in_first_extension = 8; // behind its bit set of cells

// ---- object/AOTRuntimeType.h -----------------------------------------------

enum Primitive : uint16_t {
    Undefined = 1 << 0, Null = 1 << 1, False = 1 << 2, True = 1 << 3, Integer = 1 << 4, WholeNumber = 1 << 5, FractionalNumber = 1 << 6,
    String = 1 << 7, Symbol = 1 << 8, BigInt = 1 << 9,
};

enum class CellTest : uint8_t {
    IsObject, IsCallable, CellTypeIs, ShapeIn, InheritsClassInfo, IsPristine, IsBuiltinCell, IsClosureOf, IsSymbol, SharingModeIs, IsNamespaceOf,
};

// runtime/JSType.h: what a program knows of the types of cells.
std::string_view name_of_cell_type(uint8_t type)
{
    static constexpr uint8_t first = 0x25;
    static constexpr std::array<std::string_view, 0x5e - first> names {
        "function", "function", "function", "function", "Boolean", "Number", "Error", "object", "arguments", "arguments", "arguments",
        "Array", "Array", "ArrayBuffer", "Int8Array", "Uint8Array", "Uint8ClampedArray", "Int16Array", "Uint16Array", "Int32Array",
        "Uint32Array", "Float16Array", "Float32Array", "Float64Array", "BigInt64Array", "BigUint64Array", "DataView", "object", "object",
        "object", "object", "object", "object", "AsyncDisposableStack", "DisposableStack", "module namespace", "object", "RegExp", "Date",
        "Proxy", "Generator", "object", "AsyncGenerator", "Array Iterator", "Iterator", "Iterator Helper", "Map Iterator", "Set Iterator",
        "String Iterator", "Iterator", "RegExp String Iterator", "object", "Promise", "Map", "Set", "WeakMap", "WeakSet",
    };
    return type >= first && type < first + names.size() ? names[type - first] : "object";
}

// ---- Names for C -----------------------------------------------------------

} // namespace

bool is_reserved_in_c(std::string_view name)
{
    static const std::unordered_set<std::string_view> words {
        "alignas", "alignof", "and", "and_eq", "asm", "auto", "bitand", "bitor", "bool", "break", "case", "catch", "char", "char8_t",
        "char16_t", "char32_t", "class", "co_await", "co_return", "co_yield", "compl", "concept", "const", "const_cast", "consteval",
        "constexpr", "constinit", "continue", "decltype", "default", "delete", "do", "double", "dynamic_cast", "else", "enum", "explicit",
        "export", "extern", "false", "far", "float", "for", "friend", "goto", "huge", "if", "inline", "int", "interface",
        "interrupt", "long", "mutable",
        "namespace", "near", "new", "noexcept", "not", "not_eq", "nullptr", "operator", "or", "or_eq", "private", "protected", "public",
        "linux", "register", "reinterpret_cast", "requires", "restrict", "return", "short", "signed", "sizeof", "static", "static_assert",
        "static_cast", "struct", "switch", "template", "this", "thread_local", "throw", "true", "try", "typedef", "typeid", "typename", "typeof",
        "union", "unix", "unsigned", "using", "virtual", "void", "volatile", "wchar_t", "while", "xor", "xor_eq",
        "_cdecl", "_export", "_fastcall", "_import", "_pascal", "_stdcall", "_BYTE", "_WORD", "_DWORD", "_QWORD", "_OWORD", "_TBYTE", "_UNKNOWN", "_BOOL1", "_BOOL2", "_BOOL4",
    };
    // IDA has many words of its own that begin with "__", and each version some others.
    return name.starts_with("__") || words.contains(name);
}

namespace {

std::string member_name(std::string_view text, uint32_t number)
{
    std::string name = identifier_from("", text);
    while (text.ends_with(')') && name.ends_with('_')) // Symbol(foo)
        name.pop_back();
    if (name.empty())
        return std::format("field{}", number);
    if (name[0] >= '0' && name[0] <= '9')
        name.insert(0, 1, '_');
    if (is_reserved_in_c(name))
        name += '_';
    return name;
}

// Counts things that are left out, for one warning about all of them.
struct Rejects {
    size_t count { 0 };
    std::string first {};

    void add(const FormatError& error)
    {
        if (!count++)
            first = error.what();
    }
    void report(std::string_view what, std::vector<std::string>& warnings) const
    {
        if (count)
            warnings.push_back(std::format("{} {} make no sense, the first: {}", count, what, first));
    }
};

constexpr size_t longest_description = 500; // of a record
constexpr size_t longest_label = 100; // in bytes; names of properties make most comments long

} // namespace

const Field* Layout::field_at(uint32_t offset, bool is_out_of_line) const
{
    auto starts_there = [&](const Field& field) { return field.offset == offset && field.is_out_of_line == is_out_of_line; };
    auto found = std::ranges::find_if(fields, starts_there);
    return found != fields.end() ? &*found : nullptr;
}

// ---- Records of layouts ------------------------------------------------------

// The fixed parts of LayoutData or EnvironmentData, and where the lists behind them are in the image.
struct Objects::Record {
    uint64_t start;
    uint64_t end;
    uint64_t at; // of the fixed part; ExtensionLayoutData and ClassData are in front of it
    Layout::Kind kind;
    uint32_t index;
    uint32_t shape;
    uint32_t size;
    uint32_t field_count;
    uint32_t operand_count { 0 }; // in rows
    uint32_t method_count { 0 };
    uint32_t static_method_count { 0 };
    uint32_t static_field_count { 0 };
    uint32_t extension { 0 };
    uint32_t extension_size { 0 };
    uint32_t extra_properties { 0 };
    uint8_t reference { 0 }; // representation of these two
    uint32_t base { none };
    uint32_t constructor { none };

    uint64_t fields() const
    {
        return end - static_fields_size() - methods_size() - operand_count * size_of_operands_of_field - field_count * size_of_field;
    }
    uint64_t operands() const { return fields() + field_count * size_of_field; }
    uint64_t methods() const { return operands() + operand_count * size_of_operands_of_field; }
    uint64_t static_fields() const { return methods() + methods_size(); }

private:
    uint64_t methods_size() const { return (uint64_t { method_count } + static_method_count) * size_of_method; }
    uint64_t static_fields_size() const { return static_field_count * size_of_field; }
};

Objects::Record Objects::read_record(uint64_t place) const
{
    // Formats 7 and later have the size and the number of key orders in 16 bits each.
    const bool is_long = m_image.header().format_version < 7;
    const uint64_t size_of_layout = is_long ? 32 : 28;
    uint64_t at = m_image.section_offset(Section::ProgramTables, place, size_of_layout);
    auto word = [&](uint64_t offset) { return m_image.load<uint32_t>(at + offset); };
    auto half = [&](uint64_t offset) { return m_image.load<uint16_t>(at + offset); };

    const uint32_t bits = word(0);
    if ((bits & 15) > static_cast<uint32_t>(Layout::Kind::ModuleNamespace) || place % 4)
        fail("layout record at 0x{:x} is of kind {}", at, bits & 15);
    Record record { .start = at, .end = 0, .at = at, .kind = static_cast<Layout::Kind>(bits & 15), .index = word(4), .shape = word(8),
        .size = is_long ? word(12) : half(12), .field_count = half(16) };
    if (half(18) % 3)
        fail("layout record at 0x{:x} has {} words of operands", at, half(18));
    record.operand_count = half(18) / 3;

    // The parts in front of the record are read from the record towards the start.
    auto step_back = [&](uint64_t size) {
        if (size > place)
            fail("layout record at 0x{:x} begins in front of its section", at);
        place -= size;
        return record.start = m_image.section_offset(Section::ProgramTables, place, size);
    };
    // Compressed to 32 bits, except with useWideReferences.
    auto add_reference = [&](uint32_t word, uint32_t& offset) {
        const Slot slot { word };
        const bool is_cell = slot.representation() == slot::Cell || slot.representation() == slot::Cell32;
        if (!is_cell || (record.reference && record.reference != slot.representation()))
            fail("layout record at 0x{:x} has a reference of representation {}", at, slot.representation());
        record.reference = slot.representation();
        offset = slot.offset();
    };
    if (bits >> 28 & 1)
        add_reference(m_image.load<uint32_t>(step_back(sizeof(uint32_t))), record.extra_properties);
    if (bits >> 29 & 1) {
        uint64_t extension = step_back(size_of_extension_data);
        add_reference(m_image.load<uint32_t>(extension), record.extension);
        record.extension_size = m_image.load<uint32_t>(extension + 4);
    }
    if (record.kind == Layout::Kind::Instance) {
        uint64_t data = step_back(size_of_class_data);
        uint32_t base = m_image.load<uint32_t>(data);
        record.base = base != none ? base : m_image.load<uint32_t>(data + 4);
        record.constructor = m_image.load<uint32_t>(data + 8);
        record.method_count = m_image.load<uint32_t>(data + 16);
        record.static_method_count = m_image.load<uint32_t>(data + 20);
        record.static_field_count = m_image.load<uint32_t>(data + 24);
    }
    uint64_t size_behind = (uint64_t { record.field_count } + record.static_field_count) * size_of_field
        + record.operand_count * size_of_operands_of_field + (uint64_t { record.method_count } + record.static_method_count) * size_of_method;
    uint64_t section = m_image.header().section(Section::ProgramTables).offset;
    record.end = m_image.section_offset(Section::ProgramTables, at - section, size_of_layout + size_behind) + size_of_layout + size_behind;

    // A class without instances has a record only for its members.
    if (record.size % 16 || (record.shape && record.size < offset_of_first_field))
        fail("layout record at 0x{:x} describes an object of {} bytes", at, record.size);
    if (record.index >= m_image.program_word(36))
        fail("layout record at 0x{:x} has index {}", at, record.index);
    for (uint32_t offset : { record.extension, record.extra_properties }) {
        const unsigned size = offset ? size_of_slot(record.reference) : 1;
        if (offset % size || (record.shape && offset && (offset < offset_of_first_field || uint64_t { offset } + size > record.size)))
            fail("layout record at 0x{:x} has a reference at +0x{:x}", at, offset);
    }
    return record;
}

Objects::Record Objects::read_environment(uint64_t place) const
{
    uint64_t at = m_image.section_offset(Section::ProgramTables, place, size_of_environment);
    auto word = [&](uint64_t offset) { return m_image.load<uint32_t>(at + offset); };
    if (m_image.load<uint8_t>(at) > static_cast<uint8_t>(Layout::Kind::ModuleNamespace) || place % 4)
        fail("environment at 0x{:x} is of kind {}", at, m_image.load<uint8_t>(at));
    Record record { .start = at, .end = 0, .at = at, .kind = static_cast<Layout::Kind>(m_image.load<uint8_t>(at)), .index = word(4), .shape = word(8),
        .size = word(16), .field_count = word(20) };
    uint64_t size = size_of_environment + record.field_count * size_of_variable;
    record.end = m_image.section_offset(Section::ProgramTables, place, size) + size;
    return record;
}

std::vector<Field> Objects::read_fields(uint64_t place, uint32_t count) const
{
    const uint32_t shift_of_type = m_image.program_word(52);
    if (shift_of_type > 16)
        fail("places of types are shifted by {}", shift_of_type);
    std::vector<Field> fields;
    fields.reserve(count);
    std::unordered_set<std::string> used { "header", "extension", "extraProperties" };
    for (uint32_t number = 0; number < count; ++number, place += size_of_field) {
        const uint32_t name = m_image.load<uint32_t>(place) & 0xffffff;
        const Slot slot { m_image.load<uint32_t>(place + 8) };
        if (name >= m_image.header().end_of_identifiers || !size_of_slot(slot.representation()))
            fail("field {} at 0x{:x} has key {} and representation {}", number, place, name, slot.representation());
        Field field { .name = {}, .key = name, .offset = slot.offset(), .representation = slot.representation() };
        field.flags = m_image.load<uint16_t>(place + 4);
        field.is_out_of_line = field.flags >> 1 & 1;
        field.type = uint32_t { m_image.load<uint16_t>(place + 6) } << shift_of_type;
        if (!name)
            field.name = std::format("hidden{}", number);
        else if (field.is_brand())
            field.name = "brand";
        else {
            const std::string key = text_of_key(name);
            field.name = field.is_private() ? "priv_" + member_name(std::string_view(key).substr(key.starts_with('#')), number)
                                            : member_name(key, number);
        }
        while (!used.insert(field.name).second)
            field.name += std::format("_{}", number);
        fields.push_back(std::move(field));
    }
    return fields;
}

void Objects::read_layout(const Record& record, Layout& layout) const
{
    layout = { .shape = record.shape, .index = record.index, .kind = record.kind, .size = record.size, .fields = {}, .at = record.at,
        .extension = record.extension, .extension_size = record.extension_size, .extra_properties = record.extra_properties,
        .reference = record.reference };
    layout.fields = read_fields(record.fields(), record.field_count);
    for (const Field& field : layout.fields) {
        const uint32_t first = field.is_out_of_line ? offset_in_first_extension : offset_of_first_field;
        const uint32_t end = field.is_out_of_line ? record.extension_size : record.size;
        const unsigned size = size_of_slot(field.representation);
        if (field.offset % size || field.offset < first || uint64_t { field.offset } + size > end)
            fail("shape {} has a field at +0x{:x} of {} bytes", record.shape, field.offset, end);
    }
    for (uint32_t number = 0; number < record.operand_count; ++number) {
        uint64_t operands = record.operands() + number * size_of_operands_of_field;
        uint32_t field = m_image.load<uint32_t>(operands);
        if (field >= layout.fields.size())
            fail("shape {} has a function for field {} of {}", record.shape, field, layout.fields.size());
        const uint32_t closure = m_image.load<uint32_t>(operands + 4);
        if (layout.fields[field].representation == slot::DeferredClosure && closure < m_image.header().end_of_closure_numbers)
            layout.fields[field].closure = closure;
    }
    for (Field& field : layout.fields)
        field.held = field.closure != none ? field.closure : function_held_by(field.type);
}

void Objects::read_layouts()
{
    const Table table = m_image.table("layouts");
    const uint32_t first_environment = m_image.program_word(32);
    std::vector<Record> records;
    Rejects rejects;
    uint64_t budget = m_image.header().section(Section::ProgramTables).size;
    for (uint32_t shape = 1; shape < table.count; ++shape) {
        uint32_t place = m_image.load<uint32_t>(m_image.element(table, shape, sizeof(uint32_t)));
        if (!place)
            continue;
        try {
            Record record = shape < first_environment ? read_record(place) : read_environment(place);
            if (record.shape != shape)
                fail("the record of shape {} is that of shape {}", shape, record.shape);
            // Records do not overlap, so together they are not larger than what they are in.
            if (record.end - record.start > budget)
                fail("the record of shape {} overlaps others", shape);
            budget -= record.end - record.start;
            records.push_back(record);
        } catch (const FormatError& error) {
            rejects.add(error);
            if (rejects.count > 1000 && rejects.count > records.size())
                fail("{} of the first {} make no sense: {}", rejects.count, shape, rejects.first);
        }
    }

    std::array<std::vector<Layout>, max_workers> parts;
    std::array<Rejects, max_workers> rejects_of_parts;
    parallel_for(records.size(), [&](size_t first, size_t last, unsigned worker) {
        for (size_t index = first; index < last; ++index) {
            const Record& record = records[index];
            Layout layout;
            try {
                if (record.shape < first_environment)
                    read_layout(record, layout);
                else {
                    layout = { .shape = record.shape, .index = record.index, .kind = record.kind, .size = record.size, .fields = {},
                        .at = record.at };
                    for (uint32_t number = 0; number < record.field_count; ++number) {
                        const Slot slot { m_image.load<uint32_t>(record.at + size_of_environment + number * size_of_variable + 4) };
                        const unsigned size = size_of_slot(slot.representation());
                        if (!size || slot.offset() % size || slot.offset() < offset_of_first_variable
                            || uint64_t { slot.offset() } + size > record.size)
                            fail("environment {} has a variable at +0x{:x} of {} bytes", record.shape, slot.offset(), record.size);
                        layout.fields.push_back({ .name = std::format("variable{}", number), .offset = slot.offset(),
                            .representation = slot.representation() });
                    }
                }
                parts[worker].push_back(std::move(layout));
            } catch (const FormatError& error) {
                rejects_of_parts[worker].add(error);
            }
        }
    });
    for (unsigned worker = 0; worker < max_workers; ++worker) {
        std::ranges::move(parts[worker], std::back_inserter(m_layouts));
        if (rejects_of_parts[worker].count && !rejects.count)
            rejects.first = rejects_of_parts[worker].first;
        rejects.count += rejects_of_parts[worker].count;
    }
    rejects.report("layouts", m_warnings);
}

const Layout* Objects::find_layout(uint32_t shape) const
{
    auto found = std::ranges::lower_bound(m_layouts, shape, {}, &Layout::shape);
    return found != m_layouts.end() && found->shape == shape ? &*found : nullptr;
}

// ---- Classes -----------------------------------------------------------------

void Objects::read_class(const Record& record, Class& result) const
{
    const uint32_t first_closure = m_image.first_closure();
    const uint32_t end_of_closures = m_image.end_of_closures();
    auto function = [&](uint32_t id) { return id >= first_closure && id < end_of_closures ? id : none; };
    result = { .index = record.index, .shape = record.shape, .constructor = function(record.constructor), .parent = record.base,
        .at = record.at };
    for (uint32_t number = 0; number < record.method_count + record.static_method_count; ++number) {
        uint64_t row = record.methods() + number * size_of_method;
        uint32_t word = m_image.load<uint32_t>(row);
        uint32_t kind = word >> 24 & 3;
        if (kind > static_cast<uint32_t>(ClassMember::Kind::Setter) || (word & 0xffffff) >= m_image.header().end_of_identifiers)
            fail("member {} of class {} is of kind {}", number, record.index, kind);
        result.members.push_back({ word & 0xffffff, function(m_image.load<uint32_t>(row + 4)), static_cast<ClassMember::Kind>(kind),
            number >= record.method_count });
    }
    result.static_fields = read_fields(record.static_fields(), record.static_field_count);
    const uint32_t size_of_statics = m_image.program_word(8);
    std::erase_if(result.static_fields,
        [&](const Field& field) { return uint64_t { field.offset } + size_of_slot(field.representation) > size_of_statics; });
}

void Objects::read_classes()
{
    // A bit for each layout index that has a record, and the number of records in front of every 32.
    const Table table = m_image.table("classes");
    const uint32_t limit = m_image.program_word(36);
    auto word = [&](uint64_t index) { return m_image.load<uint32_t>(m_image.element(table, index, sizeof(uint32_t))); };
    const uint64_t group_words = (uint64_t { limit } + 31) / 32 * 2;
    if (group_words > table.count)
        fail("{} words for {} layouts", table.count, limit);
    std::vector<Class> classes;
    Rejects rejects;
    uint64_t budget = m_image.header().section(Section::ProgramTables).size;
    uint32_t rank = 0;
    for (uint64_t group = 0; group < group_words; group += 2) {
        if (word(group + 1) != rank)
            fail("{} classes in front of layout {}, but {} are counted", rank, group * 16, word(group + 1));
        for (uint32_t bits = word(group); bits; bits &= bits - 1, ++rank) {
            const uint32_t index = static_cast<uint32_t>(group * 16 + std::countr_zero(bits));
            const uint32_t place = word(group_words + rank);
            Class& next = classes.emplace_back(Class { .index = index });
            try {
                Record record = read_record(place);
                if (record.index != index || record.kind != Layout::Kind::Instance)
                    fail("the record of class {} is that of layout {}", index, record.index);
                if (record.end - record.start > budget)
                    fail("the record of class {} overlaps others", index);
                budget -= record.end - record.start;
                read_class(record, next);
            } catch (const FormatError& error) {
                next = { .index = index };
                rejects.add(error);
                if (rejects.count > 1000 && rejects.count > classes.size() / 2)
                    fail("{} of the first {} make no sense: {}", rejects.count, classes.size(), rejects.first);
            }
        }
    }
    m_classes = std::move(classes);
    rejects.report("classes", m_warnings);
}

const Class* Objects::find_class(uint32_t layout_index) const
{
    auto found = std::ranges::lower_bound(m_classes, layout_index, {}, &Class::index);
    return found != m_classes.end() && found->index == layout_index ? &*found : nullptr;
}

// Where the text of a key is damaged, everything else about its owner still holds.
std::string Objects::text_of_key(uint32_t key) const
{
    try {
        return m_image.key(key);
    } catch (const FormatError&) {
        return "?";
    }
}

std::string Objects::name_of_key(uint32_t key) const
{
    if (!key)
        return "[computed]";
    // As Function.prototype.name has it: symbols in brackets.
    switch (m_image.key_kind(key)) {
    case KeyKind::WellKnownSymbol:
    case KeyKind::CreatedSymbol:
    case KeyKind::RegisteredSymbol:
        return std::format("[{}]", text_of_key(key));
    default:
        return text_of_key(key);
    }
}

std::string Objects::member_label(const ClassMember& member) const
{
    static constexpr std::array<std::string_view, 3> prefixes { "", "get ", "set " };
    return std::format("{}{}{}", member.is_static ? "static " : "", prefixes[static_cast<unsigned>(member.kind)], printable(name_of_key(member.key)));
}

// From the image, else from the variable or export that holds the class, else from what code does with it.
void Objects::name_classes()
{
    for (Class& next : m_classes) {
        if (next.constructor == none)
            continue;
        try {
            if (std::optional<uint32_t> name = m_image.stated_name_of(next.constructor))
                next.name = printable(m_image.string(*name).value_or(""));
        } catch (const FormatError&) {
            continue; // remains without a name
        }
    }
    // Several modules can export one variable, under names of their own. A name of one or two letters is what a minifier
    // leaves, and `default` says nothing.
    auto is_better = [](std::string_view name, std::string_view than) {
        auto rank = [](std::string_view text) { return text.empty() || text == "default" ? 0 : text.size() < 3 ? 1 : 2; };
        return std::tuple(rank(name), name.size()) > std::tuple(rank(than), than.size());
    };
    std::unordered_map<uint32_t, std::string> names; // by layout index
    auto suggest = [&](uint32_t offset, const std::string& name) {
        auto held = m_class_of_variable.find(offset);
        if (held == m_class_of_variable.end())
            return;
        if (std::string& known = names[held->second]; is_better(name, known))
            known = name;
    };
    for (const ModuleExport& next : m_modules.exports()) {
        if (next.slot != none)
            suggest(next.slot, next.name);
    }
    for (const auto& [offset, index] : m_class_of_variable) {
        if (std::optional<StaticVariable> variable = m_modules.variable(offset))
            suggest(offset, variable->name);
    }
    // `exports.Name = class` and `this.name = "Name"`. Such names must be those that the image states, where it states
    // some. A bundler writes `_` in front of a name that it needs twice.
    auto without_mark = [](std::string_view name) { return name.substr(name.starts_with('_')); };
    auto can_trust = [&](const std::unordered_map<uint32_t, std::string>& names_of_code) {
        size_t equal = 0;
        size_t different = 0;
        for (const Class& next : m_classes) {
            if (auto found = names_of_code.find(next.index); found != names_of_code.end() && !next.name.empty())
                ++(without_mark(printable(found->second)) == without_mark(next.name) ? equal : different);
        }
        return different * 9 <= equal;
    };
    const bool trusts_stored_names = can_trust(m_stored_name_of_class);
    const bool trusts_names_of_objects = can_trust(m_name_of_objects);
    for (Class& next : m_classes) {
        if (!next.name.empty())
            continue;
        if (auto found = names.find(next.index); found != names.end() && found->second != "default")
            next.name = printable(found->second);
        else if (auto stored = m_stored_name_of_class.find(next.index); stored != m_stored_name_of_class.end() && trusts_stored_names)
            next.name = printable(stored->second);
        else if (auto of_objects = m_name_of_objects.find(next.index); of_objects != m_name_of_objects.end() && trusts_names_of_objects) {
            next.name = printable(of_objects->second);
            next.is_named_like_objects = true;
        }
    }
}

void Objects::name_places_of_classes()
{
    for (const auto& [offset, index] : m_class_of_variable)
        m_static_variables.try_emplace(offset, StaticVariable { .name = class_label(index), .representation = 0 });
    for (const Class& next : m_classes) {
        for (const Field& field : next.static_fields) {
            if (field.key && !field.is_brand())
                m_static_variables.try_emplace(field.offset,
                    StaticVariable { .name = std::format("{}.{}", class_label(next.index), name_of_key(field.key)),
                        .representation = field.representation });
        }
    }
}

std::string Objects::class_label(uint32_t layout_index) const
{
    const Class* found = find_class(layout_index);
    return found && !found->name.empty() ? found->name : std::format("Class_{}", layout_index);
}

// ---- Text --------------------------------------------------------------------

std::string Objects::label(uint32_t shape) const
{
    const Layout* layout = find_layout(shape);
    if (!layout)
        return std::format("shape {}", shape);
    switch (layout->kind) {
    case Layout::Kind::Instance:
        return class_label(layout->index);
    case Layout::Kind::Environment:
        return std::format("scope of {} variable{}", layout->fields.size(), layout->fields.size() == 1 ? "" : "s");
    case Layout::Kind::Closure:
        return "function";
    default:
        return m_labels[static_cast<size_t>(layout - m_layouts.data())];
    }
}

// Much of the code refers to a few layouts, and those can be large.
void Objects::make_labels()
{
    m_labels.assign(m_layouts.size(), {});
    parallel_for(m_layouts.size(), [&](size_t first, size_t last, unsigned) {
        for (size_t place = first; place < last; ++place) {
            const std::vector<const Field*> fields = properties_of(m_layouts[place]);
            m_labels[place] = list_of_keys(fields, fields.size(), false);
        }
    });
}

// Fields without a key are the engine's own.
std::vector<const Field*> Objects::properties_of(const Layout& layout)
{
    std::vector<const Field*> fields;
    for (const Field& field : layout.fields) {
        if (field.key && !field.is_brand())
            fields.push_back(&field);
    }
    return fields;
}

// `count` is what there are if `fields` are only the first ones.
std::string Objects::list_of_keys(std::span<const Field* const> fields, size_t count, bool with_types) const
{
    const size_t longest = with_types ? longest_description : longest_label;
    size_t left = count;
    std::string result = "{";
    for (const Field* field : fields) {
        std::string name = text_of_key(field->key);
        const KeyKind kind = m_image.key_kind(field->key);
        if (kind == KeyKind::Text)
            name = is_identifier(name) ? printable(name) : quoted(name);
        else
            name = printable(name_of_key(field->key));
        if (with_types) {
            name += field->is_optional() ? "?" : "";
            if (std::string type = type_text(field->type); !type.empty())
                name += ": " + type;
        }
        if (result.size() > 1 && result.size() + name.size() > longest)
            return result + std::format(", ...{} more}}", left);
        (result += result.size() > 1 ? ", " : "") += name;
        --left;
    }
    return result + '}';
}

uint32_t Objects::shape_of_allocation(uint32_t row) const
{
    const std::optional<Allocation> found = allocation(row);
    return found ? found->shape : none;
}

std::optional<Allocation> Objects::allocation(uint32_t row) const
{
    try {
        return read_allocation(row);
    } catch (const FormatError&) {
        return std::nullopt;
    }
}

std::optional<Allocation> Objects::read_allocation(uint32_t row) const
{
    const Table rows = m_image.table("allocationRows");
    const Table forms = m_image.table("allocationForms");
    if (row >= rows.count)
        return std::nullopt;
    const uint64_t at = m_image.element(rows, row, size_of_allocation_row);
    const uint32_t form = m_image.number24(at + 3);
    if (form >= forms.count)
        return std::nullopt;
    const uint64_t data = m_image.element(forms, form, size_of_allocation_form);
    const uint8_t bits = m_image.load<uint8_t>(data + 7);
    Allocation result { .shape = m_image.number24(at), .size = (uint32_t { bits } >> 2 << 16 | m_image.load<uint16_t>(data + 8)) * 8,
        .constructor = none };
    if (bits >> 1 & 1) {
        // Rows for constructors ascend.
        const Table constructed = m_image.table("constructedAllocations");
        uint32_t first = 0;
        for (uint32_t last = constructed.count; first < last;) {
            uint32_t middle = first + (last - first) / 2;
            if (m_image.number24(m_image.element(constructed, middle, size_of_constructed_allocation)) < row)
                first = middle + 1;
            else
                last = middle;
        }
        if (first < constructed.count) {
            uint64_t found = m_image.element(constructed, first, size_of_constructed_allocation);
            if (m_image.number24(found) == row)
                result.constructor = m_image.number24(found + 3);
        }
    }
    return result;
}

std::string Objects::property_run(uint32_t number) const
{
    // Starts of the runs, one more than there are, then for each run the number of names and the names.
    const Table table = m_image.table("propertyRuns");
    if (!number || number >= table.count)
        return {};
    try {
        auto word = [&](uint64_t index) { return m_image.load<uint32_t>(m_image.element(table, index, sizeof(uint32_t))); };
        const uint32_t starts = word(0);
        if (number >= starts)
            return {};
        const uint32_t start = word(number - 1);
        const uint32_t count = word(start) & 0xffff;
        std::string result;
        for (uint32_t index = 0; index < count; ++index) {
            std::string name = printable(name_of_key(word(uint64_t { start } + 1 + index)));
            if (index && result.size() + name.size() > longest_label)
                return result + std::format(", ...{} more", count - index);
            (result += index ? ", " : "") += name;
        }
        return result;
    } catch (const FormatError&) {
        return {};
    }
}

uint32_t Objects::function_held_by(uint32_t type) const
{
    // A type with one test, for one function, and no strings.
    uint64_t at = m_image.section_offset(Section::ProgramTables, type, 8);
    if (m_image.load<uint32_t>(at + 4) != 1)
        return none;
    uint64_t test = m_image.section_offset(Section::ProgramTables, uint64_t { type } + 8, 8);
    uint32_t number = m_image.load<uint32_t>(test + 4);
    const bool is_closure = m_image.load<uint8_t>(test) == static_cast<uint8_t>(CellTest::IsClosureOf);
    return is_closure && number < m_image.header().end_of_closure_numbers ? number : none;
}

std::string Objects::type_text(uint32_t type) const
{
    try {
        return read_type(type);
    } catch (const FormatError&) {
        return {};
    }
}

std::string Objects::read_type(uint32_t type) const
{
    constexpr uint8_t has_range = 1;
    constexpr uint32_t most_literals = 4;
    constexpr uint32_t most_tests = 16;
    const uint64_t at = m_image.section_offset(Section::ProgramTables, type, 8);
    const uint16_t primitives = m_image.load<uint16_t>(at);
    const uint8_t flags = m_image.load<uint8_t>(at + 2);
    const uint32_t tests = m_image.load<uint16_t>(at + 4);
    const uint32_t literals = m_image.load<uint16_t>(at + 6);
    auto word = [&](uint64_t index) {
        return m_image.load<uint32_t>(m_image.section_offset(Section::ProgramTables, type + 8 + index * 4, 4));
    };

    std::vector<std::string> parts;
    auto add = [&](std::string part) {
        if (std::ranges::find(parts, part) == parts.end())
            parts.push_back(std::move(part));
    };
    bool takes_every_object = false;
    for (uint32_t index = 0; index < std::min(tests, most_tests); ++index)
        takes_every_object |= (word(uint64_t { index } * 2) & 0xff) == static_cast<uint32_t>(CellTest::IsObject);
    // Whatever is no number, no boolean and not missing is a cell; the compiler knows that more often than what it is.
    if (takes_every_object && primitives & String && primitives & Symbol && primitives & BigInt)
        return {};
    if (primitives & False && primitives & True)
        add("boolean");
    else if (primitives & (False | True))
        add(primitives & True ? "true" : "false");
    if (primitives & FractionalNumber)
        add("number");
    else if (primitives & (Integer | WholeNumber)) {
        const uint64_t range = type + 8 + (uint64_t { tests } * 2 + literals) * 4;
        add(flags & has_range ? text_of_range(range) : "integer");
    }
    if (primitives & String)
        add("string");
    if (primitives & Symbol)
        add("symbol");
    if (primitives & BigInt)
        add("bigint");
    for (uint32_t index = 0; index < std::min(literals, most_literals); ++index)
        add(quoted(m_image.string(word(uint64_t { tests } * 2 + index)).value_or(""), 40));
    if (literals > most_literals)
        add("...");
    for (uint32_t index = 0; index < std::min(tests, most_tests); ++index) {
        const uint32_t test = word(uint64_t { index } * 2);
        if (static_cast<CellTest>(test & 0xff) == CellTest::CellTypeIs) {
            const std::string_view first = name_of_cell_type(test >> 8 & 0xff);
            const std::string_view last = name_of_cell_type(test >> 16 & 0xff);
            add(std::string(first));
            add(std::string((test >> 16 & 0xff) - (test >> 8 & 0xff) > 1 && first != last ? "object" : last));
        } else
            add(text_of_test(static_cast<uint8_t>(test), word(uint64_t { index } * 2 + 1)));
    }
    if (primitives & Null)
        add("null");
    if (primitives & Undefined)
        add("undefined");
    std::string result;
    for (const std::string& part : parts)
        (result += result.empty() ? "" : " | ") += part;
    return result;
}

// Lowest and highest value of an integer, at an offset in the tables of the program.
std::string Objects::text_of_range(uint64_t offset) const
{
    const uint64_t place = m_image.section_offset(Section::ProgramTables, offset, 16);
    const int64_t lowest = m_image.load<int64_t>(place);
    const int64_t highest = m_image.load<int64_t>(place + 8);
    if (lowest == highest)
        return std::to_string(lowest);
    return lowest > INT32_MIN && highest < INT32_MAX ? std::format("{} to {}", lowest, highest) : "integer";
}

std::string Objects::text_of_test(uint8_t test, uint32_t operand) const
{
    switch (static_cast<CellTest>(test)) {
    case CellTest::ShapeIn: {
        const uint64_t set = m_image.section_offset(Section::ProgramTables, operand, 16);
        return m_image.load<uint32_t>(set + 4) == 1 ? label(m_image.load<uint32_t>(set)) : "object";
    }
    case CellTest::IsCallable:
    case CellTest::IsClosureOf:
        return "function";
    case CellTest::IsNamespaceOf:
        return "module namespace";
    case CellTest::IsSymbol:
        return "symbol";
    default:
        return "object";
    }
}

// ---- Construction ------------------------------------------------------------

template<typename Step>
void Objects::attempt(std::string_view what, Step&& step)
{
    try {
        step();
    } catch (const FormatError& error) {
        m_warnings.push_back(std::format("cannot read the {}: {}", what, error.what()));
    }
}

Objects::Objects(const Image& image, const InstanceLayout& instance, const Modules& modules)
    : m_image(image)
    , m_modules(modules)
{
    attempt("layouts", [&] { read_layouts(); });
    attempt("classes", [&] { read_classes(); });
    attempt("places of classes", [&] {
        ClassPlaces found = find_class_places(image, instance, m_classes);
        m_class_of_variable = std::move(found.class_of_slot);
        m_stored_name_of_class = std::move(found.name_of_class);
        m_name_of_objects = std::move(found.name_of_objects);
        m_warnings.insert(m_warnings.end(), found.warnings.begin(), found.warnings.end());
    });
    attempt("names of classes", [&] {
        name_classes();
        name_places_of_classes();
    });
    m_labels.assign(m_layouts.size(), "?");
    attempt("keys of objects", [&] { make_labels(); });
    attempt("types of objects", [&] { make_types(); });
    if (m_type_of_layout.size() != m_layouts.size()) {
        m_type_of_layout.assign(m_layouts.size(), none);
        m_extension_type_of_layout.assign(m_layouts.size(), none);
    }
}

// What classes have as members. Several can have one function: Duplex copies the methods of Writable. Then it is of the
// class that is written in the same module, and of those of the one in front.
std::vector<Objects::FunctionName> Objects::names_of_members(std::unordered_set<uint32_t>& named) const
{
    struct Use {
        uint32_t function;
        bool is_elsewhere; // the class is of another module
        uint32_t constructor;
        const Class* owner;
        const ClassMember* member;
    };
    std::vector<Use> uses;
    for (const Class& next : m_classes) {
        const uint32_t constructor = next.constructor != none ? m_image.source_of(next.constructor) : none;
        for (const ClassMember& member : next.members) {
            if (member.function == none)
                continue;
            const uint32_t module = m_modules.module_of(m_image.source_of(member.function));
            const bool is_elsewhere = constructor != none && m_modules.module_of(constructor) != module;
            uses.push_back({ member.function, is_elsewhere, constructor, &next, &member });
        }
    }
    std::ranges::stable_sort(uses, {}, [](const Use& use) { return std::tuple(use.function, use.is_elsewhere, use.constructor); });
    std::vector<FunctionName> names;
    for (const Use& use : uses) {
        // A function that is written elsewhere and has a name of its own is a property of the class, like
        // Stream.pipeline in legacy.ts; one without a name is a method: Worker.prototype.disconnect = function () {}.
        if (use.is_elsewhere && m_image.stated_name_of(m_image.source_of(use.function)))
            continue;
        if (named.insert(use.function).second)
            names.push_back({ use.function, NameSource::Member,
                std::format("{}.{}", class_label(use.owner->index), member_label(*use.member)) });
    }
    return names;
}

std::vector<Objects::FunctionName> Objects::function_names() const
{
    const uint32_t first_closure = m_image.first_closure();
    // A class can be a member of another one: `static Transform = Transform`. It keeps its own name.
    std::unordered_set<uint32_t> members;
    for (const Class& next : m_classes) {
        if (next.constructor != none)
            members.insert(next.constructor);
    }
    std::vector<FunctionName> names = names_of_members(members);
    std::unordered_set<uint32_t> constructors;
    for (const Class& next : m_classes) {
        if (next.constructor != none && !next.name.empty() && constructors.insert(next.constructor).second)
            names.push_back({ next.constructor, NameSource::Constructor, next.name });
    }

    // A field that never holds anything but one function is the property that the program defines it as. If there are
    // several with different names, take the one that most layouts have.
    std::unordered_map<uint64_t, uint32_t> uses;
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> best; // number of uses and key by number of the function
    for (const Layout& layout : m_layouts) {
        for (const Field& field : layout.fields) {
            if (field.held == none || !field.key || field.is_brand())
                continue;
            uint32_t count = ++uses[uint64_t { field.held } << 32 | field.key];
            auto& [most, key] = best[field.held];
            if (count > most || (count == most && field.key < key)) {
                most = count;
                key = field.key;
            }
        }
    }
    for (const auto& [closure, use] : best) {
        if (uint32_t function = first_closure + closure; !members.contains(function))
            names.push_back({ function, NameSource::Field, printable(name_of_key(use.second)) });
    }
    return names;
}

std::string Objects::describe(const Layout& layout) const
{
    const Class* owner = layout.kind == Layout::Kind::Instance ? find_class(layout.index) : nullptr;
    // How large a function object is depends on what it captures.
    const std::string what = std::format("shape {}{}: ", layout.shape, layout.size ? std::format(", {} bytes", layout.size) : "");
    if (layout.kind == Layout::Kind::Environment || layout.kind == Layout::Kind::Closure)
        return what + label(layout.shape);
    const std::vector<const Field*> fields = properties_of(layout);
    return what + (owner ? describe(*owner) + ' ' : "") + list_of_keys(fields, fields.size(), true);
}

std::string Objects::describe(const Class& next) const
{
    std::string result = "class " + class_label(next.index);
    if (next.parent != none)
        result += " extends " + class_label(next.parent);
    if (next.is_named_like_objects)
        result += " (that is the name of its objects)";
    return result;
}

void Objects::annotate(Annotations& notes) const
{
    // The records are not in a table of their own: tables have their places, counted from the start of the section.
    const uint64_t section = m_image.header().section(Section::ProgramTables).offset;
    auto annotate_record = [&](Annotations& part, const Record& record, std::string name, std::string comment) {
        // ExtensionLayoutData and ClassData are in front of the record that everything else refers to.
        if (record.at > record.start)
            part.data.push_back({ record.start, "dword", static_cast<uint32_t>((record.at - record.start) / 4) });
        if (record.end > record.at)
            part.data.push_back({ record.at, "dword", static_cast<uint32_t>((record.end - record.at) / 4) });
        part.names.push_back({ record.at, std::move(name) });
        part.comment(record.at, Topic::Note, std::move(comment));
    };
    const std::vector<std::string> identifiers = identifiers_of_classes();
    for (const Class& next : m_classes) {
        if (!next.at)
            continue;
        const Layout* layout = find_layout(next.shape);
        std::string comment = layout ? describe(*layout) : describe(next);
        std::string members;
        size_t left = next.members.size() + next.static_fields.size();
        auto add = [&](const std::string& text) {
            if (members.size() + text.size() <= longest_description) {
                (members += ", ") += text;
                --left;
            }
        };
        for (const ClassMember& member : next.members)
            add(member_label(member) + "()");
        for (const Field& field : next.static_fields)
            add("static " + (field.is_brand() ? "brand" : printable(name_of_key(field.key))));
        if (!members.empty())
            comment += " with " + members.substr(2) + (left ? std::format(", ...{} more", left) : "");
        annotate_record(notes, read_record(next.at - section), "class_" + identifiers[static_cast<size_t>(&next - m_classes.data())],
            std::move(comment));
        if (const Class* parent = next.parent != none ? find_class(next.parent) : nullptr; parent && parent->at)
            notes.references.push_back({ next.at, parent->at, ReferenceKind::Data });
    }

    const uint32_t first_environment = m_image.program_word(32);
    std::array<Annotations, max_workers> parts;
    parallel_for(m_layouts.size(), [&](size_t first, size_t last, unsigned worker) {
        for (size_t index = first; index < last; ++index) {
            const Layout& layout = m_layouts[index];
            const Class* owner = layout.kind == Layout::Kind::Instance ? find_class(layout.index) : nullptr;
            if (owner && owner->at == layout.at)
                continue;
            const uint64_t place = layout.at - section;
            annotate_record(parts[worker], layout.shape < first_environment ? read_record(place) : read_environment(place),
                std::format("layout_{}", layout.shape), describe(layout));
        }
    });
    for (Annotations& part : parts)
        notes.append(std::move(part));

    const Table rows = m_image.table("allocationRows");
    for (uint32_t row = 0; row < rows.count; ++row) {
        const uint64_t at = m_image.element(rows, row, size_of_allocation_row);
        if (const Layout* layout = find_layout(m_image.number24(at)))
            notes.references.push_back({ at, layout->at, ReferenceKind::Data });
    }
    const Table runs = m_image.table("propertyRuns");
    const uint32_t starts = runs.count ? m_image.load<uint32_t>(m_image.element(runs, 0, sizeof(uint32_t))) : 0;
    for (uint32_t number = 1; number < std::min(starts, runs.count); ++number) {
        const uint32_t start = m_image.load<uint32_t>(m_image.element(runs, number - 1, sizeof(uint32_t)));
        if (start >= starts && start < runs.count)
            notes.comment(m_image.element(runs, start, sizeof(uint32_t)), Topic::Note, std::format("run {}: {}", number, property_run(number)));
    }
}

} // namespace bunaot

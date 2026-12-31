#include "numbers.hpp"

#include "runtime_maps.hpp"

#include <bit>
#include <cmath>

namespace bunaot {

namespace {

constexpr size_t longest_text = 120;
constexpr size_t longest_name = 60;

// ir/schema/program-records.def
constexpr std::array<std::string_view, 8> error_kinds {
    "Error", "EvalError", "RangeError", "ReferenceError", "SyntaxError", "TypeError", "URIError", "AggregateError",
};
constexpr std::array<std::string_view, 29> runtime_error_kinds {
    "UninitializedBinding", "ConstantAssignment", "UninitializedThis", "ThisAlreadyBound", "DeleteSuperProperty",
    "UnresolvableReference", "ImportAssignment", "NotDestructurable", "DerivedConstructorResult", "StaticPrototypeKey",
    "IteratorResultNotObject", "IteratorWithoutThrowMethod", "IteratorNotObject", "InvalidPrivateRead", "InvalidPrivateWrite",
    "InvalidPrivateBrand", "PrivateFieldExists", "PrivateMethodWrite", "PrivateAccessorWithoutGetter",
    "PrivateAccessorWithoutSetter", "StaticPrivateInNotObject", "SpreadResultNotObject", "OmittedFromExecutable",
    "FunctionNotCompiled", "AsyncFromSyncIteratorMissing", "AsyncFromSyncIteratorNotObject", "ResourceNotObject",
    "DisposeMethodAbsent", "DisposeMethodNotCallable",
};

constexpr std::array<std::string_view, 12> typed_array_types {
    "Int8Array", "Uint8Array", "Uint8ClampedArray", "Int16Array", "Uint16Array", "Int32Array", "Uint32Array",
    "Float16Array", "Float32Array", "Float64Array", "BigInt64Array", "BigUint64Array",
};

std::string_view name_of_js_type(uint32_t type)
{
    constexpr uint8_t first = 0x25;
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

constexpr uint32_t mask_of_binding = (1u << 28) - 1; // GlobalBindings::identifierMask; flags are above
constexpr uint32_t kinds_of_builtin_cells = 4;

constexpr uint32_t flags_of_regexp = 0xff;
constexpr uint32_t counts_matches = 1u << 31;

// runtime/AOTOperationData.h: WrittenNativeResult
struct NativeResult {
    uint32_t bits;

    unsigned kinds() const { return bits & 0xff; }
    bool constructs() const { return bits >> 8 & 1; }
    uint32_t builtin() const { return bits >> 9 & ((1u << 22) - 1); }
};

// JSCJSValue.h
constexpr uint64_t number_tag = 0xfffe000000000000;
constexpr uint64_t offset_of_doubles = 1ull << 49;

std::string_view text_of_constant(uint64_t value)
{
    switch (value) {
    case 2: return "null";
    case 6: return "false";
    case 7: return "true";
    case 10: return "undefined";
    default: return {};
    }
}

bool is_boxed_number(uint64_t value)
{
    return value >= number_tag ? value - number_tag <= none : value >= offset_of_doubles;
}

std::string shortened(std::string text) { return text.size() <= longest_text ? text : printable(text, longest_text); }

// Up to 8 characters from bit 0 on. Of 7 the fourth one is there twice (codegen/AOTStringEmitterComparisons.cpp,
// packStringIntoRegister).
std::optional<std::string> packed_text(uint64_t value, uint32_t length)
{
    if (!length || length > 8)
        return std::nullopt;
    if (length == 7) {
        if ((value >> 24 & 0xff) != (value >> 32 & 0xff))
            return std::nullopt;
        value = (value & 0xffffffff) | value >> 40 << 32;
    }
    if (length < 8 && value >> length * 8)
        return std::nullopt;
    std::string result;
    for (uint32_t index = 0; index < length; ++index)
        append_utf8(result, value >> index * 8 & 0xff);
    return result;
}

} // namespace

std::string part_of_name(std::string_view text)
{
    std::string result;
    bool is_gap = false;
    for (unsigned char c : text) {
        bool is_plain = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || c == '$';
        if (!is_plain) {
            is_gap = true;
            continue;
        }
        if (result.size() >= longest_name)
            break;
        if (is_gap && !result.empty())
            result += '_';
        is_gap = false;
        result += static_cast<char>(c);
    }
    if (!result.empty() || text.empty())
        return result;
    result = "x";
    for (unsigned char c : text.substr(0, 8))
        result += std::format("{:02x}", c);
    return result;
}

std::string_view enum_of(Space space)
{
    switch (space) {
    case Space::Name: return "AOTKey";
    case Space::StringCell: return "AOTStringCellNumber";
    case Space::KeyCell: return "AOTKeyCellNumber";
    case Space::GlobalBinding: return "AOTGlobalBindingNumber";
    case Space::BuiltinCell: return "AOTBuiltinCellNumber";
    case Space::ErrorKind: return "AOTErrorKind";
    case Space::RuntimeErrorKind: return "AOTRuntimeErrorKind";
    case Space::Allocation: return "AOTAllocationSite";
    case Space::ClassLayout: return "AOTClassNumber";
    case Space::ClassRank: return "AOTClassRank";
    case Space::Closure: return "AOTFunctionNumber";
    case Space::Module: return "AOTModuleNumber";
    case Space::Request: return "AOTClassRequest";
    case Space::JSType: return "JSType";
    case Space::TypedArrayType: return "AOTTypedArrayType";
    case Space::DirectFunction: return "AOTDirectFunctionOffset";
    default: return {};
    }
}

std::string text_of_double(double number)
{
    if (!std::isfinite(number))
        return std::isnan(number) ? "NaN" : number < 0 ? "-Infinity" : "Infinity";
    double size = std::abs(number);
    if (!number)
        return std::signbit(number) ? "-0" : "0";
    if (size >= 1e-6 && size < 1e21) {
        std::array<char, 64> digits;
        auto end = std::to_chars(digits.data(), digits.data() + digits.size(), number, std::chars_format::fixed).ptr;
        return { digits.data(), end };
    }
    return std::format("{}", number);
}

std::optional<std::string> text_of_value(uint64_t value)
{
    if (std::string_view text = text_of_constant(value); !text.empty())
        return std::string(text);
    if (!is_boxed_number(value))
        return std::nullopt;
    if (value >= number_tag)
        return std::format("{}", static_cast<int32_t>(value));
    return text_of_double(std::bit_cast<double>(value - offset_of_doubles));
}

Numbers::Numbers(const Image& image, const InstanceLayout& instance, const Builtins& builtins, const Modules& modules,
    const Objects& objects, const Functions& functions, const RegExps& regexps)
    : m_image(image)
    , m_instance(instance)
    , m_builtins(builtins)
    , m_modules(modules)
    , m_objects(objects)
    , m_functions(functions)
    , m_regexps(regexps)
    , m_key_cells(image.table("keyCellIdentifiers"))
    , m_bindings(image.table("globalBindings"))
    , m_big_ints(image.table("bigIntConstants"))
    , m_classes(image.table("classes"))
{
    // Without these no class and no run is valid, which is all that can be said then.
    try {
        m_layout_indices = image.program_word(36);
        m_class_groups = static_cast<uint32_t>((uint64_t { m_layout_indices } + 31) / 32 * 2);
        if (m_class_groups > m_classes.count)
            m_layout_indices = m_class_groups = 0;
        if (Table runs = image.table("propertyRuns"); runs.count)
            m_property_runs = image.load<uint32_t>(image.element(runs, 0, 4));
    } catch (const FormatError&) {
    }

    const Header& header = image.header();
    auto set = [&](Space space, uint64_t limit) { m_limits[static_cast<size_t>(space)] = limit; };
    set(Space::SiteCache, static_cast<uint64_t>(instance.part(Area::SiteAnswerIndices).end));
    set(Space::Name, header.end_of_identifiers);
    set(Space::StringCell, instance.string_cells);
    set(Space::KeyCell, m_key_cells.count);
    set(Space::String, image.end_of_strings());
    set(Space::TextOffset, header.section(Section::Text).size);
    set(Space::Character, 0x10000);
    set(Space::RegExp, regexps.count());
    set(Space::GlobalBinding, m_bindings.count);
    set(Space::BuiltinCell, builtins.cell_count());
    set(Space::ErrorKind, error_kinds.size());
    set(Space::RuntimeErrorKind, runtime_error_kinds.size());
    set(Space::Allocation, image.table("allocationRows").count);
    set(Space::ClassLayout, m_layout_indices);
    set(Space::ClassRank, m_classes.count - m_class_groups);
    set(Space::PropertyRun, m_property_runs);
    set(Space::Slot, 0x10000);
    set(Space::Closure, header.end_of_closure_numbers);
    set(Space::Module, image.table("modules").count);
    set(Space::Request, uint64_t { 4 } * image.table("requests").count);
    set(Space::DataOffset, uint64_t { 8 } * image.table("data").count);
    set(Space::StaticsOffset, instance.size_of_statics);
    set(Space::BigInt, m_big_ints.count);
    set(Space::JSType, 0x100);
    set(Space::TypedArrayType, typed_array_types.size());
}

std::optional<uint64_t> Numbers::limit(Space space) const { return m_limits[static_cast<size_t>(space)]; }

bool Numbers::is_valid(Space space, uint64_t number, uint32_t detail) const
{
    // Where the code says "none" with all bits set.
    if ((space == Space::Module || space == Space::StaticsOffset) && number == none)
        return true;
    if (std::optional<uint64_t> limit = this->limit(space); limit && number >= *limit)
        return false;
    switch (space) {
    case Space::Unknown:
        return false;
    case Space::SiteCache: {
        const uint64_t start = static_cast<uint64_t>(m_instance.part(Area::SiteAnswerIndices).start);
        return number >= start && !((number - start) % 2);
    }
    case Space::PackedText:
        return packed_text(number, detail).has_value();
    case Space::TextOffset:
        return detail <= *limit(Space::TextOffset) - number;
    case Space::RegExpFlags:
        return !(number & ~uint64_t { flags_of_regexp | counts_matches });
    case Space::BuiltinCellKey:
        return number >> 24 < kinds_of_builtin_cells;
    case Space::BuiltinID:
    case Space::NativeResult:
    case Space::FunctionID:
    case Space::DefinedMethod:
        return number <= none && (space != Space::DefinedMethod || (number >> 1 & 3) < 3);
    case Space::ClassLayout:
        return is_class(static_cast<uint32_t>(number));
    case Space::Request:
        return !(number % 4);
    case Space::JSValue:
        return !number || !text_of_constant(number).empty() || is_boxed_number(number);
    default:
        return true;
    }
}

uint32_t Numbers::key_of_site(uint32_t site) const
{
    constexpr uint16_t is_wide = 0xffff;
    if (site >= m_instance.site_caches)
        return 0;
    try {
        auto half = [&](uint64_t index) { return m_image.load<uint16_t>(m_image.section_offset(Section::NamesOfSites, index * 2, 2)); };
        uint32_t key = half(site);
        if (key == is_wide)
            key = half(uint64_t { site } + 1) | uint32_t { half(uint64_t { site } + 2) } << 16;
        return key < m_image.header().end_of_identifiers ? key : 0;
    } catch (const FormatError&) {
        return 0;
    }
}

// image/AOTImageText.h: places of short texts, then words in the form of section Strings.
std::optional<std::string> Numbers::string_constant(uint32_t row) const
{
    if (row >= m_instance.string_cells)
        return std::nullopt;
    try {
        uint32_t word = m_image.section_word(Section::StringConstants, row);
        return row < m_image.header().placed_constants ? m_image.text(word >> 7, word & 127, false) : m_image.string_of_word(word);
    } catch (const FormatError&) {
        return std::nullopt;
    }
}

std::optional<uint64_t> Numbers::place_of_string_constant(uint32_t row) const
{
    if (row >= m_instance.string_cells)
        return std::nullopt;
    constexpr uint32_t mask_of_number = (1u << 24) - 1;
    const Header& header = m_image.header();
    const Range& text = header.section(Section::Text);
    // LongStrings: offset and length in one word, or the length 0 and both in the next two.
    auto long_place = [&](uint64_t number) -> uint64_t {
        const uint32_t place = m_image.section_word(Section::LongStrings, number);
        return place & 0xff ? place >> 8 : m_image.section_word(Section::LongStrings, number + 1);
    };
    try {
        const uint32_t word = m_image.section_word(Section::StringConstants, row);
        const uint32_t number = word & mask_of_number;
        uint64_t offset = 0;
        if (row < header.placed_constants) {
            offset = word >> 7;
        } else if (!word || word >> 31) {
            return std::nullopt;
        } else if (word >> 27 & 1) {
            offset = long_place(number);
        } else if (header.string_records()) {
            const uint32_t place = m_image.load<uint32_t>(m_image.section_offset(Section::StringHeaders, uint64_t { number } * 8, 8));
            offset = place & 0xff ? place >> 8 : long_place(place >> 8);
        } else {
            // A WTF::StringImpl: refCount, length, characters, hashAndFlags.
            const uint64_t characters = m_image.load<uint64_t>(m_image.section_offset(Section::StringHeaders, uint64_t { number } * 24, 24) + 8);
            offset = characters - header.address - text.offset;
        }
        return offset < text.size ? std::optional(text.offset + offset) : std::nullopt;
    } catch (const FormatError&) {
        return std::nullopt;
    }
}

// object/AOTProgramTables.h, offsetOfClass(): a bit and a rank for each layout index, then the classes by rank.
bool Numbers::is_class(uint32_t layout_index) const
{
    if (layout_index >= m_layout_indices)
        return false;
    try {
        return m_image.load<uint32_t>(m_image.element(m_classes, layout_index / 32 * 2, 4)) >> layout_index % 32 & 1;
    } catch (const FormatError&) {
        return false;
    }
}

uint32_t Numbers::class_of_rank(uint32_t rank) const
{
    auto word = [&](uint32_t index) { return m_image.load<uint32_t>(m_image.element(m_classes, index, 4)); };
    uint32_t first = 0;
    uint32_t last = m_class_groups / 2;
    while (first < last) {
        uint32_t middle = first + (last - first) / 2;
        if (word(middle * 2 + 1) <= rank)
            first = middle + 1;
        else
            last = middle;
    }
    if (!first)
        return none;
    uint32_t bits = word((first - 1) * 2);
    uint32_t others = rank - word((first - 1) * 2 + 1);
    if (others >= static_cast<uint32_t>(std::popcount(bits)))
        return none;
    while (others--)
        bits &= bits - 1;
    return (first - 1) * 32 + static_cast<uint32_t>(std::countr_zero(bits));
}

std::optional<std::string> Numbers::text(Space space, uint64_t number, uint32_t detail) const
{
    if (!is_valid(space, number, detail))
        return std::nullopt;
    try {
        std::optional<std::string> result = describe(space, number, detail);
        return result && !result->empty() ? result : std::nullopt;
    } catch (const FormatError&) {
        return std::nullopt;
    }
}

std::optional<std::string> Numbers::describe(Space space, uint64_t number, uint32_t detail) const
{
    const uint32_t index = static_cast<uint32_t>(number);
    auto word_of = [&](const Table& table) { return m_image.load<uint32_t>(m_image.element(table, index, 4)); };
    auto quote = [](const std::optional<std::string>& text) { return text ? std::optional(quoted(*text, longest_text)) : std::nullopt; };
    auto with = [](std::string_view word, const std::string& text) { return text.empty() ? text : std::format("{} {}", word, text); };
    auto class_text = [&](uint32_t layout_index) {
        std::string label = m_objects.class_label(layout_index);
        return label == std::format("Class_{}", layout_index) ? label : with("class", label); // no name is known
    };

    switch (space) {
    case Space::SiteCache: {
        uint32_t key = key_of_site((index - static_cast<uint32_t>(m_instance.part(Area::SiteAnswerIndices).start)) / 2);
        return key ? std::optional(shortened(m_image.access(key))) : std::nullopt;
    }
    case Space::Name:
        return index ? std::optional(shortened(m_image.access(index))) : std::nullopt;
    case Space::KeyCell: {
        uint32_t key = word_of(m_key_cells);
        return m_image.key_kind(key) == KeyKind::Text ? quoted(m_image.key(key), longest_text) : printable(m_image.key(key), longest_text);
    }
    case Space::GlobalBinding:
        return printable(m_image.key(word_of(m_bindings) & mask_of_binding), longest_text);
    case Space::StringCell: {
        // A literal use shows as much of the text as IDA can keep, so that a reader need not look it up.
        const std::optional<std::string> text = string_constant(index);
        return text ? std::optional(quoted(*text, 512)) : std::nullopt;
    }
    case Space::String:
        return quote(m_image.string(index));
    case Space::PackedText:
        return quote(packed_text(number, detail));
    case Space::TextOffset:
        return detail ? quote(m_image.text(index, detail, false)) : std::nullopt;
    case Space::Character:
        if (index >= 0xd800 && index < 0xe000)
            return std::format("\"\\u{:04x}\"", index);
        return quote(plain(space, number, detail));
    case Space::RegExp:
        return m_regexps.literal(index);
    case Space::RegExpFlags: {
        std::string flags;
        for (unsigned bit = 0; bit < 8; ++bit) {
            if (index >> bit & 1)
                flags += "dgimsuvy"[bit];
        }
        return with("flags", flags);
    }
    case Space::BuiltinCell:
        return m_builtins.cell(index);
    case Space::BuiltinCellKey:
        return m_builtins.cell_key(index);
    case Space::BuiltinID:
        return m_builtins.name(index);
    case Space::NativeResult: {
        static constexpr std::array<std::string_view, 8> kinds { "undefined", "null", "boolean", "number", "string", "symbol", "bigint", "object" };
        NativeResult result { index };
        std::string text = std::format("result of {}{}", result.constructs() ? "new " : "", m_builtins.name(result.builtin()));
        std::string_view separator = ": ";
        for (unsigned kind = 0; kind < kinds.size(); ++kind) {
            if (result.kinds() >> kind & 1) {
                (text += separator) += kinds[kind];
                separator = " | ";
            }
        }
        return text;
    }
    case Space::ThrowWord:
        return text_of_throw(m_image, index, static_cast<uint32_t>(number >> 32));
    case Space::ErrorKind:
        return std::string(error_kinds[index]);
    case Space::RuntimeErrorKind:
        return std::string(runtime_error_kinds[index]);
    case Space::Allocation: {
        uint32_t shape = m_objects.shape_of_allocation(index);
        return shape != none ? std::optional(with("new", m_objects.label(shape))) : std::nullopt;
    }
    case Space::ClassLayout:
        return class_text(index);
    case Space::ClassRank: {
        uint32_t layout_index = class_of_rank(index);
        return layout_index != none ? std::optional(class_text(layout_index)) : std::nullopt;
    }
    case Space::PropertyRun:
        return index ? std::optional(m_objects.property_run(index)) : std::nullopt;
    case Space::Closure: {
        std::optional<Closure> closure = m_functions.closure(index);
        return closure ? std::optional(with("function", m_functions.label(closure->function))) : std::nullopt;
    }
    case Space::FunctionID:
        return with("function", m_functions.label(index));
    case Space::DefinedMethod: {
        // runtime/AOTOperationData.h: DefinedMethodBits
        static constexpr std::array<std::string_view, 3> kinds { "method", "getter", "setter" };
        return std::format("{}{} #{}", index & 1 ? "static " : "", kinds[index >> 1 & 3], index >> 4);
    }
    case Space::Module:
        return index != none ? std::optional(with("module", m_modules.label(index))) : std::nullopt;
    case Space::Request:
        return m_modules.request(index, m_objects);
    case Space::DataOffset:
        return m_modules.data_literal(index, m_objects);
    case Space::StaticsOffset: {
        std::optional<StaticVariable> variable = m_modules.variable(index);
        return variable ? std::optional(printable(variable->name, longest_text)) : std::nullopt;
    }
    case Space::JSValue:
        return text_of_value(number);
    case Space::BigInt: {
        std::optional<std::string> digits = m_image.string(word_of(m_big_ints));
        return digits ? std::optional(printable(*digits, longest_text) + "n") : std::nullopt;
    }
    case Space::JSType:
        return std::string(name_of_js_type(index));
    case Space::TypedArrayType:
        return index < typed_array_types.size() ? std::optional(std::string(typed_array_types[index])) : std::nullopt;
    // The first three have no text in the image; SharedCode has the names of the runtime table.
    case Space::Unknown:
    case Space::Slot:
    case Space::Type:
    case Space::RuntimeEntry:
    case Space::LinkTimeConstant:
    case Space::NativeBinding:
    case Space::DirectFunction:
        break;
    }
    return std::nullopt;
}

std::optional<std::string> Numbers::name(Space space, uint64_t number, uint32_t detail) const
{
    if (!is_valid(space, number, detail))
        return std::nullopt;
    try {
        std::optional<std::string> text = plain(space, number, detail);
        std::string result = text ? part_of_name(*text) : "";
        if (space == Space::Allocation && result == "new")
            result = "new_object"; // new {}
        return !result.empty() ? std::optional(std::move(result)) : std::nullopt;
    } catch (const FormatError&) {
        return std::nullopt;
    }
}

// Without quotes and without the words that say what it is, which the rest of a name does.
std::optional<std::string> Numbers::plain(Space space, uint64_t number, uint32_t detail) const
{
    const uint32_t index = static_cast<uint32_t>(number);
    auto word_of = [&](const Table& table) { return m_image.load<uint32_t>(m_image.element(table, index, 4)); };

    switch (space) {
    case Space::SiteCache: {
        uint32_t key = key_of_site((index - static_cast<uint32_t>(m_instance.part(Area::SiteAnswerIndices).start)) / 2);
        return key ? std::optional(m_image.key(key)) : std::nullopt;
    }
    case Space::Name:
        return index ? std::optional(m_image.key(index)) : std::nullopt;
    case Space::KeyCell:
        return m_image.key(word_of(m_key_cells));
    case Space::StringCell:
        return string_constant(index);
    case Space::String:
        return m_image.string(index);
    case Space::PackedText:
        return packed_text(number, detail);
    case Space::TextOffset:
        return detail ? std::optional(m_image.text(index, detail, false)) : std::nullopt;
    case Space::Character: {
        std::string text;
        append_utf8(text, index >= 0xd800 && index < 0xe000 ? 0xfffd : index);
        return text;
    }
    case Space::RegExp:
        return std::format("re_{}", index);
    case Space::JSType:
        return std::string(name_of_js_type(index));
    case Space::TypedArrayType:
        return index < typed_array_types.size() ? std::optional(std::string(typed_array_types[index])) : std::nullopt;
    case Space::NativeResult: {
        NativeResult result { index };
        return (result.constructs() ? "new " : "") + m_builtins.name(result.builtin());
    }
    case Space::Module:
        return index != none ? std::optional(m_modules.label(index)) : std::nullopt;
    case Space::JSValue: {
        std::optional<std::string> text = text_of_value(number);
        return text && text->starts_with('-') ? "minus_" + text->substr(1) : text;
    }
    default:
        return describe(space, number, detail);
    }
}

} // namespace bunaot

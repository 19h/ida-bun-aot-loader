#include "operation_data.hpp"

#include "objects.hpp"
#include "slots.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <map>

namespace bunaot {

namespace {

constexpr uint32_t none24 = 0xffffff;

// How a number is written in JavaScript.
std::string number_text(double value)
{
    if (std::isnan(value))
        return "NaN";
    if (std::isinf(value))
        return value > 0 ? "Infinity" : "-Infinity";
    if (value == std::trunc(value) && std::abs(value) < 1e21)
        return std::format("{:.0f}", value);
    std::string text = std::format("{}", value);
    if (size_t exponent = text.find('e'); exponent != std::string::npos && text[exponent + 2] == '0')
        text.erase(exponent + 2, 1);
    return text;
}

} // namespace

OperationData::OperationData(const Image& image, const InstanceLayout& instance, uint32_t module_count)
    : m_image(image)
    , m_size_of_statics(instance.size_of_statics)
    , m_string_cells(instance.string_cells)
    , m_module_count(module_count)
    , m_data(image.table("data"))
    , m_request_words(image.table("requests"))
{
    auto attempt = [&](std::string_view what, auto&& step) {
        try {
            step();
        } catch (const FormatError& error) {
            m_warnings.push_back(std::format("cannot read the {}: {}", what, error.what()));
        }
    };
    attempt("literals", [&] { read_data(); });
    attempt("arguments of runtime operations", [&] { read_requests(); });
}

// ---- Literals (DataNodeHeader, DataWord) --------------------------------------

namespace {

enum class NodeKind : uint8_t { Array, Object, ObjectWithOtherMembers, OtherMembers, ObjectBody, OrdinaryObject };

struct Node {
    uint64_t header;

    uint32_t count() const { return static_cast<uint32_t>(header); }
    unsigned kind_bits() const { return header >> 32 & 7; }
    NodeKind kind() const { return static_cast<NodeKind>(kind_bits()); }
    uint32_t operand() const { return static_cast<uint32_t>(header >> 35); }

    uint64_t words() const
    {
        uint64_t count = this->count();
        switch (kind()) {
        case NodeKind::Array:
            return 2 + count;
        case NodeKind::Object:
            return 1 + count + (count + 3) / 4;
        case NodeKind::ObjectWithOtherMembers:
            return 2 + count + (count + 3) / 4;
        case NodeKind::OtherMembers:
        case NodeKind::OrdinaryObject:
            return 1 + count + (count + 1) / 2;
        case NodeKind::ObjectBody:
            return 1 + count;
        }
        fail("literal of kind {}", kind_bits());
    }
};

} // namespace

void OperationData::read_data()
{
    if (!m_data.count)
        return;
    m_image.element(m_data, m_data.count - 1, 8);
    std::vector<bool> is_node(m_data.count);
    uint64_t next = 1;
    while (next < m_data.count) {
        is_node[next] = true;
        next += Node { m_image.load<uint64_t>(m_image.element(m_data, next, 8)) }.words();
    }
    if (next != m_data.count)
        fail("the last one ends at word {} of {}", next, m_data.count);
    m_is_node = std::move(is_node);
}

// StringConstants: image/AOTImageText.h, ImageStringWord
std::string OperationData::constant(uint32_t number) const
{
    const Header& header = m_image.header();
    if (number >= m_string_cells)
        fail("string constant {} of {}", number, m_string_cells);
    uint32_t bits = m_image.section_word(Section::StringConstants, number);
    if (number < header.placed_constants)
        return m_image.text(bits >> 7, bits & 127, false);
    bool is_coded = bits >> 31 && !(bits >> 29 & 1);
    bool is_identifier = bits >> 26 & 1;
    if (is_coded)
        return m_image.string(header.end_of_identifiers + header.string_words + (bits & none24)).value_or("");
    if (is_identifier)
        return m_image.string(bits & none24).value_or("");
    return m_image.string_of_word(bits).value_or("");
}

std::string OperationData::big_int(uint32_t number) const
{
    uint32_t digits = m_image.load<uint32_t>(m_image.element(m_image.table("bigIntConstants"), number, 4));
    return printable(m_image.string(digits).value_or("?"), 160) + "n";
}

// Writes a literal the way one would write it in JavaScript, as far as there is room for it.
class OperationData::LiteralWriter {
public:
    explicit LiteralWriter(const OperationData& owner, size_t longest = 240)
        : m_owner(owner)
        , m_image(owner.m_image)
        , m_longest(longest)
    {
    }

    std::string take() { return std::move(m_text); }
    void write(std::string_view text) { m_text += text; }

    void write_node(uint32_t word, unsigned depth = 0)
    {
        if (word >= m_owner.m_is_node.size() || !m_owner.m_is_node[word])
            fail("no literal at word {}", word);
        Node node { load(word) };
        bool is_array = node.kind() == NodeKind::Array;
        // Nodes can refer to each other in any order; a loop must end somewhere.
        constexpr unsigned deepest = 4;
        if (depth > deepest) {
            m_text += is_array ? "[...]" : "{...}";
            return;
        }
        m_text += is_array ? '[' : '{';
        write_content(word, node, depth);
        m_text += is_array ? ']' : '}';
    }

    // A value in a literal: runtime/AOTOperationData.h, DataWord.
    void write_word(uint64_t word, unsigned depth)
    {
        constexpr uint64_t not_a_cell = uint64_t { 0xfffe } << 48 | 2;
        constexpr uint64_t offset_of_doubles = uint64_t { 1 } << 49;
        if (!word || word & not_a_cell) {
            if (word >> 49 == 0x7fff)
                m_text += std::to_string(static_cast<int32_t>(word));
            else if (word >> 49)
                m_text += number_text(std::bit_cast<double>(word - offset_of_doubles));
            else
                m_text += word == 2 ? "null"
                    : word == 10    ? "undefined"
                    : word == 6     ? "false"
                    : word == 7     ? "true"
                    : word          ? "?"
                                    : "";
            return;
        }
        const bool wide = m_image.header().format_version >= 9;
        const unsigned shift = wide ? 4 : 3;
        uint32_t number = static_cast<uint32_t>(word >> shift) - 1;
        write_reference(word & ((1u << shift) - 1), number, depth);
    }

    void write_text(std::string_view text)
    {
        constexpr size_t longest_text = 60;
        m_text += quoted(text, longest_text);
    }

private:
    uint64_t load(uint64_t word) const { return m_image.load<uint64_t>(m_image.element(m_owner.m_data, word, 8)); }

    // Writes separators, and says when to stop: with what has been written, or with work that writes nothing.
    bool begin_member(uint32_t index, uint32_t count)
    {
        constexpr uint32_t most_steps = 4096;
        if (index && m_text.back() != '{')
            m_text += ", ";
        if (m_text.size() <= m_longest && ++m_steps <= most_steps)
            return true;
        m_text += std::format("... {} more", count - index);
        return false;
    }

    void write_reference(unsigned tag, uint32_t number, unsigned depth)
    {
        constexpr unsigned string_constant = 0;
        const unsigned big_int = m_image.header().format_version >= 9 ? 8 : 1;
        constexpr unsigned node = 4;
        if (tag == string_constant)
            write_text(m_owner.constant(number));
        else if (tag == big_int)
            m_text += m_owner.big_int(number);
        else if (tag == node)
            write_node(number, depth + 1);
        else
            fail("a literal has a value with tag {}", tag);
    }

    void write_key(uint32_t key)
    {
        std::string text = m_image.key(key);
        KeyKind kind = m_image.key_kind(key);
        if (kind == KeyKind::Text)
            m_text += is_identifier(text) ? text : quoted(text, 60);
        else if (text.starts_with("Symbol"))
            m_text += "[" + printable(text, 60) + "]";
        else
            m_text += printable(text, 60);
        m_text += ": ";
    }

    void write_content(uint32_t word, Node node, unsigned depth)
    {
        const uint32_t count = node.count();
        // Behind the header and what goes with it: values, then the numbers of their keys.
        const uint64_t values = m_image.element(m_owner.m_data, word, 8) + 8;
        const uint64_t keys = values + uint64_t { count } * 8;
        switch (node.kind()) {
        case NodeKind::Array: {
            constexpr unsigned array_with_double = 7;
            bool has_doubles = (node.operand() & 0xff) == array_with_double;
            for (uint32_t index = 0; index < count && begin_member(index, count); ++index) {
                uint64_t value = load(uint64_t { word } + 2 + index);
                if (!has_doubles)
                    write_word(value, depth);
                else if (double number = std::bit_cast<double>(value); !std::isnan(number)) // a hole otherwise
                    m_text += number_text(number);
            }
            break;
        }
        case NodeKind::Object:
        case NodeKind::ObjectWithOtherMembers: {
            Fields fields = fields_of_allocation(node.operand());
            bool is_complete = true;
            for (uint32_t index = 0; index < count && is_complete; ++index) {
                is_complete = begin_member(index, count);
                if (!is_complete)
                    break;
                write_key(field(fields, m_image.load<uint16_t>(keys + uint64_t { index } * 2)).key);
                write_word(load(uint64_t { word } + 1 + index), depth);
            }
            if (node.kind() == NodeKind::ObjectWithOtherMembers && is_complete) {
                uint64_t others = load(word + node.words() - 1);
                const unsigned shift = m_image.header().format_version >= 9 ? 4 : 3;
                uint32_t other = static_cast<uint32_t>(others >> shift) - 1;
                if ((others & ((1u << shift) - 1)) != 4 || other >= m_owner.m_is_node.size() || !m_owner.m_is_node[other]
                    || Node { load(other) }.kind() != NodeKind::OtherMembers)
                    fail("the other members of a literal are missing");
                if (count)
                    m_text += ", ";
                write_content(other, { load(other) }, depth);
            }
            break;
        }
        case NodeKind::OtherMembers:
        case NodeKind::OrdinaryObject:
            for (uint32_t index = 0; index < count && begin_member(index, count); ++index) {
                write_key(m_image.load<uint32_t>(keys + uint64_t { index } * 4));
                write_word(load(uint64_t { word } + 1 + index), depth);
            }
            break;
        case NodeKind::ObjectBody: {
            // The words are the object itself behind the 16 bytes of its header.
            constexpr uint32_t size_of_object_header = 16;
            Fields fields = fields_of_allocation(node.operand());
            for (uint32_t index = 0, written = 0; index < fields.count; ++index) {
                LayoutField next = field(fields, index);
                if (next.is_out_of_line || next.slot.offset() < size_of_object_header)
                    continue;
                uint64_t offset = next.slot.offset() - size_of_object_header;
                if (!size_of_slot(next.slot.representation())
                    || offset + size_of_slot(next.slot.representation()) > uint64_t { count } * 8)
                    fail("a literal has no place for a field at {}", next.slot.offset());
                if (is_absent(values + offset, next.slot.representation()) || !next.key)
                    continue;
                if (!begin_member(written, fields.count - index + written))
                    break;
                ++written;
                write_key(next.key);
                write_slot(values + offset, next.slot.representation(), depth);
            }
            break;
        }
        }
    }

    struct Fields {
        uint64_t first; // place of the records
        uint32_t count;
    };
    struct LayoutField {
        uint32_t key;
        bool is_out_of_line;
        Slot slot;
    };

    // object/AOTLayoutData.h: LayoutData, FieldData
    Fields fields_of_allocation(uint32_t row) const
    {
        uint32_t shape = m_image.number24(m_image.element(m_image.table("allocationRows"), row, 6));
        uint64_t layout = m_image.load<uint32_t>(m_image.element(m_image.table("layouts"), shape, 4));
        uint32_t size_of_layout = m_image.header().format_version < 8 ? 32 : 28;
        uint32_t count = m_image.load<uint16_t>(m_image.section_offset(Section::ProgramTables, layout, size_of_layout) + 16);
        return { m_image.section_offset(Section::ProgramTables, layout + size_of_layout, uint64_t { count } * 12), count };
    }

    LayoutField field(Fields fields, uint32_t index) const
    {
        constexpr uint16_t out_of_line = 2;
        if (index >= fields.count)
            fail("field {} of {} in a literal", index, fields.count);
        uint64_t record = fields.first + uint64_t { index } * 12;
        return { m_image.load<uint32_t>(record) & none24, (m_image.load<uint16_t>(record + 4) & out_of_line) != 0,
            { m_image.load<uint32_t>(record + 8) } };
    }

    // Values that say that there is none: object/AOTSlotRepresentation.h.
    bool is_absent(uint64_t at, uint8_t representation) const
    {
        switch (representation) {
        case slot::JSValue:
        case slot::Cell:
            return !m_image.load<uint64_t>(at);
        case slot::Cell32:
        case slot::OptionalCell32:
        case slot::DeferredClosure:
            return !m_image.load<uint32_t>(at);
        case slot::OptionalInt32:
            return m_image.load<uint32_t>(at) == 0x80000001;
        case slot::OptionalInt64:
            return m_image.load<uint64_t>(at) == uint64_t { 0x4002 } << 48;
        case slot::OptionalDouble:
            return m_image.load<uint64_t>(at) == uint64_t { 0x7ffc } << 48;
        case slot::OptionalBoolean:
            return m_image.load<uint8_t>(at) == 2;
        default:
            return false;
        }
    }

    void write_slot(uint64_t at, uint8_t representation, unsigned depth)
    {
        auto write_optional = [&](uint64_t value, uint64_t undefined, uint64_t null, auto&& text) {
            m_text += value == undefined ? "undefined" : value == null ? "null" : text();
        };
        switch (representation) {
        case slot::JSValue:
        case slot::Cell:
            write_word(m_image.load<uint64_t>(at), depth);
            break;
        case slot::Cell32:
        case slot::OptionalCell32: {
            // NarrowDataWord
            constexpr uint32_t smallest_cell = 0x200000;
            static constexpr std::array<uint8_t, 4> tags { 7, 0, 1, 4 };
            uint32_t word = m_image.load<uint32_t>(at);
            if (word < smallest_cell)
                m_text += word == 2 ? "null" : word == 10 ? "undefined" : "?";
            else
                write_reference(tags[(word - smallest_cell) & 3], (word - smallest_cell) >> 2, depth);
            break;
        }
        case slot::Int32:
            m_text += std::to_string(m_image.load<int32_t>(at));
            break;
        case slot::OptionalInt32:
            write_optional(m_image.load<uint32_t>(at), 0x80000002, 0x80000003,
                [&] { return std::to_string(m_image.load<int32_t>(at)); });
            break;
        case slot::Uint32:
            m_text += std::to_string(m_image.load<uint32_t>(at));
            break;
        case slot::Int64:
        case slot::OptionalInt64:
            write_optional(m_image.load<uint64_t>(at), uint64_t { 0x4000 } << 48, uint64_t { 0x4001 } << 48,
                [&] { return std::to_string(m_image.load<int64_t>(at)); });
            break;
        case slot::Double:
        case slot::OptionalDouble:
            write_optional(m_image.load<uint64_t>(at), uint64_t { 0x7ffa } << 48, uint64_t { 0x7ffb } << 48,
                [&] { return number_text(m_image.load<double>(at)); });
            break;
        case slot::Float:
            m_text += number_text(m_image.load<float>(at));
            break;
        case slot::Boolean:
        case slot::OptionalBoolean: {
            uint8_t value = m_image.load<uint8_t>(at);
            m_text += value == 0 ? "false" : value == 1 ? "true" : value == 10 ? "undefined" : "?";
            break;
        }
        case slot::Uint8:
            m_text += std::to_string(m_image.load<uint8_t>(at));
            break;
        case slot::Int8:
            m_text += std::to_string(m_image.load<int8_t>(at));
            break;
        case slot::Uint16:
            m_text += std::to_string(m_image.load<uint16_t>(at));
            break;
        case slot::Int16:
            m_text += std::to_string(m_image.load<int16_t>(at));
            break;
        case slot::DeferredClosure:
            m_text += "function";
            break;
        }
    }

    const OperationData& m_owner;
    const Image& m_image;
    size_t m_longest;
    uint32_t m_steps { 0 };
    std::string m_text;
};

std::string OperationData::literal(uint32_t offset) const
{
    if (offset % 8 || offset / 8 >= m_is_node.size() || !m_is_node[offset / 8])
        return {};
    try {
        LiteralWriter writer(*this);
        writer.write_node(offset / 8);
        return writer.take();
    } catch (const FormatError&) {
        return {};
    }
}

// runtime/AOTFormatPatterns.h: what a formatter is made with, behind the header. Returns where it ends.
template<typename Found>
uint64_t OperationData::read_pattern(uint64_t pattern, Found&& found) const
{
    constexpr uint32_t longest_name = 256;
    constexpr uint32_t most_options = 64; // ECMA-402 has less than half
    uint64_t at = pattern + m_image.load<uint16_t>(pattern + 6);
    auto text = [&] {
        const uint32_t length = m_image.load<uint16_t>(at);
        if (length > longest_name)
            fail("a name of {} characters", length);
        if (length)
            m_image.load<uint8_t>(at + 1 + length);
        const std::span<const uint8_t> bytes = m_image.bytes().subspan(at + 2, length);
        at += 2 + length;
        return std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    };
    found({ .value = text() });
    if (!m_image.load<uint8_t>(at++))
        return at;
    const uint32_t count = m_image.load<uint8_t>(at++);
    if (count > most_options)
        fail("{} options", count);
    for (uint32_t index = 0; index < count; ++index) {
        PatternOption option { .kind = static_cast<PatternOption::Kind>(m_image.load<uint8_t>(at++)) };
        option.name = text();
        switch (option.kind) {
        case PatternOption::Kind::String:
            option.value = text();
            break;
        case PatternOption::Kind::Boolean:
            option.number = m_image.load<uint8_t>(at++);
            break;
        case PatternOption::Kind::Number:
            option.number = m_image.load<double>(at);
            at += 8;
            break;
        default:
            fail("option of kind {}", static_cast<unsigned>(option.kind));
        }
        found(option);
    }
    return at;
}

// ---- Requests (image/AOTNumbering.h: RequestKind) ----------------------------

// The table does not say of which kind a record is. The kinds follow each other, and the records are such that hardly
// anything passes for one of another kind.
class OperationData::RequestReader {
public:
    explicit RequestReader(const OperationData& owner)
        : m_owner(owner)
        , m_image(owner.m_image)
        , m_count(owner.m_request_words.count)
        , m_classes(owner.m_image.table("classes"))
        , m_work_left(uint64_t { m_count } * 64 + (1 << 16))
    {
        m_image.element(owner.m_request_words, m_count - 1, 4);
        m_kinds = m_image.header().format_version < 8 ? 8 : 10;
        m_classes_end = m_image.program_word(36);
    }

    std::vector<Request> read()
    {
        // From the back: which kinds a record can have so that something fits all the way to the end.
        std::vector<uint16_t> fitting(m_count + 1);
        for (uint32_t at = m_count - 1; at; --at) {
            // Of the weak kinds hardly anything can be checked, so everything else comes first.
            for (uint32_t choice : { ~weak, weak }) {
                for (unsigned kind = 0; kind < m_kinds && !(fitting[at] & ~choice); ++kind) {
                    if (!(choice >> kind & 1))
                        continue;
                    if (uint32_t length = length_of(static_cast<RequestKind>(kind), at);
                        length && can_follow(fitting, at, kind, at + length))
                        fitting[at] |= 1u << kind;
                }
            }
        }
        std::vector<Request> result;
        unsigned kind = 0;
        for (uint32_t at = 1; at < m_count; at += length_of(static_cast<RequestKind>(kind), at)) {
            uint32_t choice = fitting[at] & ~0u << kind;
            if (kind_ends(result, at, kind))
                choice &= ~(1u << kind);
            if (!choice)
                fail("nothing fits at word {} of {}", at, m_count);
            kind = static_cast<unsigned>(std::countr_zero(choice));
            result.push_back({ at, static_cast<RequestKind>(kind) });
        }
        return result;
    }

    uint32_t word(uint64_t at) const { return m_image.load<uint32_t>(m_image.element(m_owner.m_request_words, at, 4)); }

private:
    static constexpr uint32_t weak
        = 1u << static_cast<unsigned>(RequestKind::DirectEval) | 1u << static_cast<unsigned>(RequestKind::ImportChecks);

    bool is_ascending(unsigned kind) const
    {
        return kind == static_cast<unsigned>(RequestKind::NewClass) || kind == static_cast<unsigned>(RequestKind::Data);
    }

    // Records of these kinds are sorted by their first word.
    bool kind_ends(const std::vector<Request>& records, uint32_t at, unsigned kind) const
    {
        return is_ascending(kind) && !records.empty() && records.back().kind == static_cast<RequestKind>(kind)
            && word(at) < word(records.back().word);
    }

    bool can_follow(const std::vector<uint16_t>& fitting, uint32_t at, unsigned kind, uint32_t next) const
    {
        if (next == m_count)
            return true;
        uint32_t later = fitting[next] & ~0u << kind;
        if (is_ascending(kind) && word(next) < word(at))
            later &= ~(1u << kind);
        return later;
    }

    void work(uint32_t amount)
    {
        if (amount > m_work_left)
            fail("the records make no sense");
        m_work_left -= amount;
    }

    // Number of words of a record of this kind; 0 if there can be none here.
    uint32_t length_of(RequestKind kind, uint32_t at)
    {
        const uint32_t left = m_count - at;
        const uint32_t count = word(at);
        auto all = [&](uint32_t first, uint32_t size, auto&& holds) { // for all `count` records of `size` words
            for (uint32_t index = 0; index < count; ++index) {
                work(1);
                if (!holds(at + first + index * size))
                    return false;
            }
            return true;
        };
        auto fits = [&](uint32_t first, uint32_t size) { return count && count <= (left - std::min(first, left)) / size; };
        auto length = [&](uint32_t first, uint32_t size) { return first + count * size; };
        work(1);
        switch (kind) {
        case RequestKind::NewClass:
            return is_class(count) ? 1 : 0;
        case RequestKind::TemplateObject:
            // Both texts are the same unless there is something to unescape.
            return fits(1, 2) && all(1, 2, [&](uint32_t part) {
                uint32_t cooked = word(part);
                uint32_t raw = word(part + 1);
                return raw < m_owner.m_string_cells && cooked <= m_owner.m_string_cells
                    && (cooked == raw + 1 || m_owner.constant(raw).find('\\') != std::string::npos);
            }) ? length(1, 2) : 0;
        case RequestKind::DirectEval: {
            if (left < 4 || count >> 8 || word(at + 1) >= m_owner.m_module_count)
                return 0;
            uint32_t outer = word(at + 2);
            uint32_t bindings = word(at + 3);
            if ((outer != none && (outer % 4 || outer / 4 >= m_count)) || bindings > (left - 4) / 8)
                return 0;
            for (uint32_t index = 0; index < bindings; ++index) {
                work(1);
                if (uint32_t name = word(at + 4 + index * 7);
                    !name || name >= m_image.header().end_of_identifiers || word(at + 4 + bindings * 7 + index) >= bindings)
                    return 0;
            }
            return 4 + bindings * 8;
        }
        case RequestKind::Data:
            return left >= 2 && is_node(count) && (is_literal_cell(word(at + 1)) || word(at + 1) >= none - 1) ? 2 : 0;
        case RequestKind::CollectionData: {
            if (left < 2)
                return 0;
            uint32_t elements = word(at + 1);
            return (count && !elements && is_table(count)) || (!count && is_node(elements)) ? 2 : 0;
        }
        case RequestKind::FormatPattern:
            return length_of_pattern(at);
        case RequestKind::ImportChecks:
            return fits(1, 2) && all(1, 2, [&](uint32_t check) { return word(check) < m_owner.m_size_of_statics; })
                ? length(1, 2)
                : 0;
        case RequestKind::Prefetch:
            return fits(1, 2) && all(1, 2, [&](uint32_t step) {
                // object/AOTPrefetchStep.h: only a field has a name, and that can be hidden.
                uint32_t name = word(step);
                uint32_t bits = word(step + 1);
                bool is_field = (bits & 0xff) == 3;
                return (bits & 0xff) <= 6 && (bits >> 8 & 0xff) < 64
                    && name < (is_field ? m_image.header().end_of_identifiers : 1);
            }) ? length(1, 2) : 0;
        case RequestKind::AccessorsOfLiteral:
        case RequestKind::AccessorsInSlots:
            return fits(1, 2) && all(1, 2, [&](uint32_t accessor) {
                bool has_name = kind == RequestKind::AccessorsOfLiteral;
                return word(accessor + 1) >> 1 < m_image.end_of_closures() - m_image.first_closure()
                    && word(accessor) < (has_name ? m_image.header().end_of_identifiers : 0x10000);
            }) ? length(1, 2) : 0;
        }
        return 0;
    }

    bool is_class(uint32_t index) const
    {
        return index < m_classes_end
            && m_image.load<uint32_t>(m_image.element(m_classes, uint64_t { index } / 32 * 2, 4)) >> index % 32 & 1;
    }
    bool is_node(uint32_t word) const { return word < m_owner.m_is_node.size() && m_owner.m_is_node[word]; }
    bool is_literal_cell(uint32_t offset) const { return offset && offset % 8 == 0 && offset < m_owner.m_size_of_statics; }
    bool is_table(uint32_t offset) const
    {
        // runtime/AOTTableInImage.h
        uint32_t size = m_image.header().section(Section::ProgramTables).size;
        if (offset % 8 || size < 24 || offset > size - 24)
            return false;
        uint64_t table = m_image.section_offset(Section::ProgramTables, offset, 24);
        return !m_image.load<uint64_t>(table) && m_image.load<uint32_t>(table + 8) <= m_image.load<uint32_t>(table + 16);
    }

    // runtime/AOTFormatPatterns.h: FormatPatternHeader
    uint32_t length_of_pattern(uint32_t at)
    {
        constexpr uint32_t size_of_header = 20;
        uint64_t left = uint64_t { m_count - at } * 4;
        if (left < size_of_header)
            return 0;
        uint64_t pattern = m_image.element(m_owner.m_request_words, at, 4);
        uint32_t arguments = m_image.load<uint16_t>(pattern + 6);
        auto byte = [&](unsigned offset) { return m_image.load<uint8_t>(pattern + offset); };
        if (byte(0) > 1 || byte(1) > 1 || byte(2) > 2 || byte(10) > 1 || byte(11) || arguments < size_of_header
            || arguments >= left)
            return 0;
        uint32_t parts = 0;
        uint64_t length = 0;
        try {
            length = round_up(m_owner.read_pattern(pattern, [&](const PatternOption&) { ++parts; }) - pattern, 4);
        } catch (const FormatError&) {
        }
        work(1 + parts);
        return length <= left ? static_cast<uint32_t>(length / 4) : 0;
    }

    const OperationData& m_owner;
    const Image& m_image;
    uint32_t m_count;
    unsigned m_kinds;
    Table m_classes;
    uint32_t m_classes_end;
    uint64_t m_work_left;
};

// new Intl.NumberFormat("en-US", {maximumFractionDigits: 2})
std::string OperationData::format_pattern(uint64_t pattern) const
{
    constexpr size_t longest = 240;
    std::string result;
    uint32_t count = 0;
    read_pattern(pattern, [&](const PatternOption& option) {
        if (result.empty()) {
            result = std::format("new Intl.{}({}", m_image.load<uint8_t>(pattern) ? "NumberFormat" : "DateTimeFormat", quoted(option.value));
            return;
        }
        ++count;
        if (result.size() > longest)
            return;
        result += (count == 1 ? ", {" : ", ") + printable(option.name, 60) + ": ";
        result += option.kind == PatternOption::Kind::String ? quoted(option.value, 60)
            : option.kind == PatternOption::Kind::Number     ? number_text(option.number)
            : option.number                                  ? "true"
                                                             : "false";
    });
    return result + (result.size() > longest ? "..." : "") + (count ? "})" : ")");
}

void OperationData::read_requests()
{
    if (!m_request_words.count)
        return;
    RequestReader reader(*this);
    m_requests = reader.read();
    for (const Request& request : m_requests) {
        if (request.kind != RequestKind::Data)
            continue;
        if (uint32_t cell = reader.word(request.word + 1); cell < none - 1)
            m_literal_cells.try_emplace(cell, request.word * 4);
    }
}

std::string OperationData::request(uint32_t offset, const Objects& objects) const
{
    auto found = std::ranges::lower_bound(m_requests, offset / 4, {}, &Request::word);
    if (offset % 4 || found == m_requests.end() || found->word != offset / 4)
        return {};
    auto word
        = [&](uint64_t index) { return m_image.load<uint32_t>(m_image.element(m_request_words, found->word + index, 4)); };
    constexpr uint32_t most_members = 12;
    constexpr size_t longest = 240;
    try {
        switch (found->kind) {
        case RequestKind::NewClass:
        {
            const std::string label = objects.class_label(word(0));
            return label == std::format("Class_{}", word(0)) ? label : "class " + label; // no name is known
        }
        case RequestKind::TemplateObject: {
            std::string result = "`";
            for (uint32_t part = 0; part < word(0); ++part) {
                if (result.size() > longest)
                    return result + "...`";
                (result += part ? "${}" : "") += printable(constant(word(2 + part * 2)), 80);
            }
            return result + "`";
        }
        case RequestKind::DirectEval: {
            std::string result = "eval that sees";
            for (uint32_t index = 0; index < word(3); ++index) {
                if (index == most_members)
                    return result + std::format(" and {} more", word(3) - index);
                (result += index ? ", " : " ") += printable(m_image.key(word(4 + index * 7)), 60);
            }
            return result + (word(3) ? "" : " no variables");
        }
        case RequestKind::Data:
            return literal(word(0) * 8);
        case RequestKind::CollectionData:
            return word(0) ? collection(word(0)) : literal(word(1) * 8);
        case RequestKind::FormatPattern:
            return format_pattern(m_image.element(m_request_words, found->word, 4));
        case RequestKind::ImportChecks:
            return std::format("{} imports", word(0));
        case RequestKind::Prefetch:
            return prefetch(found->word);
        case RequestKind::AccessorsOfLiteral: {
            std::string result = "{";
            for (uint32_t index = 0; index < word(0); ++index) {
                if (index == most_members)
                    return result + ", ...}";
                result += std::format("{}{} {}", index ? ", " : "", word(2 + index * 2) & 1 ? "get" : "set",
                    printable(m_image.key(word(1 + index * 2)), 60));
            }
            return result + "}";
        }
        case RequestKind::AccessorsInSlots:
            return std::format("{} getters and setters", word(0));
        }
    } catch (const FormatError&) {
    }
    return {};
}

// A Set or Map whose hash table is in the image (runtime/AOTTableInImage.h).
std::string OperationData::collection(uint32_t offset) const
{
    constexpr uint64_t size_of_header = 24;
    constexpr uint32_t largest = 1 << 24;
    uint64_t table = m_image.section_offset(Section::ProgramTables, offset, size_of_header);
    uint32_t count = m_image.load<uint32_t>(table + 8);
    uint32_t capacity = m_image.load<uint32_t>(table + 16);
    uint8_t keys_shift = m_image.load<uint8_t>(table + 21);
    bool is_map = m_image.load<uint8_t>(table + 22);
    if (count > capacity || capacity > largest || keys_shift > 27)
        fail("a table of {} of {} elements", count, capacity);
    uint64_t names = uint64_t { offset } + size_of_header + (uint64_t { 2 } << keys_shift);
    uint64_t keys = m_image.section_offset(Section::ProgramTables, names, uint64_t { capacity } * (is_map ? 16 : 8));
    uint64_t values = keys + uint64_t { capacity } * 8;
    LiteralWriter writer(*this);
    writer.write(is_map ? "new Map([" : "new Set([");
    size_t length = 0;
    for (uint32_t index = 0; index < count; ++index) {
        writer.write(index ? ", " : "");
        if (length > 200) {
            writer.write(std::format("... {} more", count - index));
            break;
        }
        std::string key = m_image.string(m_image.load<uint32_t>(keys + uint64_t { index } * 4)).value_or("");
        length += std::min<size_t>(key.size(), 60) + 4;
        writer.write(is_map ? "[" : "");
        writer.write_text(key);
        if (is_map) {
            writer.write(", ");
            writer.write_word(m_image.load<uint64_t>(values + uint64_t { index } * 8), 2);
            writer.write("]");
            length += 16;
        }
    }
    writer.write("])");
    return writer.take();
}

// What a loop reads of the rows of an array: object/AOTPrefetchStep.h.
std::string OperationData::prefetch(uint32_t first) const
{
    enum Kind : uint8_t { Row, Element, Fields, Field, FirstElement, SecondElement, Storage };
    auto word = [&](uint64_t index) { return m_image.load<uint32_t>(m_image.element(m_request_words, first + index, 4)); };
    std::map<uint8_t, std::string> slots { { 0, "row" } };
    uint8_t parent = 0;
    std::string result = "prefetch";
    constexpr uint32_t most = 12;
    uint32_t written = 0;
    for (uint32_t index = 0; index < word(0); ++index) {
        uint32_t step = word(2 + index * 2);
        uint8_t kind = static_cast<uint8_t>(step);
        uint8_t slot = static_cast<uint8_t>(step >> 16);
        if (kind == Fields)
            parent = static_cast<uint8_t>(step >> 8);
        if (kind < Field)
            continue;
        if (written == most)
            return result + ", ...";
        ++written;
        std::string text = slots[kind == Field ? parent : static_cast<uint8_t>(step >> 8)];
        if (text.empty())
            text = "?";
        uint32_t name = word(1 + index * 2);
        text += kind == Field       ? name ? m_image.access(name) : ".?"
            : kind == FirstElement  ? "[0]"
            : kind == SecondElement ? "[1]"
                                    : "";
        (result += written > 1 ? ", " : " ") += printable(text, 80);
        slots[slot] = std::move(text);
    }
    return result;
}

void OperationData::annotate(Annotations& notes) const
{
    const Table big_ints = m_image.table("bigIntConstants");
    for (uint32_t row = 0; row < big_ints.count; ++row)
        notes.comment(m_image.element(big_ints, row, 4), Topic::Data, big_int(row));

    // Hostile literals can be slow to write, and there can be as many as the table has words.
    uint32_t cells_left = 1 << 20;
    for (uint32_t word = 0; word < m_is_node.size() && cells_left; ++word) {
        if (!m_is_node[word])
            continue;
        --cells_left;
        try {
            LiteralWriter writer(*this);
            writer.write_node(word);
            notes.comment(m_image.element(m_data, word, 8), Topic::Data, writer.take());
        } catch (const FormatError&) {
        }
    }
}

} // namespace bunaot

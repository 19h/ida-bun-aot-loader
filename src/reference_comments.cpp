#include "references.hpp"

#include "abi.hpp"
#include "compared_texts.hpp"
#include "function_walk.hpp"

#include <algorithm>
#include <bit>
#include <cctype>
#include <cstring>
#include <map>
#include <ranges>
#include <unordered_map>

namespace bunaot {

using walk::Action;
using walk::Condition;
using walk::Memory;
using walk::Step;
using walk::Tracker;
using walk::Value;
using Kind = walk::Value::Kind;

namespace {

// A class and all that extend it have shapes with numbers in a row, so that one comparison of the numbers can test for
// all of them (plan/AOTShapeTest.cpp). Shape words are the negative numbers.
class ShapeRanges {
public:
    ShapeRanges(const Objects& objects, uint32_t last_shape)
        : m_objects(objects)
        , m_last_shape(last_shape)
    {
        const std::vector<Class>& classes = objects.classes();
        std::vector<Family> families(classes.size());
        for (size_t index = 0; index < classes.size(); ++index) {
            const uint32_t shape = classes[index].shape;
            families[index].layout = classes[index].index;
            const Class* next = shape ? &classes[index] : nullptr;
            for (unsigned depth = 0; next && depth < deepest; ++depth) {
                Family& family = families[static_cast<size_t>(next - classes.data())];
                family.first = std::min(family.first, shape);
                family.last = std::max(family.last, shape);
                ++family.count;
                next = next->parent != none ? objects.find_class(next->parent) : nullptr;
            }
        }
        std::erase_if(families, [&](const Family& family) {
            return family.count < 2 || count(family.first, family.last) != family.count;
        });
        // The smallest one comes first.
        std::ranges::sort(families, {}, [](const Family& family) { return std::pair(family.count, family.layout); });
        for (const Family& family : families) {
            m_by_first.try_emplace(family.first, family);
            m_by_last.try_emplace(family.last, family);
        }
    }

    struct Test {
        std::string text;         // for the comment
        uint32_t family { none }; // layout index of a class that it asks for with all that extend it, if the shape is another
    };

    // Of a comparison of a shape word with the one of a shape.
    Test describe_test(uint32_t shape, Condition condition) const
    {
        const bool is_up_to = condition == Condition::Below || condition == Condition::NotBelow;
        const bool is_from = condition == Condition::Above || condition == Condition::NotAbove;
        const std::string label = m_objects.label(shape);
        if (!is_up_to && !is_from)
            return { "is " + label };
        const std::map<uint32_t, Family>& families = is_up_to ? m_by_last : m_by_first;
        const auto found = families.find(shape);
        const std::string name = found != families.end() ? m_objects.class_label(found->second.layout) : "";
        if (name.empty())
            return { (is_up_to ? "shape <= " : "shape >= ") + label };
        if (is_up_to ? found->second.first == 1 : found->second.last == m_last_shape)
            return { std::format("is {} or a subclass", name), name == label ? none : found->second.layout };
        // The compiler leaves away the other bound where it knows that no other shape can come. The image does not say so.
        if (name == label)
            return { std::format("shape {} {}, such as its subclasses", is_up_to ? "<=" : ">=", label) };
        return { std::format("shape {} {}, such as {} or a subclass", is_up_to ? "<=" : ">=", label, name),
            found->second.layout };
    }

private:
    static constexpr unsigned deepest = 64;

    struct Family {
        uint32_t layout { none };
        uint32_t first { none }; // shape
        uint32_t last { 0 };
        uint32_t count { 0 };
    };

    uint32_t count(uint32_t first, uint32_t last) const
    {
        const auto shapes = m_objects.layouts() | std::views::transform(&Layout::shape);
        return static_cast<uint32_t>(std::ranges::upper_bound(shapes, last) - std::ranges::lower_bound(shapes, first));
    }

    const Objects& m_objects;
    uint32_t m_last_shape;
    std::map<uint32_t, Family> m_by_first;
    std::map<uint32_t, Family> m_by_last;
};

// What the workers of the second walk share.
struct Sources {
    const Image& image;
    const InstanceLayout& instance;
    const SharedCode& shared;
    const Numbers& numbers;
    const Objects& objects;
    const Constants& constants;
    const RegExps& regexps;
    const Functions& functions;
    const Modules& modules;
    const std::unordered_map<uint32_t, uint32_t>& owners;
    const std::map<uint32_t, std::string>& native_functions;
    const ShapeRanges& shapes;
    uint64_t wrong_spaces;
    bool names_boxed_constants;

    std::optional<int32_t> single_characters {};
    std::optional<int32_t> class_prototypes {};
    std::optional<int32_t> identifiers {};
    std::vector<uint32_t> string_switches {}; // code offsets, ascending
    std::vector<uint64_t> short_texts {};     // for ComparedTexts
    std::vector<uint64_t> places_of_strings {}; // see read_places_of_strings()
    std::unordered_map<uint32_t, std::string> guards {}; // by offset in the statics
    std::unordered_map<uint32_t, uint32_t> closures {};  // by the start of the code; `none` if several enter it
};

// Code asks bytes in the statics whether something has replaced a member of a class since the start (object/
// AOTLayoutData.h: NamedClassGuardData). Classes with the same byte have the same member or inherit it.
std::unordered_map<uint32_t, std::string> read_guards(const Image& image, const Objects& objects)
{
    // ClassData lies in front of the layout, which says how much there is between them.
    constexpr uint32_t size_of_class = 56;
    constexpr uint32_t place_of_lists = 44; // one for the prototype and one for the class itself
    constexpr uint32_t flags = 0x80000001;
    struct Guard {
        uint32_t name;
        uint32_t bit;
    };
    struct Member {
        uint32_t layout;
        uint32_t key;
        bool is_static;
        bool is_shared;
    };
    const uint64_t tables = image.header().section(Section::ProgramTables).offset;
    std::unordered_map<uint32_t, Member> members;
    uint64_t count = 0;
    for (const Class& next : objects.classes()) {
        const uint32_t word = image.load<uint32_t>(next.at);
        const uint32_t in_front = size_of_class + (word >> 28 & 1 ? 4 : 0) + (word >> 29 & 1 ? 16 : 0);
        if (next.at < tables + in_front)
            continue;
        for (const bool is_static : { false, true }) {
            const uint32_t list = image.load<uint32_t>(next.at - in_front + place_of_lists + 4 * is_static);
            if (!list)
                continue;
            const uint32_t size = image.load<uint32_t>(tables + list);
            if ((count += size) * sizeof(Guard) > image.bytes().size())
                fail("there are too many of them");
            for (uint32_t index = 0; index < size; ++index) {
                const Guard guard = image.load<Guard>(tables + list + 4 + uint64_t { index } * sizeof(Guard));
                auto [known, is_new]
                    = members.try_emplace((guard.bit & ~flags) >> 3, Member { next.index, guard.name, is_static, false });
                known->second.is_shared |= !is_new;
                if (known->second.key != guard.name)
                    known->second.key = 0;
            }
        }
    }
    std::unordered_map<uint32_t, std::string> result;
    for (const auto& [offset, member] : members) {
        if (!member.key)
            continue;
        const std::string owner
            = member.is_shared ? "" : (member.is_static ? "static " : "") + objects.class_label(member.layout);
        result.emplace(offset, std::format("{}{} replaced?", owner, image.access(member.key)));
    }
    return result;
}

// Where the text of each string constant is, by row; 0 for one without text in section Text. Most lie at the start of a
// string item, but some are the start of a piece of a longer text: a reference to one that lies inside an item shows that
// item, yet still marks the exact characters that the code names.
std::vector<uint64_t> read_places_of_strings(const Image& image, const Numbers& numbers, uint32_t string_cells)
{
    const size_t rows = std::min<uint64_t>(string_cells, image.header().section(Section::StringConstants).size / 4);
    std::vector<uint64_t> places(rows);
    parallel_for(rows, [&](size_t first, size_t last, unsigned) {
        for (size_t row = first; row < last; ++row) {
            const std::optional<uint64_t> place = numbers.place_of_string_constant(static_cast<uint32_t>(row));
            if (!place || !numbers.string_constant(static_cast<uint32_t>(row)))
                continue;
            places[row] = *place;
        }
    });
    return places;
}

class Annotator final : public CodeVisitor {
public:
    Annotator(const Sources& sources, const CodeFacts& code, Annotations& notes)
        : m_sources(sources)
        , m_facts(code)
        , m_code(sources.image.code())
        , m_first(sources.image.header().code_offset)
        , m_statics(sources.instance.part(Area::Statics).start)
        , m_is_x86(sources.image.is_x86())
        , m_notes(notes)
        , m_texts(sources.image.code(), m_is_x86, sources.short_texts)
    {
    }

    void begin(const Unit& unit)
    {
        m_module = unit.module;
        const auto closure = m_sources.closures.find(unit.code_start);
        m_returns_boxed = closure != m_sources.closures.end();
        m_closure = m_returns_boxed && closure->second != none ? m_sources.functions.closure(closure->second) : std::nullopt;
        m_texts.clear();
        m_tested.clear();
        m_undefined.clear();
        m_integers.clear();
    }

    bool is_string_switch(uint32_t place) const override
    {
        return std::ranges::binary_search(m_sources.string_switches, place);
    }

    void step(const Step& step, Tracker& tracker) override
    {
        find_undefined(step, tracker);
        if (step.action == Action::Constant || step.action == Action::KeepBits || step.action == Action::ToDouble) {
            use_number(step, tracker);
            return;
        }
        if (step.action == Action::Return && m_returns_boxed) {
            if (const Value& result = tracker.in(m_facts.convention.result); result.is(Kind::Number))
                use_value(static_cast<uint64_t>(result.number), result.at);
            return;
        }
        const Memory& memory = step.memory;
        if (!memory.is_used)
            return;
        if (memory.is_place) {
            use_place(step, memory.displacement);
            return;
        }
        if (memory.base == walk::no_register)
            return;
        const Value& base = tracker.in(memory.base);
        if (base.is(Kind::Place) && memory.index == walk::no_register) {
            use_place(step, base.number + memory.displacement);
            return;
        }
        if (const std::optional<int64_t> place = tracker.place_in_instance(memory)) {
            use_instance(step, *place);
            return;
        }
        if (base.is(Kind::InstanceField))
            use_table(step, tracker); // or it is an object that a variable has
        // In functions that are only called directly the register can be a parameter like any other.
        if (m_closure && base.is(Kind::Entry) && base.number == m_facts.convention.callee)
            use_capture(step);
        if (base.is(Kind::Place)) {
            use_jump_table(step, static_cast<uint64_t>(base.number), tracker);
            return;
        }
        if (step.action != Action::Address)
            use_field(step, tracker);
    }

    uint32_t call(const Step& step, uint32_t index, Tracker& tracker) override
    {
        const uint32_t entry = m_sources.shared.entries()[index].code_start;
        m_arguments.clear();
        std::optional<uint32_t> record;
        std::optional<uint32_t> flags;
        for (const auto& [reg, parameter] : m_sources.shared.operands(entry)) {
            if (!can_describe(parameter.space))
                continue;
            if (parameter.space == Space::DirectFunction) {
                add_native_function(step.at, parameter.constant ? parameter.constant : tracker.number_in(reg));
                continue;
            }
            // The name of a thunk has the operands that it sets itself, as far as they are letters and digits.
            if (parameter.constant) {
                if (parameter.space == Space::RegExpFlags)
                    flags = static_cast<uint32_t>(*parameter.constant);
                else if (is_text(parameter.space))
                    add_constant_of_thunk(step.at, parameter, reg);
                continue;
            }
            const Value& value = tracker.in(reg);
            if (!value.is(Kind::Number) && !(value.is(Kind::LowNumber) && parameter.space == Space::Closure))
                continue;
            uint64_t number = static_cast<uint64_t>(value.number);
            if (parameter.space != Space::JSValue)
                m_integers.push_back(value.at);
            switch (parameter.space) {
            case Space::Closure:
                add_closure(step.at, static_cast<uint32_t>(number) & mask_of_closure_number, reg);
                break;
            case Space::JSValue:
                use_value(number, value.at);
                break;
            case Space::RegExp:
                if (m_sources.numbers.is_valid(parameter.space, number))
                    record = static_cast<uint32_t>(number);
                break;
            case Space::RegExpFlags:
                if (m_sources.numbers.is_valid(parameter.space, number))
                    flags = static_cast<uint32_t>(number);
                break;
            default:
                if (std::optional<std::string> text = text_of(parameter.space, number, parameter.detail))
                    m_arguments.push_back({ rank_of(reg),
                        parameter.space == Space::SiteCache || parameter.space == Space::Name, std::move(*text) });
                refer(step.at, parameter.space, number);
            }
        }
        if (record)
            m_arguments.push_back({ 0, false,
                flags ? m_sources.regexps.literal(*record, static_cast<uint16_t>(*flags))
                      : m_sources.regexps.literal(*record) });
        const Effect& effect = m_facts.effects[index];
        if (const std::optional<uint32_t> closure = closure_made_by(effect, tracker))
            add_closure(step.at, *closure, 0);
        if (effect.has_word)
            add_word_behind(step, entry);
        write_arguments(step.at);
        return 0;
    }

    void call_function(const Step&, const Tracker&) override { }

    void compare(const Step& step, const Comparison& comparison, const Step* jump, Tracker& tracker) override
    {
        if (m_facts.identifier_slots && jump
            && (jump->condition == Condition::Equal || jump->condition == Condition::NotEqual)) {
            if (const auto key = tracker.compared_identifier(step); key && *key && *key < m_sources.image.header().end_of_identifiers
                && m_sources.image.key_kind(*key) == KeyKind::Text) {
                comment(step.at, Topic::Data, bunaot::quoted(m_sources.image.key(*key)));
                refer(step.at, Space::Name, *key);
                return;
            }
        }
        if (m_sources.names_boxed_constants) {
            if (const std::optional<uint32_t> value = small_value_tested_by(step, comparison, jump, tracker);
                value && is_boxed_constant(*value)) {
                add_constant(step.at, 1, "JSValue");
                return;
            }
        }
        if (comparison.place) {
            if (comparison.object && comparison.width == 8 && *comparison.place + uint64_t { 8 } <= m_code.size())
                m_texts.add(step, comparison, load_from<uint64_t>(m_code, *comparison.place), jump);
            else
                comment(step.at, Topic::Data, m_sources.constants.describe(*comparison.place).value_or(""));
            refer_constant(step.at, *comparison.place);
            return;
        }
        if (!comparison.constant)
            return;
        const uint64_t constant = *comparison.constant;
        if (comparison.object) {
            if (const std::optional<uint32_t> shape = shape_tested_by(comparison, m_sources.objects)) {
                ShapeRanges::Test test = m_sources.shapes.describe_test(*shape, comparison.condition);
                comment(step.at, Topic::Data, std::move(test.text));
                // The number is that of the last class that extends the other. Its name looks as if code asked for that.
                const Class* family = test.family != none ? m_sources.objects.find_class(test.family) : nullptr;
                if (m_is_x86 && !family)
                    add_constant(step.at, 1, "AOTShape");
                if (const uint64_t place = family ? family->at : place_of_shape(*shape).value_or(0))
                    m_tested.emplace_back(place, step.at);
                return;
            }
            if (test_of_closure(step, comparison, static_cast<uint32_t>(constant)))
                return;
            m_texts.add(step, comparison, constant, jump);
            return;
        }
        const Value& value = tracker.value(comparison.value);
        if (value.is(Kind::Case)) {
            const std::vector<std::string>* cases = cases_of(static_cast<uint32_t>(value.number));
            if (cases && constant < cases->size() && !(*cases)[constant].empty())
                comment(step.at, Topic::Control, "case " + bunaot::quoted((*cases)[constant]));
        } else if (value.is(Kind::Distance) && m_sources.identifiers && value.number == *m_sources.identifiers) {
            const uint32_t size = m_sources.image.header().string_records() ? 8 : 24;
            if (constant && constant % size == 0 && constant / size < m_sources.image.header().end_of_identifiers) {
                const uint32_t key = static_cast<uint32_t>(constant / size);
                if (m_sources.image.key_kind(key) == KeyKind::Text)
                    comment(step.at, Topic::Data, bunaot::quoted(m_sources.image.key(key)));
            }
        }
    }

    void finish() override
    {
        m_texts.find([&](const ComparedTexts::Comparison& first, const std::optional<std::string>& text, bool is_part) {
            if (text)
                comment(first.at, Topic::Data, bunaot::quoted(*text));
            else if (first.place != none)
                comment(first.at, Topic::Data, m_sources.constants.describe(first.place).value_or(""));
            else if (!is_part && is_type(first))
                m_notes.operands.push_back({ m_first + first.at, first.number, OperandKind::Constant, "JSType", 0 });
        });
        // Code asks for the shape of an object again and again. The first time in a function is enough to find it.
        std::ranges::sort(m_tested);
        for (size_t index = 0; index < m_tested.size(); ++index) {
            if (!index || m_tested[index].first != m_tested[index - 1].first)
                refer(m_tested[index].second, m_tested[index].first);
        }
        std::ranges::sort(m_integers);
        for (const uint32_t at : m_undefined) {
            if (m_sources.names_boxed_constants && !std::ranges::binary_search(m_integers, at))
                m_notes.operands.push_back({ m_first + at, 1, OperandKind::Constant, "JSValue", 0 });
        }
    }

private:
    struct Argument {
        uint8_t rank;
        bool is_property;
        std::string text;
        auto operator<=>(const Argument&) const = default;
    };
    bool can_describe(Space space) const { return space != Space::Unknown && !(m_sources.wrong_spaces & bit_of(space)); }

    // Literal uses name the row of StringConstants as well as the text: the row is what the code holds.
    std::optional<std::string> text_of(Space space, uint64_t number, uint32_t detail = 0) const
    {
        std::optional<std::string> text = m_sources.numbers.text(space, number, detail);
        if (text && space == Space::StringCell)
            return std::format("StringConstant[{}] {}", number, *text);
        return text;
    }

    void comment(uint32_t at, Topic topic, std::string text)
    {
        if (!text.empty())
            m_notes.comments.push_back({ m_first + at, topic, std::move(text) });
    }

    // The order in which one writes arguments.
    uint8_t rank_of(uint8_t reg) const
    {
        static constexpr std::array<uint8_t, 16> ranks { 1, 5, 4, 10, 15, 14, 3, 2, 6, 7, 8, 9, 11, 12, 13, 14 };
        // Stubs for ARM64 that take the parts of a text have the first ones behind the registers for arguments.
        constexpr uint8_t first_scratch = 10;
        if (!m_is_x86)
            return static_cast<uint8_t>(reg >= first_scratch ? reg - first_scratch + 1 : reg + 32);
        return reg < ranks.size() ? ranks[reg] : static_cast<uint8_t>(reg + 1);
    }

    std::string name_of_closure(uint32_t closure, uint32_t& code_start) const
    {
        const std::optional<Closure> found = m_sources.functions.closure(closure);
        if (!found)
            return {};
        const uint32_t unit = m_sources.functions.unit_at(found->code_start);
        if (unit == none)
            return {};
        code_start = found->code_start;
        return m_sources.functions.name(unit);
    }

    void add_closure(uint32_t at, uint32_t closure, uint8_t reg)
    {
        uint32_t code_start = none;
        std::string name = name_of_closure(closure, code_start);
        if (name.empty())
            return;
        m_arguments.push_back({ rank_of(reg), false, "function " + name });
        m_notes.references.push_back({ m_first + at, m_first + code_start, ReferenceKind::Data });
    }

    // To the place of what a number stands for, if IDA has an item there.
    void refer(uint32_t at, Space space, uint64_t number)
    {
        const Image& image = m_sources.image;
        const Header& header = image.header();
        std::optional<uint64_t> place;
        const Range& headers = header.section(Section::StringHeaders);
        const uint64_t header_row = header.end_of_string_headers && headers.size
            ? headers.size / header.end_of_string_headers
            : 0;
        auto header_place = [&](uint64_t id) -> std::optional<uint64_t> {
            if (id && id < header.end_of_string_headers && header_row)
                return headers.offset + id * header_row;
            return std::nullopt;
        };
        auto table_place = [&](std::string_view name, uint64_t row, uint64_t row_size) -> std::optional<uint64_t> {
            const Table table = image.table(name);
            if (row < table.count && row * row_size + row_size <= header.section(Section::ProgramTables).size)
                return table.offset + row * row_size;
            return std::nullopt;
        };
        switch (space) {
        case Space::StringCell:
            if (number < m_sources.places_of_strings.size() && m_sources.places_of_strings[number])
                place = m_sources.places_of_strings[number];
            else if (number < header.section(Section::StringConstants).size / 4)
                place = image.section_offset(Section::StringConstants, number * 4, 4);
            break;
        case Space::Name:
            place = header_place(number);
            break;
        case Space::SiteCache: {
            const InstanceLayout::Part& part = m_sources.instance.part(Area::SiteAnswerIndices);
            if (part.start >= 0 && number >= static_cast<uint64_t>(part.start) && number < static_cast<uint64_t>(part.end)) {
                const uint64_t site = (number - static_cast<uint64_t>(part.start)) / 2;
                const Range& names = header.section(Section::NamesOfSites);
                if (site * 2 + 2 <= names.size)
                    place = names.offset + site * 2;
            }
            break;
        }
        case Space::String:
            if (number < header.end_of_identifiers)
                place = header_place(number);
            else {
                const uint64_t index = number - header.end_of_identifiers;
                const Range& strings = header.section(Section::Strings);
                if (index < header.string_words && index * 4 + 4 <= strings.size)
                    place = strings.offset + index * 4;
            }
            break;
        case Space::KeyCell:
            place = table_place("keyCellIdentifiers", number, 4);
            break;
        case Space::GlobalBinding:
            place = table_place("globalBindings", number, 4);
            break;
        case Space::BigInt:
            place = table_place("bigIntConstants", number, 4);
            break;
        case Space::RegExp: {
            const Range& regexps = header.section(Section::RegExps);
            if (number * 32 + 32 <= regexps.size)
                place = regexps.offset + number * 32;
            break;
        }
        case Space::TextOffset: {
            const Range& text = header.section(Section::Text);
            if (number < text.size)
                place = text.offset + number;
            break;
        }
        case Space::Allocation:
            if (number < none)
                place = place_of_shape(m_sources.objects.shape_of_allocation(static_cast<uint32_t>(number)));
            break;
        default:
            break;
        }
        refer(at, place);
    }
    void refer(uint32_t at, std::optional<uint64_t> place)
    {
        if (place)
            m_notes.references.push_back({ m_first + at, *place, ReferenceKind::Data });
    }
    // Of the record of the class or the layout.
    std::optional<uint64_t> place_of_shape(uint32_t shape) const
    {
        const Layout* layout = m_sources.objects.find_layout(shape);
        if (!layout)
            return std::nullopt;
        const Class* made = layout->index != none ? m_sources.objects.find_class(layout->index) : nullptr;
        const uint64_t place = made && made->at ? made->at : layout->at;
        return place ? std::optional(place) : std::nullopt;
    }

    static bool is_text(Space space)
    {
        return bit_of(space)
            & (bit_of(Space::Name) | bit_of(Space::SiteCache) | bit_of(Space::String) | bit_of(Space::StringCell)
                | bit_of(Space::KeyCell) | bit_of(Space::PackedText) | bit_of(Space::TextOffset) | bit_of(Space::Character));
    }
    void add_constant_of_thunk(uint32_t at, const Parameter& parameter, uint8_t reg)
    {
        refer(at, parameter.space, *parameter.constant);
        std::optional<std::string> text = text_of(parameter.space, *parameter.constant, parameter.detail);
        const bool is_plain = !text || std::ranges::all_of(*text, [](unsigned char next) {
            return std::isalnum(next) || std::strchr("_$.\"[] ", next);
        });
        if (!is_plain)
            m_arguments.push_back(
                { rank_of(reg), parameter.space == Space::SiteCache || parameter.space == Space::Name, std::move(*text) });
    }

    // Numbers that are parts of instructions; code for x86-64 has most of them in memory.
    void use_number(const Step& step, const Tracker& tracker)
    {
        uint64_t number = static_cast<uint64_t>(step.value);
        // IDA makes one instruction of a mov and the movk behind it.
        const bool continues = step.action == Action::KeepBits && step.at == m_end_of_constant && step.to == m_constant_in;
        if (!continues)
            m_start_of_constant = step.at;
        m_end_of_constant = step.next;
        m_constant_in = step.to;
        if (step.action == Action::KeepBits) {
            const std::optional<uint64_t> old = step.shift == 48 ? tracker.number_in(step.to) : std::nullopt;
            if (!old)
                return;
            number = (*old & 0xffffffffffff) | (number & 0xffff000000000000);
        } else if (step.action == Action::ToDouble) {
            if (const std::optional<uint64_t> bits
                = step.from != walk::no_register ? tracker.number_in(step.from) : std::nullopt)
                comment(step.at, Topic::Data, text_of_double(std::bit_cast<double>(*bits)));
            return;
        }
        if (is_boxed_integer(number))
            comment(m_start_of_constant, Topic::Data, std::to_string(static_cast<int32_t>(number)));
    }

    // The number of "undefined" that an instruction puts in a register. Nearly all of them are the value: other numbers of
    // its size are hundreds of times less frequent. The rest are integers, which some code uses as such.
    void find_undefined(const Step& step, const Tracker& tracker)
    {
        const Memory& memory = step.memory;
        const bool is_sum = step.action == Action::Address && m_is_x86 && step.width == 4 && !memory.is_place
            && memory.base != walk::no_register && memory.index == walk::no_register
            && memory.displacement == undefined_value && tracker.in(memory.base).is(Kind::Cage);
        const bool is_constant
            = step.action == Action::Constant && !m_is_x86 && step.width == 8 && step.value == undefined_value;
        if (is_sum || is_constant)
            m_undefined.push_back(step.at);

        auto note_integer = [&](uint8_t reg) {
            if (reg != walk::no_register && tracker.in(reg).is(Kind::Number))
                m_integers.push_back(tracker.in(reg).at);
        };
        const bool is_store = step.action == Action::Store && memory.width && memory.width < 8;
        if (is_store || (step.width == 4 && (step.action == Action::Compare || step.action == Action::Subtract)))
            note_integer(step.from);
        if (step.width == 4 && step.action == Action::Compare)
            note_integer(step.to);
        if (memory.index != walk::no_register)
            note_integer(memory.index);
        if (step.action == Action::Address && !memory.is_place)
            note_integer(memory.base);
    }

    void add_native_function(uint32_t at, std::optional<uint64_t> offset)
    {
        if (!offset || *offset > none)
            return;
        const auto known = m_sources.native_functions.find(static_cast<uint32_t>(*offset));
        if (known != m_sources.native_functions.end())
            comment(at, Topic::Call, known->second);
    }

    // A boxed value that is passed on, at the instruction that has it.
    void use_value(uint64_t number, uint32_t at)
    {
        if (!at)
            return;
        if (is_boxed_constant(number))
            add_constant(at, 1, "JSValue");
        else if (is_boxed_integer(number))
            return; // use_number() did it
        else if (std::optional<std::string> text = m_sources.numbers.text(Space::JSValue, number))
            comment(at, Topic::Data, std::move(*text));
    }

    void add_word_behind(const Step& step, uint32_t entry)
    {
        const Parameter parameter = m_sources.shared.word_behind_call(entry);
        uint64_t at = step.next;
        if (m_is_x86) {
            if (at >= m_code.size() || m_code[at] != 0xa9)
                return;
            ++at;
        }
        if (!can_describe(parameter.space) || at + 4 > m_code.size())
            return;
        const uint32_t number = load_from<uint32_t>(m_code, at);
        if (std::optional<std::string> text = text_of(parameter.space, number, parameter.detail))
            m_arguments.push_back({ 20, parameter.space == Space::Name, std::move(*text) });
        if (is_text(parameter.space))
            refer(step.at, parameter.space, number);
    }

    void write_arguments(uint32_t at)
    {
        std::ranges::sort(m_arguments);
        for (const bool is_property : { true, false }) {
            std::string text;
            for (size_t index = 0; index < m_arguments.size(); ++index) {
                Argument& argument = m_arguments[index];
                const bool is_repeated = index && m_arguments[index - 1].text == argument.text;
                if (argument.is_property != is_property || argument.text.empty() || is_repeated)
                    continue;
                (text += text.empty() ? "" : ", ") += argument.text;
            }
            comment(at, is_property ? Topic::Property : Topic::Argument, std::move(text));
        }
    }

    bool is_constant(uint32_t code_offset) const
    {
        const std::vector<Constants::Constant>& constants = m_sources.constants.constants();
        auto found = std::ranges::lower_bound(constants, code_offset, {}, &Constants::Constant::start);
        return found != constants.end() && found->start == code_offset;
    }

    void refer_constant(uint32_t at, uint32_t code_offset)
    {
        if (is_constant(code_offset))
            m_notes.references.push_back({ m_first + at, m_sources.image.place_of_code(code_offset), ReferenceKind::Data });
    }

    void use_place(const Step& step, int64_t place)
    {
        if (place < 0 || place >= static_cast<int64_t>(m_code.size()))
            return;
        const uint32_t offset = static_cast<uint32_t>(place);
        if (step.action == Action::Address) {
            if (const std::optional<uint32_t> record = m_sources.regexps.record_at(offset))
                comment(step.at, Topic::Data, m_sources.regexps.literal(*record));
        } else if (step.action != Action::Compare) {
            if (std::optional<std::string> text = m_sources.constants.describe(offset))
                comment(step.at, Topic::Data, std::move(*text));
            refer_constant(step.at, offset);
        }
    }

    void use_instance(const Step& step, int64_t displacement)
    {
        const std::optional<InstanceLayout::Place> place = m_sources.instance.find(displacement);
        if (!place)
            return;
        std::optional<std::string> text;
        switch (place->part->area) {
        case Area::Statics:
            text = describe_static(static_cast<uint32_t>(displacement - m_statics));
            break;
        case Area::StringCells:
            text = text_of(Space::StringCell, place->index);
            refer(step.at, Space::StringCell, place->index);
            break;
        case Area::BuiltinCells:
            text = m_sources.numbers.text(Space::BuiltinCell, place->index);
            break;
        case Area::GlobalBindings:
            if (place->rest == 0)
                text = m_sources.numbers.text(Space::GlobalBinding, place->index);
            break;
        default:
            break;
        }
        if (text)
            comment(step.at, Topic::Data, std::move(*text));
    }

    std::string describe_static(uint32_t offset) const
    {
        auto with_module = [&](std::string text, uint32_t module) {
            if (module == none || module == m_module)
                return text;
            const std::string label = m_sources.modules.label(module);
            return std::format("{} of {}", text, label.starts_with('#') ? label : m_sources.modules.base_name(module));
        };
        if (const std::optional<StaticVariable> variable = m_sources.modules.variable(offset))
            return with_module(printable(variable->name, 160), variable->module);
        if (const auto guard = m_sources.guards.find(offset); guard != m_sources.guards.end())
            return guard->second;
        // What kind of place it is does not help by itself, only which module it belongs to.
        if (const auto owner = m_sources.owners.find(offset); owner != m_sources.owners.end())
            return owner->second != none && owner->second != m_module ? with_module("variable", owner->second) : "";
        const std::vector<StaticRegion>& regions = m_sources.modules.regions();
        auto region = std::ranges::upper_bound(regions, offset, {}, &StaticRegion::start);
        std::string text = m_sources.modules.describe_static(offset, m_sources.objects);
        return region != regions.begin() && std::prev(region)->what == text ? "" : text;
    }

    void use_table(const Step& step, const Tracker& tracker)
    {
        auto element_of = [&](std::optional<int32_t> table) {
            return CodeFacts::element_loaded_by(step, tracker, table, 8);
        };
        if (const std::optional<uint32_t> closure = m_facts.closure_cell_loaded_by(step, tracker))
            comment_closure(step.at, *closure);
        else if (const std::optional<uint64_t> number = element_of(m_facts.closure_words))
            comment_closure(step.at, static_cast<uint32_t>(std::min<uint64_t>(*number, none)));
        else if (const std::optional<uint64_t> character = element_of(m_sources.single_characters);
            character && *character < 256) {
            if (std::optional<std::string> text = m_sources.numbers.text(Space::Character, *character))
                comment(step.at, Topic::Data, std::move(*text));
        } else if (const std::optional<uint64_t> rank = element_of(m_sources.class_prototypes); rank && *rank < none) {
            const uint32_t layout = m_sources.objects.class_of_rank(static_cast<uint32_t>(*rank));
            if (layout != none)
                comment(step.at, Topic::Data, m_sources.objects.class_label(layout) + ".prototype");
        }
    }

    void comment_closure(uint32_t at, uint32_t closure)
    {
        uint32_t code_start = none;
        std::string name = name_of_closure(closure, code_start);
        if (name.empty())
            return;
        comment(at, Topic::Data, "function " + name);
        m_notes.references.push_back({ m_first + at, m_first + code_start, ReferenceKind::Data });
    }

    // A captured variable is in the function object that is called.
    void use_capture(const Step& step)
    {
        const Memory& memory = step.memory;
        if (step.action == Action::Address || memory.index != walk::no_register || memory.width != 8)
            return;
        const int64_t offset = memory.displacement - (m_closure->is_slim ? 0x10 : 0x28);
        if (offset < 0 || offset % 8 || offset / 8 >= m_closure->captures)
            return;
        if (const std::string name = m_sources.functions.capture_name(m_closure->number, static_cast<uint32_t>(offset / 8));
            !name.empty())
            comment(step.at, Topic::Data, "captured " + name);
    }

    void use_field(const Step& step, Tracker& tracker)
    {
        const Memory& memory = step.memory;
        if (memory.displacement < 0 || !tracker.may_have_shapes())
            return;
        const uint32_t object = tracker.object_of(memory);
        const std::optional<uint32_t> fact = object ? tracker.shape_of(object) : std::nullopt;
        if (!fact)
            return;
        const bool is_out_of_line = *fact & is_extension;
        const uint32_t shape = *fact & ~is_extension;
        const Layout* layout = m_sources.objects.find_layout(shape);
        if (!layout)
            return;
        const uint32_t offset = static_cast<uint32_t>(memory.displacement);
        const Field* field = layout->field_at(offset, is_out_of_line);
        const bool is_link
            = !is_out_of_line && offset && (offset == layout->extension || offset == layout->extra_properties);
        if (!field && !is_link)
            return;
        const std::string_view type = type_of(shape, is_out_of_line);
        if (field && field->key)
            refer(step.at, Space::Name, field->key);
        if (!type.empty() && memory.number != walk::no_register)
            m_notes.operands.push_back({ m_first + step.at, memory.number, OperandKind::Member, type, 0 });
        else if (field && field->key)
            comment(step.at, Topic::Property, m_sources.image.access(field->key));
        if (field && field->representation == boxed_slot && step.action == Action::Store && step.from != walk::no_register
            && tracker.in(step.from).is(Kind::Number))
            use_value(static_cast<uint64_t>(tracker.in(step.from).number), tracker.in(step.from).at);
        if (field && step.is_value_here && is_boxed_constant(static_cast<uint64_t>(step.value))
            && memory.width == size_of_slot(field->representation)) {
            if (field->representation == boxed_slot)
                add_constant(step.at, step.value_number, "JSValue");
            else if (field->representation == slot_of_optional_bool)
                add_constant(step.at, step.value_number, "JSOptBool");
        }
    }

    void add_constant(uint32_t at, uint8_t number, std::string_view type)
    {
        std::vector<Operand>& operands = m_notes.operands;
        if (operands.empty() || operands.back().at != m_first + at || operands.back().number != number)
            operands.push_back({ m_first + at, number, OperandKind::Constant, type, 0 });
    }

    std::string_view type_of(uint32_t shape, bool is_out_of_line)
    {
        auto [known, is_new] = m_type_names.try_emplace(shape << 1 | uint32_t { is_out_of_line });
        if (is_new)
            known->second = m_notes.intern(
                is_out_of_line ? m_sources.objects.extension_type_of(shape) : m_sources.objects.type_of(shape));
        return known->second;
    }

    bool test_of_closure(const Step& step, const Comparison& comparison, uint32_t constant)
    {
        if (comparison.index || comparison.width != 4 || !(constant & is_closure_number))
            return false;
        const uint32_t closure = constant & mask_of_closure_number;
        if (closure >= m_sources.functions.closure_count())
            return false;
        if (comparison.displacement == offset_of_closure_word + 4) {
            if (m_sources.image.section_word(Section::ClosureWords, uint64_t { closure } * 2 + 1) != constant)
                return false;
        } else if (comparison.displacement != offset_of_shape_word || constant & is_shape_with_known_keys)
            return false;
        comment_closure_test(step.at, closure);
        return true;
    }
    void comment_closure_test(uint32_t at, uint32_t closure)
    {
        uint32_t code_start = none;
        std::string name = name_of_closure(closure, code_start);
        if (name.empty())
            return;
        comment(at, Topic::Data, "is function " + name);
        m_notes.references.push_back({ m_first + at, m_first + code_start, ReferenceKind::Data });
    }

    const std::vector<std::string>* cases_of(uint32_t table)
    {
        auto [known, is_new] = m_cases.try_emplace(table);
        if (is_new) {
            try {
                known->second = m_sources.constants.string_switch(table);
            } catch (const FormatError&) {
                // Then it has no texts.
            }
        }
        return known->second ? &*known->second : nullptr;
    }

    // A jump through a table with the number of a case.
    void use_jump_table(const Step& step, uint64_t table, const Tracker& tracker)
    {
        const Memory& memory = step.memory;
        const Value& number = tracker.in(memory.index);
        if (step.action != Action::Load || memory.width != 4 || memory.scale != 4 || memory.displacement
            || !number.is(Kind::Case))
            return;
        const std::vector<std::string>* cases = cases_of(static_cast<uint32_t>(number.number));
        if (!cases || table + cases->size() * uint64_t { 4 } > m_code.size())
            return;
        if (table <= std::numeric_limits<uint32_t>::max())
            refer_constant(step.at, static_cast<uint32_t>(table));
        std::map<uint32_t, std::string> texts;
        for (size_t index = 0; index < cases->size(); ++index) {
            const uint32_t target = static_cast<uint32_t>(table) + load_from<uint32_t>(m_code, table + index * 4);
            if ((*cases)[index].empty() || target >= m_code.size())
                continue;
            std::string& text = texts[target];
            if (text.size() < longest_cases)
                (text += text.empty() ? "case " : ", ") += bunaot::quoted((*cases)[index]);
        }
        for (auto& [target, text] : texts)
            comment(target, Topic::Control, std::move(text));
    }

    bool is_type(const ComparedTexts::Comparison& compared) const
    {
        constexpr uint64_t end_of_types = 0x67; // JSType
        return compared.displacement == offset_of_type && compared.width == 1 && !compared.index
            && compared.constant < end_of_types && m_sources.shared.engine();
    }

    static constexpr size_t longest_cases = 100;

    const Sources& m_sources;
    const CodeFacts& m_facts;
    std::span<const uint8_t> m_code;
    uint64_t m_first; // place of the code in the image
    int64_t m_statics;
    bool m_is_x86;
    Annotations& m_notes;
    uint32_t m_module { none }; // of the function
    std::vector<Argument> m_arguments;
    ComparedTexts m_texts;
    std::optional<Closure> m_closure {}; // that enters the unit at its start, if it is the only one
    bool m_returns_boxed { false };      // since calls of function objects enter it
    uint32_t m_start_of_constant { none }; // that several instructions put in a register, the next of them at the end
    uint32_t m_end_of_constant { none };
    uint8_t m_constant_in { walk::no_register };
    // Record of a class or a layout, and an instruction that tests for it.
    std::vector<std::pair<uint64_t, uint32_t>> m_tested;
    std::vector<uint32_t> m_undefined; // instructions with its number
    std::vector<uint32_t> m_integers;  // instructions whose number is used as one
    std::unordered_map<uint32_t, std::string_view> m_type_names;
    std::unordered_map<uint32_t, std::optional<std::vector<std::string>>> m_cases;
};

// Where the text of the program is known, d.slice(), the property alone says nothing more.
void leave_out_known_properties(std::span<Annotations> results, const Annotations& notes)
{
    std::vector<std::pair<uint64_t, uint32_t>> sources;
    for (size_t index = 0; index < notes.comments.size(); ++index) {
        if (notes.comments[index].topic == Topic::Source)
            sources.emplace_back(notes.comments[index].at, static_cast<uint32_t>(index));
    }
    std::ranges::sort(sources);
    parallel_for(results.size(), [&](size_t first, size_t last, unsigned) {
        for (Annotations& result : results.subspan(first, last - first)) {
            std::erase_if(result.comments, [&](const Comment& comment) {
                if (comment.topic != Topic::Property || !comment.text.starts_with('.'))
                    return false;
                const auto source = std::ranges::lower_bound(sources, comment.at, {}, &std::pair<uint64_t, uint32_t>::first);
                return source != sources.end() && source->first == comment.at
                    && notes.comments[source->second].text.contains(std::string_view(comment.text).substr(1));
            });
        }
    });
}

} // namespace

// The records of the classes only name a base that is a class of the image as well.
void References::describe_bases(Annotations& notes) const
{
    for (const Class& next : m_objects.classes()) {
        if (!next.at || next.parent != none || next.constructor == none
            || !m_image.record_of(next.constructor).kind.is_derived_constructor())
            continue;
        const auto known = m_bases.find(next.index);
        const bool is_known = known != m_bases.end() && !known->second.empty();
        notes.comment(next.at, Topic::Note, "extends " + (is_known ? known->second : "something that is not known"));
    }
}

void References::annotate(const Functions& functions, const Modules& modules, Annotations& notes) const
{
    describe_bases(notes);
    const ShapeRanges shapes(m_objects, m_image.header().last_shape);
    Sources sources { m_image, m_instance, m_shared, m_numbers, m_objects, m_constants, *m_regexps, functions, modules,
        m_owners, m_native_functions, shapes, m_wrong_spaces, m_names_boxed_constants };
    sources.places_of_strings = read_places_of_strings(m_image, m_numbers, m_instance.string_cells);
    sources.single_characters = m_instance.field("singleCharacterStrings");
    sources.class_prototypes = m_instance.field("classPrototypes");
    sources.identifiers = m_instance.field("programIdentifiers");
    if (!sources.identifiers && m_image.header().format_version < 10)
        sources.identifiers = m_instance.field("image.stringRecords");
    for (const Constants::Constant& constant : m_constants.constants()) {
        if (constant.kind == Constants::Kind::StringSwitch)
            sources.string_switches.push_back(constant.start);
    }
    sources.short_texts = read_short_texts(m_image, m_numbers);
    try {
        sources.guards = read_guards(m_image, m_objects);
    } catch (const FormatError&) {
        // Only those comments are missing.
    }

    for (uint32_t number = 0; number < functions.closure_count(); ++number) {
        const std::optional<Closure> closure = functions.closure(number);
        if (closure && !sources.closures.emplace(closure->code_start, number).second)
            sources.closures[closure->code_start] = none;
    }

    const std::vector<Unit>& units = functions.units();
    std::array<Annotations, max_workers> results;
    for_all_units(units, [&](size_t first, size_t last, unsigned worker) {
        Annotator annotator(sources, *m_code, results[worker]);
        FunctionWalk walk(*m_code, m_objects, annotator);
        for (size_t index = first; index < last; ++index) {
            annotator.begin(units[index]);
            walk.walk(units[index].code_start, units[index].code_end);
        }
    });
    leave_out_known_properties(results, notes);
    auto make_room = [&](auto&& list) {
        size_t size = list(notes).size();
        for (Annotations& result : results)
            size += list(result).size();
        list(notes).reserve(size);
    };
    make_room([](Annotations& next) -> auto& { return next.comments; });
    make_room([](Annotations& next) -> auto& { return next.references; });
    make_room([](Annotations& next) -> auto& { return next.operands; });
    for (Annotations& result : results) {
        notes.append(std::move(result));
        result = {};
    }
}

} // namespace bunaot

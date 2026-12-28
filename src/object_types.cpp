#include "objects.hpp"

#include "arm64.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <unordered_map>
#include <unordered_set>

namespace bunaot {

namespace {

constexpr uint32_t shape_word_is_unmarked = 1u << 23;
constexpr size_t longest_key = 100; // in a comment

// Layouts whose objects look alike share a type.
std::string key_of(const Layout& layout)
{
    std::string key;
    auto add = [&](uint32_t number) { key.append(reinterpret_cast<const char*>(&number), sizeof(number)); };
    add(layout.size);
    add(layout.extension);
    add(layout.extension_size);
    add(layout.extra_properties | uint32_t { layout.reference } << 24);
    for (const Field& field : layout.fields) {
        add(field.key);
        add(field.offset | uint32_t { field.representation } << 24);
        add(field.is_out_of_line);
    }
    return key;
}

bool can_have_type(const Layout& layout)
{
    return !layout.fields.empty() && layout.kind != Layout::Kind::Environment && layout.kind != Layout::Kind::Closure;
}

// Puts the members in their order. False if some overlap: such a layout is not from a compiler and does without a type.
bool finish(StructType& type)
{
    std::ranges::sort(type.members, {}, &StructMember::offset);
    uint64_t end = 0;
    for (const StructMember& member : type.members) {
        if (member.offset < end)
            return false;
        const auto known = std::ranges::find(slot_types, member.type, &SlotType::name);
        const unsigned size = known != slot_types.end() ? known->size : member.type == "JSObjectHeader" ? 16 : 8;
        end = uint64_t { member.offset } + size;
    }
    return end <= type.size;
}

} // namespace

std::vector<uint32_t> Objects::count_shape_tests() const
{
    // stubs and functions compare the word at +0Ch of an object, which is minus the shape, with an immediate.
    std::vector<uint32_t> counts(m_image.table("layouts").count);
    const Header& header = m_image.header();
    std::span<const uint8_t> code = m_image.code().first(header.functions_end);
    std::array<std::vector<uint32_t>, max_workers> shapes;
    auto add = [&](uint32_t word, unsigned worker) {
        if (uint32_t shape = 0 - (word | shape_word_is_unmarked); word >> 31 && shape < counts.size())
            shapes[worker].push_back(shape);
    };
    auto finish = [&] {
        for (const std::vector<uint32_t>& part : shapes) {
            for (uint32_t shape : part)
                ++counts[shape];
        }
        return counts;
    };
    if (!m_image.is_x86()) {
        // ldur w1, [x0, #12]; cmn w1, #shape, or cmp with a register that has just got the constant.
        parallel_for(code.size() / 4, [&](size_t first, size_t last, unsigned worker) {
            using arm64::Operation;
            uint8_t loaded = arm64::no_register;
            std::array<std::optional<uint32_t>, 33> constants {};
            for (size_t index = first; index < last; ++index) {
                const arm64::Instruction next = arm64::decode(load_from<uint32_t>(code, index * 4));
                if (next.is_comparison() && next.first == loaded && loaded != arm64::no_register) {
                    if (next.operation == Operation::AddImmediate)
                        add(static_cast<uint32_t>(-next.immediate), worker);
                    else if (next.operation == Operation::Subtract && next.second < constants.size() && constants[next.second])
                        add(*constants[next.second], worker);
                }
                const bool sets_mark = next.first == loaded && next.destination == loaded && next.immediate == shape_word_is_unmarked;
                if (loaded < 32 && next.written >> loaded & 1 && !sets_mark)
                    loaded = arm64::no_register;
                if (next.operation == Operation::Load && next.size == 4 && next.immediate == 12 && !next.is_pair && next.index == arm64::no_register)
                    loaded = next.destination;
                for (uint32_t written = next.written; written; written &= written - 1) {
                    const unsigned number = static_cast<unsigned>(std::countr_zero(written));
                    std::optional<uint32_t>& constant = constants[number];
                    if (next.operation == Operation::MoveConstant)
                        constant = static_cast<uint32_t>(next.immediate);
                    else if (next.operation == Operation::MoveKeep && constant && next.shift < 32)
                        constant = (*constant & ~(0xffffu << next.shift)) | static_cast<uint32_t>(next.immediate);
                    else
                        constant.reset();
                }
            }
        });
        return finish();
    }
    // cmp dword ptr [r+0Ch], imm32, and the same with imm8 for the shapes up to 128
    constexpr size_t size_of_test = 7;
    if (code.size() < size_of_test)
        return counts;
    parallel_for(code.size() - size_of_test + 1, [&](size_t first, size_t last, unsigned worker) {
        for (const uint8_t* next = code.data() + first; next < code.data() + last; ++next) {
            if (next[2] != 0x0c || (next[0] != 0x81 && next[0] != 0x83) || (next[1] & 0xf8) != 0x78 || (next[1] & 7) == 4)
                continue;
            int32_t word = static_cast<int8_t>(next[3]);
            if (next[0] == 0x81)
                std::memcpy(&word, next + 3, sizeof(word));
            add(static_cast<uint32_t>(word), worker);
        }
    });
    return finish();
}

// A few words that tell numbered things apart: "score_title" of {score, title, tags}.
std::string Objects::words_of(std::span<const uint32_t> keys, size_t most) const
{
    constexpr size_t longest = 24;
    std::string result;
    for (const uint32_t key : keys) {
        if (!most || !key || m_image.key_kind(key) != KeyKind::Text)
            continue;
        const std::string text = text_of_key(key);
        if (!is_identifier(text) || text.size() > longest || identifier_from("", text) != text)
            continue;
        (result += result.empty() ? "" : "_") += text;
        --most;
    }
    return result;
}

// By the places of the classes: Duplex, Duplex_812 if there are several, 6760_ext_Error or 6760_setIdle for one that
// has no name. They are compared in the form that they have in C, where several characters become the same.
std::vector<std::string> Objects::identifiers_of_classes() const
{
    std::vector<std::string> result;
    std::unordered_map<std::string, uint32_t> uses;
    for (const Class& next : m_classes) {
        std::string& name = result.emplace_back();
        if (!next.name.empty()) {
            name = identifier_from("", next.name);
            ++uses[name];
            continue;
        }
        const Class* parent = next.parent != none ? find_class(next.parent) : nullptr;
        std::vector<uint32_t> methods;
        for (const ClassMember& member : next.members) {
            if (!member.is_static)
                methods.push_back(member.key);
        }
        const std::string word = parent && !parent->name.empty() ? "ext_" + identifier_from("", parent->name) : words_of(methods, 1);
        name = std::format("{}{}{}", next.index, word.empty() ? "" : "_", word);
    }
    for (size_t place = 0; place < m_classes.size(); ++place) {
        if (auto found = uses.find(result[place]); !m_classes[place].name.empty() && found->second > 1)
            result[place] += std::format("_{}", m_classes[place].index);
    }
    return result;
}

void Objects::make_types()
{
    // An image has tens of thousands of shapes, most of them of one literal that nothing looks at. IDA needs as long for
    // a type as for a hundred comments, so those get one that code asks for often enough.
    constexpr uint32_t least_tests = 4;
    constexpr size_t few_layouts = 4096;

    m_type_of_layout.assign(m_layouts.size(), none);
    m_extension_type_of_layout.assign(m_layouts.size(), none);
    std::vector<uint32_t> tests;
    if (m_layouts.size() > few_layouts)
        tests = count_shape_tests();
    const std::vector<std::string> classes = identifiers_of_classes();
    std::unordered_set<std::string> taken;
    std::unordered_map<std::string, size_t> known; // the first of the layouts that share a type, by their fields
    for (size_t place = 0; place < m_layouts.size(); ++place) {
        const Layout& layout = m_layouts[place];
        const bool is_class = layout.kind == Layout::Kind::Instance;
        if (!can_have_type(layout) || (layout.kind == Layout::Kind::Record && !tests.empty() && tests[layout.shape] < least_tests))
            continue;
        const std::string key = is_class ? "" : key_of(layout);
        if (!is_class && known.contains(key))
            continue;

        std::string name;
        if (const Class* owner = is_class ? find_class(layout.index) : nullptr)
            name = (owner->name.empty() ? "JSObj_Class_" : "JSObj_") + classes[static_cast<size_t>(owner - m_classes.data())];
        else if (is_class)
            name = std::format("JSObj_Class_{}", layout.index);
        else {
            std::vector<uint32_t> keys;
            for (const Field& field : layout.fields)
                keys.push_back(field.is_brand() ? 0 : field.key);
            const std::string words = words_of(keys, 2);
            name = std::format("JSRec_{}{}{}", layout.shape, words.empty() ? "" : "_", words);
        }
        // The extension of the class A must not be the class A_ext.
        while (taken.contains(name) || taken.contains(name + "_ext"))
            name += std::format("_{}", layout.shape);
        if (!make_type(place, name))
            continue;
        taken.insert(name + "_ext");
        taken.insert(std::move(name));
        if (!is_class)
            known.emplace(key, place);
    }
    // Shapes that are too rare for a type of their own use one with the same fields.
    for (size_t place = 0; place < m_layouts.size(); ++place) {
        const Layout& layout = m_layouts[place];
        if (m_type_of_layout[place] != none || layout.kind == Layout::Kind::Instance || !can_have_type(layout))
            continue;
        if (auto other = known.find(key_of(layout)); other != known.end()) {
            m_type_of_layout[place] = m_type_of_layout[other->second];
            m_extension_type_of_layout[place] = m_extension_type_of_layout[other->second];
        }
    }
}

bool Objects::make_type(size_t place, const std::string& name)
{
    const Layout& layout = m_layouts[place];
    StructType type { .name = name, .size = layout.size, .members = {}, .comment = label(layout.shape) };
    StructType extension { .name = name + "_ext", .size = layout.extension_size, .members = {}, .comment = "what does not fit in " + name };
    const std::string reference(layout.extension || layout.extra_properties ? slot_types[layout.reference].name : "");
    type.members.push_back({ "header", "JSObjectHeader", 0 });
    extension.members.push_back({ "cells", "unsigned __int64", 0 });
    if (layout.extension)
        type.members.push_back({ "extension", reference, layout.extension });
    if (layout.extra_properties)
        type.members.push_back({ "extraProperties", reference, layout.extra_properties });
    for (const Field& field : layout.fields) {
        StructMember member { field.name, std::string(slot_types[field.representation].name), field.offset };
        // In C the key "a-b" is a_b, and "10" is _10.
        if (field.key && !field.is_brand() && !is_identifier(text_of_key(field.key)))
            member.comment = printable(name_of_key(field.key), longest_key);
        (field.is_out_of_line ? extension : type).members.push_back(std::move(member));
    }
    if (!finish(type) || (layout.extension && !finish(extension)))
        return false;
    m_type_of_layout[place] = static_cast<uint32_t>(m_types.size());
    m_types.push_back(std::move(type));
    if (layout.extension) {
        m_extension_type_of_layout[place] = static_cast<uint32_t>(m_types.size());
        m_types.push_back(std::move(extension));
    }
    return true;
}

std::vector<std::string> Objects::declarations()
{
    // Values below those of cells are special: AOTSlotRepresentation.h, cell32Markers, uncreatedDeferredClosure and
    // boxedMarkers. The cell of any other JSCell32 is at 8 times the number behind the base of the cage.
    return {
        "enum JSCell32 : unsigned int { JSCell32_Absent = 0, JSCell32_Null = 2, JSCell32_Undefined = 10 };",
        "enum JSClosure32 : unsigned int { JSClosure32_NotMade = 0, JSClosure32_Absent = 1 };",
        "enum JSOptBool : unsigned __int8 { JSOptBool_Absent = 0, JSOptBool_Null = 2, JSOptBool_False = 6, JSOptBool_True = 7, "
        "JSOptBool_Undefined = 10 };",
        "struct JSObjectHeader { JSCell cell; unsigned int orderWord; int shapeWord; };",
    };
}

std::string_view Objects::type_of(uint32_t shape) const
{
    const Layout* layout = find_layout(shape);
    uint32_t number = layout ? m_type_of_layout[layout - m_layouts.data()] : none;
    return number != none ? std::string_view(m_types[number].name) : std::string_view();
}

std::string_view Objects::extension_type_of(uint32_t shape) const
{
    const Layout* layout = find_layout(shape);
    uint32_t number = layout ? m_extension_type_of_layout[layout - m_layouts.data()] : none;
    return number != none ? std::string_view(m_types[number].name) : std::string_view();
}

} // namespace bunaot

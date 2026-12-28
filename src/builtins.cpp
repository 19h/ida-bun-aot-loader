#include "builtins.hpp"

#include <algorithm>

namespace bunaot {

namespace {

struct BuiltinGroup {
    uint16_t holder; // of the members; 0xffff for what has none
    uint16_t members;
};

struct BuiltinList {
    uint32_t format_version;
    std::string_view identities; // of the engine builds that it comes from
    std::span<const BuiltinGroup> groups;
};

#include "aot_builtins.inc"

// builtins/AOTBuiltinTableRealm.h: BuiltinCellKey::Kind
enum CellKind : uint8_t { ObjectCell, GetterCell, SetterCell, ValueCell };

// A list of another build passes the check by chance if there is little to check: the ones here have another kind at
// a fifth of each other's numbers.
constexpr uint32_t keys_that_prove_a_list = 150;

} // namespace

Builtins::Builtins(const Image& image)
    : m_image(image)
    , m_cells(image.table("builtinCells"))
{
    std::string identity;
    for (uint8_t byte : image.header().identity)
        identity += std::format("{:02x}", byte);
    const BuiltinList* list = nullptr;
    const uint32_t version = image.header().format_version;
    for (const BuiltinList& known : builtin_lists) {
        if (known.format_version == version)
            list = &known;
    }
    // Formats 7, 9 and 10 have no list of their own yet. The list of format 8 is tried, and the numbers in the image say
    // whether it still fits.
    if (!list && version > 6) {
        for (const BuiltinList& known : builtin_lists) {
            if (known.format_version == 8)
                list = &known;
        }
    }
    if (!list)
        return;

    for (const BuiltinGroup& group : list->groups) {
        std::string_view members = builtin_members[group.members];
        while (!members.empty()) {
            std::string_view member = members.substr(0, members.find(' '));
            members.remove_prefix(std::min(member.size() + 1, members.size()));
            Entry entry { static_cast<Kind>(member[0] - '0'), {} };
            member.remove_prefix(1);
            // Members of the global object, which is number 0, stand for themselves.
            if (group.holder && group.holder < m_names.size())
                entry.path = m_names[group.holder].path + (member.starts_with('[') ? "" : ".");
            entry.path += member;
            m_names.push_back(std::move(entry));
        }
    }

    bool is_same_build = list->identities.contains(identity);
    if (!fits_image()) {
        m_names.clear();
        m_warnings.push_back(
            "built-in functions stay without names: the image is from an engine that numbers them differently");
    } else if (!is_same_build && m_cells.count < keys_that_prove_a_list) {
        m_names.clear();
        m_warnings.push_back(
            "built-in functions stay without names: the image is from an unknown build of the engine and says too little about them");
    } else if (!is_same_build)
        m_warnings.push_back(std::format(
            "the names of built-in functions are from another build of the engine; all {} numbers in the image fit them",
            m_cells.count));
}

// What the image says about a number: whether it is an accessor, and whether it stands for an object.
bool Builtins::fits_image() const
{
    try {
        for (uint32_t index = 0; index < m_cells.count; ++index) {
            uint32_t key = m_image.load<uint32_t>(m_image.element(m_cells, index, 4));
            uint32_t id = key & 0xffffff;
            if (id >= m_names.size() || key >> 24 > ValueCell)
                return false;
            Kind kind = m_names[id].kind;
            bool is_accessor_cell = key >> 24 == GetterCell || key >> 24 == SetterCell;
            if (is_accessor_cell != (kind == Kind::Accessor) || (key >> 24 == ObjectCell && kind == Kind::DataProperty))
                return false;
        }
        return true;
    } catch (const FormatError&) {
        return false;
    }
}

std::string Builtins::name(uint32_t id) const
{
    return id < m_names.size() ? m_names[id].path : std::format("builtin #{}", id);
}

std::string Builtins::cell(uint32_t index) const
{
    return cell_key(m_image.load<uint32_t>(m_image.element(m_cells, index, 4)));
}

std::string Builtins::cell_key(uint32_t key) const
{
    static constexpr std::string_view prefixes[] { "", "get ", "set ", "value of " };
    unsigned kind = key >> 24;
    return std::format("{}{}", kind < std::size(prefixes) ? prefixes[kind] : "? ", name(key & 0xffffff));
}

} // namespace bunaot

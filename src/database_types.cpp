#include "database_types.hpp"

#include <kernwin.hpp>
#include <nalt.hpp>

#include <algorithm>
#include <iterator>
#include <ranges>
#include <utility>

namespace bunaot {

namespace {

// IDA reads "unix" as 1, like some compilers. In the types of an image it is a name like any other, and one that cannot be
// parsed takes away the types of all functions. The names that C reserves for macros stay.
void remove_macros_with_plain_names()
{
    qstring macros;
    if (get_c_macros(&macros) <= 0)
        return;
    std::string kept;
    for (auto part : std::string_view(macros.c_str(), macros.length()) | std::views::split(';')) {
        if (const std::string_view macro(part.begin(), part.end()); macro.starts_with('_'))
            (kept += macro) += ';';
    }
    set_c_macros(kept.c_str());
}

} // namespace

void DatabaseTypes::declare(const std::vector<std::string>& declarations)
{
    remove_macros_with_plain_names();
    for (const std::string& declaration : declarations) {
        if (int errors = parse_decls(get_idati(), declaration.c_str(), msg, HTI_DCL | HTI_PAKDEF))
            msg("%d errors in the types of the image\n", errors);
    }
    // All functions take one. If something around the instance has an error, then their types are still good without it.
    if (tinfo_t pointer; !pointer.get_named_type(get_idati(), "AOTInstancePointer"))
        parse_decls(get_idati(), "typedef struct AOTInstance *AOTInstancePointer;", msg, HTI_DCL | HTI_PAKDEF);
}

void DatabaseTypes::create(const EnumType& type)
{
    enum_type_data_t data;
    data.set_nbytes(type.size);
    data.reserve(type.values.size());
    for (const Enumerator& value : type.values)
        data.add_constant(value.name.c_str(), value.value);
    tinfo_t result;
    if (!result.create_enum(data) || result.set_named_type(get_idati(), type.name.c_str(), NTF_REPLACE) != TERR_OK)
        msg("Cannot create the type %s\n", type.name.c_str());
}

bool DatabaseTypes::create(const StructType& type)
{
    udt_type_data_t data;
    data.total_size = data.unpadded_size = type.size;
    data.reserve(type.members.size());
    for (const StructMember& member : type.members) {
        udm_t& next = data.push_back();
        next.name = member.name.c_str();
        next.cmt = member.comment.c_str();
        next.type = parse(member.type);
        if (member.count != 1)
            next.type.create_array(next.type, member.count);
        next.offset = uint64 { member.offset } * 8;
        next.size = uint64 { next.type.get_size() } * 8;
    }
    data.set_fixed(true);
    tinfo_t result;
    if (!result.create_udt(data, BTF_STRUCT)
        || result.set_named_type(get_idati(), type.name.c_str(), NTF_REPLACE) != TERR_OK)
        return false;
    if (!type.comment.empty())
        result.set_type_cmt(type.comment.c_str());
    return true;
}

const tinfo_t& DatabaseTypes::parse(const std::string& text)
{
    auto [known, is_new] = m_parsed.try_emplace(text);
    if (is_new && !parse_decl(&known->second, nullptr, get_idati(), (text + " x;").c_str(), PT_SIL))
        msg("Cannot parse the type %s\n", text.c_str());
    return known->second;
}

const tinfo_t& DatabaseTypes::named(std::string_view name)
{
    auto [known, is_new] = m_named.try_emplace(name);
    if (is_new && !known->second.get_named_type(get_idati(), std::string(name).c_str()))
        m_missing.push_back(name);
    return known->second;
}

tid_t DatabaseTypes::id_of(std::string_view name)
{
    auto [known, is_new] = m_ids.try_emplace(name);
    if (is_new)
        known->second = get_named_type_tid(std::string(name).c_str());
    return known->second;
}

const DatabaseTypes::Element& DatabaseTypes::element(std::string_view name)
{
    auto [known, is_new] = m_elements.try_emplace(name);
    Element& result = known->second;
    if (!is_new)
        return result;
    const std::pair<std::string_view, flags64_t> numbers[] {
        { "byte", byte_flag() },
        { "word", word_flag() },
        { "dword", dword_flag() },
        { "qword", qword_flag() },
        { "double", double_flag() },
    };
    auto number = std::ranges::find(numbers, name, [](const auto& entry) { return entry.first; });
    if (number != std::end(numbers)) {
        result.flags = number->second;
        result.size = get_data_elsize(BADADDR, result.flags);
        return result;
    }
    result.type = parse(std::string(name));
    const size_t size = result.type.empty() ? BADSIZE : result.type.get_size();
    result.size = size == BADSIZE ? 0 : size;
    if (result.type.is_udt() && id_of(name) != BADADDR) {
        result.flags = stru_flag();
        result.id = id_of(name);
    }
    return result;
}

} // namespace bunaot

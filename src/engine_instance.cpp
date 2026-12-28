#include "engine_instance.hpp"

#include "abi.hpp"
#include "arm64.hpp"
#include "shared_code_walk.hpp"
#include "x86.hpp"

#include <algorithm>

namespace bunaot {

namespace {

using generated::EngineLayout;
using Member = EngineInstance::Member;

constexpr int64_t end_of_fields = 0x8000;
constexpr std::string_view constants_member = "realm.linkTimeConstants";

struct Access {
    int32_t offset;
    uint32_t width; // 0 if only the start is known
    uint32_t count;
};
// Accesses relative to the instance register, each offset and width once, ascending.
class Accesses {
public:
    explicit Accesses(const Image& image)
        : m_image(image)
        , m_is_x86(image.is_x86())
    {
    }

    void add(uint32_t first, uint32_t last)
    {
        std::span<const uint8_t> code = m_image.code();
        last = static_cast<uint32_t>(std::min<uint64_t>(last, code.size()));
        if (first >= last)
            return;
        auto note = [&](int64_t offset, unsigned width) {
            if (offset >= -EngineInstance::size_of_prefix && offset < end_of_fields)
                m_keys.push_back(static_cast<uint64_t>(offset + EngineInstance::size_of_prefix) << 8 | width);
        };
        if (m_is_x86) {
            for_each_x86(code, first, last, [&](uint32_t, const x86::Instruction& instruction) {
                if (instruction.has_memory() && instruction.base == x86::r13)
                    note(instruction.displacement, x86::width_of_memory(instruction));
            });
        } else {
            for_each_arm64(code, first, last, [&](uint32_t, const arm64::Instruction& instruction) {
                if (instruction.has_memory() && instruction.first == arm64::x26 && instruction.index == arm64::no_register) {
                    note(instruction.immediate, instruction.size);
                    if (instruction.is_pair)
                        note(instruction.immediate + instruction.size, instruction.size);
                }
            });
        }
    }

    const std::vector<Access>& all()
    {
        std::ranges::sort(m_keys);
        m_all.clear();
        for (uint64_t key : m_keys) {
            Access access { static_cast<int32_t>(key >> 8) - EngineInstance::size_of_prefix, static_cast<uint32_t>(key & 0xff), 1 };
            if (!m_all.empty() && m_all.back().offset == access.offset && m_all.back().width == access.width)
                ++m_all.back().count;
            else
                m_all.push_back(access);
        }
        return m_all;
    }

private:
    const Image& m_image;
    bool m_is_x86;
    std::vector<uint64_t> m_keys;
    std::vector<Access> m_all;
};

const EngineInstance::Member* find_member(std::span<const EngineInstance::Member> members, int64_t offset)
{
    auto next = std::ranges::upper_bound(members, offset, {}, &EngineInstance::Member::offset);
    if (next == members.begin())
        return nullptr;
    const EngineInstance::Member& member = *std::prev(next);
    return offset < member.end() ? &member : nullptr;
}

// An access starts at an element. It is not wider than that, or it takes several whole ones.
bool fits(std::span<const EngineInstance::Member> members, const Access& access)
{
    const EngineInstance::Member* member = find_member(members, access.offset);
    if (!member)
        return false;
    if (!member->size)
        return true;
    if ((access.offset - member->offset) % static_cast<int32_t>(member->size))
        return false;
    int64_t at = access.offset;
    const int64_t end = at + access.width;
    while (at < end) {
        member = find_member(members, at);
        if (!member)
            return false;
        if (!member->size)
            return true;
        const int64_t next = at + member->size;
        if (next > end)
            return at == access.offset;
        at = next;
    }
    return true;
}

size_t count_misfits(std::span<const EngineInstance::Member> members, const std::vector<Access>& accesses)
{
    size_t result = 0;
    for (const Access& access : accesses)
        result += fits(members, access) ? 0 : access.count;
    return result;
}

// The members of a layout for a build with another number of constants.
std::vector<EngineInstance::Member> members_with(const EngineLayout& layout, uint32_t constants)
{
    std::vector<EngineInstance::Member> result(layout.members.begin(), layout.members.end());
    const int32_t shift = static_cast<int32_t>(constants * 8) - static_cast<int32_t>(layout.number_of_constants * 8);
    for (EngineInstance::Member& member : result) {
        if (member.path == constants_member)
            member.count = constants;
        else if (member.offset > static_cast<int32_t>(layout.offset_of_constants))
            member.offset += shift;
    }
    return result;
}

} // namespace

EngineInstance::EngineInstance(const Image& image)
{
    const Header& header = image.header();
    Accesses accesses(image);
    try {
        const std::vector<uint32_t> starts = starts_of_shared_code(image);
        for (size_t index = 0; index + 1 < starts.size(); ++index)
            accesses.add(starts[index], starts[index + 1]);
    } catch (const FormatError& error) {
        m_warnings.push_back(std::format("cannot look for the members of the instance: {}", error.what()));
        return;
    }
    const std::vector<Access>& all = accesses.all();
    if (all.empty())
        return;

    uint64_t loads_of_table = 0;
    for (const Access& access : all)
        loads_of_table += access.offset == 0 ? access.count : 0;

    auto try_layout = [&](const EngineLayout& layout) {
        uint32_t constants = layout.number_of_constants;
        if (!layout.is_hardened) {
            // The code asks behind many calls of the runtime whether a poll is due, and that word is the last one that
            // it uses. Its place gives the number of constants. In hardened builds padding takes up a change of it.
            if (uint64_t { all.back().count } * 16 < loads_of_table)
                return false;
            const auto poll = std::ranges::find(layout.members, std::string_view("pollIsDue"), &Member::path);
            const int64_t change = int64_t { all.back().offset } - poll->offset;
            if (change % 8 || int64_t { constants } * 8 + change < 8)
                return false;
            constants = static_cast<uint32_t>(constants + change / 8);
        }
        std::vector<Member> members = members_with(layout, constants);
        if (count_misfits(members, all))
            return false;
        // Little code can fit several numbers. Then only one that an engine is known to have is good enough.
        const bool is_known = std::ranges::any_of(generated::constant_lists, [&](const generated::ConstantList& list) {
            return list.format_version == layout.format_version && list.names.size() == constants;
        });
        auto fits_with = [&](uint32_t others) { return !count_misfits(members_with(layout, others), all); };
        if (!is_known && (fits_with(constants - 1) || fits_with(constants + 1)))
            return false;
        m_layout = &layout;
        m_constants = constants;
        m_size = layout.size + (constants - layout.number_of_constants) * 8;
        m_members = std::move(members);
        return true;
    };
    auto matches_version = [&](uint32_t version) {
        return version == header.format_version || (header.format_version == 9 && version == 8);
    };
    for (bool same_version : { true, false }) {
        for (const EngineLayout& layout : generated::layouts) {
            const bool is_candidate = layout.architecture == header.architecture && matches_version(layout.format_version) == same_version;
            if (is_candidate && try_layout(layout))
                return;
        }
    }
    m_warnings.emplace_back("the instance is that of an engine that this loader does not know, so its members have no names; "
                            "regenerate src/aot_abi.inc");
}

const EngineInstance::Member* EngineInstance::find(int64_t offset) const { return find_member(m_members, offset); }

std::optional<int32_t> EngineInstance::offset_of(std::string_view path) const
{
    auto found = std::ranges::find(m_members, path, &Member::path);
    return found != m_members.end() ? std::optional(found->offset) : std::nullopt;
}

std::span<const std::string_view> EngineInstance::names_of_constants() const
{
    for (const generated::ConstantList& list : generated::constant_lists) {
        if (m_layout && list.format_version == m_layout->format_version && list.names.size() == m_constants)
            return list.names;
    }
    return {};
}

} // namespace bunaot

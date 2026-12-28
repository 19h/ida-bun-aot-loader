// The instance as one build of the engine lays it out: members with their offsets from the instance register (r13,
// x26), the ones below it included (runtime/AOTInstance.h: InstancePrefix, Instance).
//
// An image does not state them, and builds of one format version differ. So a known layout is only taken if all
// accesses of the shared code fit its members.
#pragma once

#include "aot_image.hpp"

namespace bunaot {

namespace generated {
struct EngineLayout;
}

class EngineInstance {
public:
    static constexpr int32_t size_of_prefix = 0xe0; // of what is below the register

    explicit EngineInstance(const Image&);

    struct Member {
        int32_t offset;
        uint32_t size;  // of an element; 0 for storage of which only the length is known
        uint32_t count; // of elements, or of bytes if `size` is 0
        std::string_view path; // image.regExps; without a dot for what is not in a part of the instance

        int32_t end() const { return offset + static_cast<int32_t>(size ? size * count : count); }
    };

    // Without a layout that fits, there are only the members below the instance, or none.
    bool is_known() const { return m_layout; }
    // Ascending.
    const std::vector<Member>& members() const { return m_members; }
    // The one that contains an offset; nullptr for gaps and what is elsewhere.
    const Member* find(int64_t offset) const;
    std::optional<int32_t> offset_of(std::string_view path) const;

    // Of the instance itself, without what is below it.
    uint32_t size() const { return m_size; }
    // How many there are, which is what most builds differ in, and their names if the list is known.
    uint32_t link_time_constants() const { return m_constants; }
    std::span<const std::string_view> names_of_constants() const;
    const generated::EngineLayout* layout() const { return m_layout; }

    const std::vector<std::string>& warnings() const { return m_warnings; }

private:
    const generated::EngineLayout* m_layout { nullptr };
    std::vector<Member> m_members;
    uint32_t m_size { 0 };
    uint32_t m_constants { 0 };
    std::vector<std::string> m_warnings;
};

} // namespace bunaot

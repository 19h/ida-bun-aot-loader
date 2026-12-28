// The memory around the instance register (r13, x26): runtime/AOTInstanceLayout.h.
#pragma once

#include "engine_instance.hpp"

#include <map>

namespace bunaot {

enum class Area : uint8_t {
    Cards, Statics, PollPage, PrototypeChainFilters, MissesOfPlaces, SiteAnswers, KeyedValuePlaces, PlacesForStores,
    AcceptedKinds, PrototypeSlotHeaders, CopiesWithoutFrame, Prefix, Fields, BuiltinCells, BuiltinValues, StringCells,
    GlobalBindings, MethodTable, SiteCaches, SiteAnswerIndices,
};

// Offsets from the instance register follow from five sizes that the image states. Fields of the instance itself
// are at offsets of the engine build.
class InstanceLayout {
public:
    InstanceLayout(const Image&, const EngineInstance&);

    struct Part {
        Area area;
        std::string_view name;
        int64_t start;
        int64_t end;
        uint32_t element; // size of one
    };
    // Ascending, without overlaps.
    const std::vector<Part>& parts() const { return m_parts; }
    const Part& part(Area) const;

    struct Place {
        const Part* part;
        uint32_t index; // of the element
        uint32_t rest;  // offset in it
    };
    std::optional<Place> find(int64_t displacement) const;

    // Offset of a member of the instance, such as "functionTables.closureWords" or only "closureWords"; nothing if it is
    // not known for this image. For an engine that is not known, SharedCode finds some of them.
    std::optional<int32_t> field(std::string_view name) const;
    void set_field(std::string_view name, int32_t offset) { m_fields[std::string(name)] = offset; }
    bool has_fields() const { return !m_fields.empty(); }

    // What the sources of the engine say about the members that code refers to most. Builds of one format version differ in
    // the number of linkTimeConstants, which moves all members behind them.
    struct KnownField {
        std::string_view name;
        std::array<uint16_t, 3> offsets; // in versions 6 and 7, 8 and 9, and 10; 0 if absent

        int32_t offset(uint32_t format_version) const
        {
            return offsets[format_version >= 10 ? 2 : format_version >= 8 ? 1 : 0];
        }
        bool is_behind_constants() const { return offsets[0] > 0x1d50; }
    };
    static std::span<const KnownField> known_fields();

    uint32_t size_of_statics { 0 };
    uint32_t string_cells { 0 };
    uint32_t global_bindings { 0 };
    uint32_t site_caches { 0 };
    uint32_t size_of_method_table { 0 };

    const std::vector<std::string>& warnings() const { return m_warnings; }

private:
    void place_parts(bool is_x86);

    std::vector<Part> m_parts;
    std::map<std::string, int32_t, std::less<>> m_fields;
    std::vector<std::string> m_warnings;
};

} // namespace bunaot

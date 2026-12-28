// Places in the source and the text of expressions there (image/AOTCallSiteTable.cpp).
#pragma once

#include "aot_image.hpp"
#include "prefix_code.hpp"
#include "side_table_reader.hpp"

namespace bunaot {

struct SourcePosition {
    uint32_t line;
    uint32_t column;
    uint32_t module; // `none` if the code is not from a file

    bool operator==(const SourcePosition&) const = default;
};

// Section Positions of an image that was not obfuscated.
class PositionReader {
public:
    PositionReader(const Image&, uint32_t unit_count);

    // Of the start of a unit.
    SourcePosition of_unit(uint32_t unit) const;
    // Of all sites of a unit, by their numbers.
    std::vector<SourcePosition> of_sites(uint32_t unit, const SideTable&) const;
    // The end of the entry of a unit, for checks.

private:
    struct Entry;
    Entry find(uint32_t unit) const;

    std::span<const uint8_t> m_section;
    PrefixCodes m_codes;
    uint32_t m_count { 0 };
};

// The text of expressions that error messages quote, by their positions (object/AOTFunctionData.h, QuotedSourceGroupData).
// Images that were not obfuscated have it, unless it was left out.
class QuotedSources {
public:
    explicit QuotedSources(const Image&);

    // UTF-8; empty if there is none for this position.
    std::string_view find(const SourcePosition&) const;
    // Reads all. Throws if any of it does not fit; find() does not throw if this did not.
    void check() const;

private:
    // QuotedSourceGroupData
    struct Group {
        uint32_t module;
        uint32_t line;
        uint32_t column;
        uint32_t rows; // offset of its first row
    };
    Group group(uint32_t index) const;
    // Calls found(line, column, text) for the rows of a group until it returns true.
    template<typename Found> void walk(uint32_t index, Found&&) const;

    const Image& m_image;
    Table m_groups;
    Table m_rows;
    Table m_text;
};

} // namespace bunaot

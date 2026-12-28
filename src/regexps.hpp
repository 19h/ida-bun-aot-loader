// Compiled regular expressions (runtime/AOTRegExpRecord.h).
#pragma once

#include "annotations.hpp"
#include "aot_image.hpp"

namespace bunaot {

struct RegExpRoutine;

class RegExps {
public:
    explicit RegExps(const Image&);

    uint32_t count() const;
    // /text/gi, with the flags of the record or those of one place that uses it.
    std::string literal(uint32_t record) const;
    std::string literal(uint32_t record, uint16_t flags) const;
    // Of the code that starts at a code offset. Functions refer to the matchers by address.
    std::optional<uint32_t> record_at(uint32_t code_offset) const;

    void add_code(std::vector<CodeItem>&) const;
    void annotate(Annotations&) const;

    enum class Kind : uint8_t {
        Shared,  // called by the code of regular expressions
        For8Bit, // matches strings of Latin-1 characters
        For16Bit,
        Matcher, // called by functions, for a test in place
        Failure, // stands for all code that there is not
    };
    // They follow each other in the image in this order of kinds.
    struct Unit {
        uint32_t start; // code offsets
        uint32_t end;
        uint32_t record; // the first of those with the same code; `none` for Shared and Failure
        Kind kind;
    };
    const std::vector<Unit>& units() const { return m_units; }

    const std::vector<std::string>& warnings() const { return m_warnings; }

private:
    struct Table {
        uint32_t start; // code offset
        uint32_t size;
    };

    // Behind the code, for tests of characters. Several can be at one place, with different bits.
    struct TableOfClass {
        uint32_t start { 0 }; // code offset
        uint32_t size { 0 };  // at least; 0 if there is nothing to say about the table itself
        std::string_view kind {};
        std::string text {};
        uint8_t bits { 0 };
    };

    void find_units();
    void find_ends_and_tables();
    void annotate_details(Annotations&) const;
    void annotate_code(std::vector<TableOfClass>&, Annotations&) const;
    void annotate_tables(const std::vector<TableOfClass>&, Annotations&) const;
    TableOfClass table_of_bits(uint32_t start, uint8_t bits, uint32_t end) const;
    TableOfClass table_for(const RegExpRoutine&, uint32_t start, uint32_t end) const;
    uint64_t row(uint32_t record) const;

    const Image& m_image;
    std::vector<Unit> m_units; // ascending
    std::vector<Table> m_tables; // what the code refers to behind itself, ascending
    std::vector<std::pair<uint32_t, uint32_t>> m_records_of_code; // code offset and record, sorted
    std::vector<std::string> m_warnings;
};

} // namespace bunaot

// Reader for the images that `bun build --compile --aot` embeds ("BUNAOT01"): header, sections, strings and the
// tables that everything else in here builds on.
//
// Nothing in here depends on IDA. Offsets are relative to the start of the image unless they are named `code_*`,
// which count from Header::code_offset. All reads are checked and throw FormatError.
//
// The layout follows Source/JavaScriptCore/aot in oven-sh/WebKit, mostly
// image/AOTImageFormat.h, image/AOTImageText.h and object/AOTProgramTables.h.
#pragma once

#include "support.hpp"

#include <array>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace bunaot {

enum class Section : unsigned {
    Functions, FunctionStarts, CodeGranules, InnerEntries, Frames, FrameMaps, ClosureWords, Positions, FaultSites,
    SideTables, SharedCodeCopies, Strings, LongStrings, Text, Identifiers, StringConstants, NamesOfSites,
    StringHeaders, RegExps, RegExpHashes, RegExpDetails, WebAssemblyDirectory, ProgramTables, StubAddresses,
    StubReturnSites, MethodTable, SlotHandlers, InlinedStrings,
};
inline constexpr size_t section_count = 28;
extern const std::array<std::string_view, section_count> section_names;

enum class Architecture : uint8_t { ARM64 = 0, X86_64 = 1 };

struct Range {
    uint32_t offset;
    uint32_t size;
};

struct Header {
    // Holds the fixed part and the bits of up to 4096 runtime entries.
    static constexpr size_t max_size = 1024;

    // Offsets in the image that something else needs than the reader.
    static constexpr uint64_t offset_of_address = 56;
    static constexpr uint64_t offset_of_entries_used = 388;

    uint64_t stamp;
    std::array<uint8_t, 16> identity;
    uint64_t size;
    uint64_t code_offset;
    uint64_t code_size;
    uint64_t address; // that the image is linked at; 0 if relocated when loaded or unused (format 10)
    uint64_t executable_size;
    uint32_t format_version;
    Architecture architecture;
    bool position_independent;
    uint32_t size_of_code_of_start { 0 };
    uint64_t target_features { 0 };
    bool validates { false };
    bool omits_function_source { false };
    uint8_t reference_width { 0 };
    uint8_t admitted_code { 0 };
    uint8_t image_form { 0 };
    bool verifies_fast_path_answers { false };
    double size_class_progression { 0 };
    uint32_t marked_block_cage_shift { 0 };
    uint32_t code_granule_shift { 0 };
    uint32_t max_regexp_output_size { 0 };
    std::array<Range, section_count> sections;
    uint32_t function_count;
    uint32_t functions_end;
    uint32_t shared_code_size;
    Range wasm_code;
    Range ffi_code;
    uint32_t regexp_code_offset;
    Range constants;
    uint32_t flags;
    uint32_t entries_used_words;
    uint32_t stubs_found_by_key;
    uint32_t last_shape;
    uint32_t end_of_closure_numbers;
    uint32_t end_of_identifiers;
    uint32_t end_of_string_headers;
    uint32_t string_words;
    uint32_t coded_texts;
    uint32_t placed_constants;

    const Range& section(Section id) const { return sections[static_cast<unsigned>(id)]; }
    bool is_obfuscated() const { return flags & 1; }
    bool uses_wide_references() const { return reference_width == 1; }
    // StringHeaders rows are ImageStringRecord (8 bytes) instead of a WTF::StringImpl.
    bool string_records() const { return position_independent || format_version >= 10; }
    // Absolute ImageStringHeader rows of format 9 keep hashAndFlags first and length at +16.
    bool reordered_string_headers() const { return !string_records() && format_version >= 9; }
};

struct Region {
    std::string name;
    uint64_t start;
    uint64_t end;
    bool is_code;
};

// One of the arrays in section ProgramTables. All but one lie in it, that one among the constants behind the code.
struct Table {
    uint64_t offset; // in the image
    uint32_t count;  // of elements
    std::string_view name;
};

struct TextRange {
    uint64_t offset;
    uint32_t size; // in bytes
    bool is_16bit;
};

// One row of section StringConstants, as code refers to it: a literal, or the hash of one.
struct StringConstant {
    std::string value;     // UTF-8
    std::string_view storage; // header, placed, coded or long
    uint64_t word_offset;  // of the row, in the image
    std::optional<TextRange> range; // absent for compressed text
};

// One row of section StringHeaders.
struct StringHeaderInfo {
    std::string value;     // UTF-8; empty for a header without text
    uint32_t flags;        // WTF::StringImpl or ImageString flags, as they are in the image
    bool is_16bit;
    bool is_atom;
    bool is_symbol;
    std::optional<TextRange> range; // absent for an empty or compressed text
};

// What a property key is (ir PropertyKeyKind, image/AOTImageText.h).
enum class KeyKind : uint8_t { Text, EnginePrivateName, PrivateName, WellKnownSymbol, CreatedSymbol, ModulePrivateName, RegisteredSymbol };

// object/AOTFunctionData.h: FunctionKindData
struct FunctionKind {
    uint16_t bits;

    bool is_slim() const { return bits >> 3 & 1; }
    bool is_async() const { return bits >> 4 & 1; }
    bool is_generator() const { return bits >> 5 & 1; }
    bool takes_new_target() const { return bits >> 6 & 1; }
    bool is_commonjs_module() const { return bits >> 7 & 1; }
    bool is_in_runtime_module() const { return bits >> 8 & 1; }
    bool is_getter() const { return (bits >> 9 & 3) == 1; }
    bool is_setter() const { return (bits >> 9 & 3) == 2; }
    bool is_constructor() const { return bits >> 11 & 1; }
    bool is_arrow() const { return (bits >> 12 & 3) == 1; }
    bool is_method() const { return (bits >> 12 & 3) == 2; }
    bool is_derived_constructor() const { return bits >> 14 & 1; }

    std::string describe() const;
};

// object/AOTFunctionData.h: FunctionTraceData
struct FunctionTrace {
    uint16_t bits;

    unsigned visibility() const { return bits & 3; } // 0 visible, 1 only on top, 2 hidden
    bool is_module_code() const { return (bits >> 4 & 3) == 3; }
};

struct FunctionRecord {
    FunctionKind kind;
    FunctionTrace trace;
};

// Texts in the coding of image/AOTCodedTexts.cpp. Each one needs those in front of it in its group, so all are read at once.
class CodedTexts {
public:
    CodedTexts() = default;
    CodedTexts(std::span<const uint8_t> codes, uint32_t count);

    // Without those that would have no place in the section.
    uint32_t count() const { return static_cast<uint32_t>(m_ends.size()); }
    std::string text(uint32_t number) const;

private:
    std::string m_characters;
    std::vector<uint32_t> m_ends;   // in m_characters
    std::vector<bool> m_is_missing; // those that cannot be read
};

class Image {
public:
    // `bytes` starts at the image and may be cut off; `available` is what the file holds from there on.
    static std::expected<Header, std::string> read_header(std::span<const uint8_t> bytes, uint64_t available);

    // `bytes` starts at the image and holds all of it.
    static std::expected<Image, std::string> create(std::vector<uint8_t> bytes);

    const Header& header() const { return m_header; }
    bool is_x86() const { return m_header.architecture == Architecture::X86_64; }

    std::span<const uint8_t> bytes() const { return m_bytes; }
    std::span<const uint8_t> code() const { return bytes().subspan(m_header.code_offset, m_header.code_size); }
    std::span<const uint8_t> section(Section) const;
    // From an offset in the code to one in the image.
    uint64_t place_of_code(uint64_t code_offset) const { return m_header.code_offset + code_offset; }

    template<typename T> T load(uint64_t offset) const { return load_from<T>(m_bytes, offset); }
    uint32_t number24(uint64_t offset) const;
    // Places of `size` bytes in a section, and words of one that is an array of them.
    uint64_t section_offset(Section, uint64_t offset, uint64_t size) const;
    uint32_t section_word(Section, uint64_t index) const;

    // Contiguous, ascending and covering the image.
    std::vector<Region> regions() const;

    // By their names in ProgramTables::..., because their numbers depend on the format version. A table that the
    // version of this image does not have is empty.
    Table table(std::string_view name) const;
    uint64_t element(const Table&, uint64_t index, size_t size) const;
    const std::vector<Table>& tables() const { return m_tables; }
    // The earlier format 7 directory includes staticsLayout and uses format 6's LayoutData.
    bool has_older_format7_tables() const { return m_older_format7_tables; }
    uint32_t layout_record_size() const { return m_header.format_version < 7 || m_older_format7_tables ? 32 : 28; }
    // A word of the fixed part in front of the ranges of the tables.
    uint32_t program_word(uint64_t offset) const;

    // Code offsets, ascending; one more than there are functions, the last is the end.
    std::span<const uint32_t> function_starts() const { return m_function_starts; }
    // FunctionIDs in the same order; empty if they cannot be read.
    std::span<const uint32_t> function_ids() const { return m_function_ids; }

    // FunctionIDs below this are source functions; from here to the second are closure entries; then other units.
    // Both are 0 if the image states numbers that it has no records for; then no function has a known source.
    uint32_t first_closure() const { return m_closures ? m_closures->first : 0; }
    uint32_t end_of_closures() const { return m_closures ? m_closures->end : 0; }
    uint32_t source_of(uint32_t function) const;
    FunctionRecord record_of(uint32_t function) const;
    // StringID of the name that the image states for a function.
    std::optional<uint32_t> stated_name_of(uint32_t function) const;

    // All texts are cut behind this many characters: one that many rows name must not be stored in full for each of them.
    static constexpr size_t longest_text = 4096;

    // UTF-8; nothing for a string that the image numbers but has no text for.
    std::optional<std::string> string(uint32_t id) const;
    // The StringIDs end here.
    uint64_t end_of_strings() const { return uint64_t { m_header.end_of_identifiers } + m_header.string_words + m_coded_strings.count(); }

    // Property keys are the StringIDs below Header::end_of_identifiers. Some are symbols or private names.
    KeyKind key_kind(uint32_t id) const;
    // As one writes the key: foo, #x, Symbol.iterator, Symbol(foo).
    std::string key(uint32_t id) const;
    // As one writes an access: .foo, ["foo bar"], .#x, [Symbol.iterator].
    std::string access(uint32_t id) const;

    // The strings whose text is in the image as it is, ascending and without overlaps. Others are only there coded.
    std::vector<TextRange> texts() const;

    // Literal rows count words before the trailing hash array. They are not StringIDs.
    uint32_t constant_count() const;
    std::expected<StringConstant, std::string> string_constant(uint32_t index) const;
    // What a row of section StringHeaders holds.
    std::expected<StringHeaderInfo, std::string> string_header(uint32_t id) const;
    // Where the copies of the shared code start, in code offsets.
    std::vector<uint32_t> shared_copies() const;

    // UTF-8 of characters in section Text.
    std::string text(uint64_t offset, uint64_t length, bool is_16bit) const;
    // Of a string that a word in the form of section Strings describes.
    std::optional<std::string> string_of_word(uint32_t bits) const;
    const CodedTexts& coded_strings() const { return m_coded_strings; }
    const CodedTexts& inlined_strings() const { return m_inlined_strings; }

    // What could not be read; the rest of the image is still usable.
    const std::vector<std::string>& warnings() const { return m_warnings; }

private:
    Image() = default;

    struct ClosureRange {
        uint32_t first;
        uint32_t end;
    };

    std::string long_string(uint64_t number, bool is_16bit) const;
    std::string string_of_header(uint32_t number) const;
    std::optional<std::string> text_of_other_key(uint32_t id) const;

    void read_tables();
    void read_closures();
    void read_function_starts();
    void read_function_ids();

    template<typename Step> void attempt(std::string_view what, Step&&);

    std::vector<uint8_t> m_bytes;
    Header m_header {};
    std::vector<Table> m_tables;
    bool m_older_format7_tables { false };
    std::optional<ClosureRange> m_closures;
    Table m_sources {}; // sourceFunctions
    std::vector<uint32_t> m_function_starts;
    std::vector<uint32_t> m_function_ids;
    CodedTexts m_coded_strings;
    CodedTexts m_inlined_strings;
    std::vector<std::string> m_warnings;
};

// As it can stand behind a dot in JavaScript.
bool is_identifier(std::string_view text);

} // namespace bunaot

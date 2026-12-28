// Reader for the images that `bun build --compile --aot` embeds ("BUNAOT01").
//
// Nothing in here depends on IDA. Offsets are relative to the start of the image
// unless they are named `code_*`, which count from Header::code_offset.
//
// The layout follows Source/JavaScriptCore/aot in oven-sh/WebKit, mostly
// image/AOTImageFormat.h, image/AOTImageText.h and object/AOTProgramTables.h.
#pragma once

#include <array>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace bunaot {

struct StubFamily {
    enum : uint8_t { counted = 1, noreturn = 2, takes_immediate = 4, immediate_is_operation = 8 };

    std::string_view name;
    uint16_t first_form;
    uint8_t form_count;
    uint8_t min_count;
    uint8_t max_count;
    uint8_t flags;
};

// Names of enumerators that images store by value; see tools/gen_tables.py.
struct EngineTables {
    uint32_t format_version;
    std::span<const StubFamily> families;
    std::span<const std::string_view> forms;
    std::span<const std::string_view> entries;
    std::span<const std::string_view> program_tables;
};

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

    uint64_t stamp;
    std::array<uint8_t, 16> identity;
    uint64_t size;
    uint64_t code_offset;
    uint64_t code_size;
    uint64_t address;
    uint64_t executable_size;
    uint32_t format_version;
    uint64_t target_features;
    bool omits_function_source;
    Architecture architecture;
    uint8_t reference_width;
    uint32_t cage_shift;
    bool position_independent;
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
};

struct Region {
    std::string name;
    uint64_t start;
    uint64_t end;
    bool is_code;
};

enum class ItemKind : uint8_t { Function, Stub, RegExp, FFI };

struct CodeItem {
    uint32_t code_start;
    uint32_t code_end; // 0 if the image does not say where it ends
    uint32_t index;    // of the image function, stub address or regular expression
    ItemKind kind;
    bool noreturn { false };
    std::string name; // empty if the image has none
};

struct ProgramTable {
    uint64_t offset;
    uint32_t count;
    std::string_view name;
};

struct TextRange {
    uint64_t offset;
    uint32_t size; // in bytes
    bool is_16bit;
};

struct StringConstant {
    std::string value; // UTF-8
    std::string_view storage;
    uint64_t word_offset;
    std::optional<TextRange> range; // absent for compressed text
};

struct EntryPoint {
    uint32_t code_start;
    std::string module;
};

class Image {
public:
    // `bytes` starts at the image and may be cut off; `available` is what the file holds from there on.
    static std::expected<Header, std::string> read_header(std::span<const uint8_t> bytes, uint64_t available);

    // `metadata` is everything in front of the code.
    static std::expected<Image, std::string> create(std::vector<uint8_t> metadata, uint64_t available);

    const Header& header() const { return m_header; }

    // Contiguous, ascending and covering the image.
    std::vector<Region> regions() const;

    // Everything in the code whose start the image records, ascending, one per address.
    const std::vector<CodeItem>& items() const { return m_items; }
    std::string describe(const CodeItem&) const;

    std::vector<ProgramTable> program_tables() const;
    std::span<const std::string_view> runtime_entries() const;
    const std::vector<EntryPoint>& entry_points() const { return m_entry_points; }

    // Literal indices count words before the trailing hash array. They are not StringIDs.
    uint32_t constant_count() const;
    std::expected<StringConstant, std::string> string_constant(uint32_t index) const;
    const std::vector<uint32_t>& shared_copies() const { return m_shared_copies; }

    // The strings whose text is in the image as it is, ascending and without overlaps. Others are only there coded.
    std::vector<TextRange> texts() const;

    // What could not be read; the rest of the image is still usable.
    const std::vector<std::string>& warnings() const { return m_warnings; }

    // UTF-8; nothing for a string that the image numbers but has no text for.
    std::optional<std::string> string(uint32_t id) const;

private:
    struct Module {
        std::string name;
        uint32_t body;
        bool is_entry_point;
    };

    Image() = default;

    template<typename T> T load(uint64_t offset) const;
    uint32_t number24(uint64_t offset) const;
    uint64_t section_offset(Section id, uint64_t offset, uint64_t size) const;
    uint32_t section_word(Section, uint64_t index) const;

    struct Location {
        std::string_view storage;
        std::optional<TextRange> range;
        uint32_t code = 0;
    };

    TextRange text_range(uint64_t offset, uint64_t length, bool is_16bit) const;
    Location locate_word(uint32_t bits) const;
    Location locate_constant(uint32_t index) const;
    std::string decode(const Location&) const;
    std::string coded_text(uint32_t number) const;
    TextRange long_string(uint64_t number, bool is_16bit) const;
    TextRange string_of_header(uint32_t number) const;

    Range program_table(unsigned index) const;
    uint64_t table_element(unsigned table, uint64_t index, size_t size) const;
    uint32_t source_of(uint32_t function) const;
    std::optional<uint32_t> name_of(uint32_t function) const;
    uint16_t kind_of(uint32_t function) const;
    std::optional<unsigned> length_of(uint32_t function) const;

    void read_functions();
    void read_modules();
    void name_functions();
    void read_stubs();
    void read_regexps();
    void select_tables();
    void finish_items();

    template<typename Step> void attempt(std::string_view what, Step&&);

    std::vector<uint8_t> m_bytes;
    Header m_header {};
    std::vector<uint32_t> m_function_ids;
    std::unordered_map<uint32_t, Module> m_module_of_source;
    std::vector<CodeItem> m_items;
    std::unordered_map<uint32_t, std::string> m_stub_aliases;
    std::vector<uint32_t> m_shared_copies;
    std::vector<EntryPoint> m_entry_points;
    const EngineTables* m_tables { nullptr };
    std::vector<std::string> m_warnings;
};

} // namespace bunaot

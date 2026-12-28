#include "aot_image.hpp"

#include <algorithm>
#include <bit>
#include <cstring>
#include <format>
#include <limits>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace bunaot {

#include "aot_tables.inc"

static_assert(std::endian::native == std::endian::little, "images are read in place");

const std::array<std::string_view, section_count> section_names {
    "Functions", "FunctionStarts", "CodeGranules", "InnerEntries", "Frames", "FrameMaps", "ClosureWords", "Positions",
    "FaultSites", "SideTables", "SharedCodeCopies", "Strings", "LongStrings", "Text", "Identifiers", "StringConstants",
    "NamesOfSites", "StringHeaders", "RegExps", "RegExpHashes", "RegExpDetails", "WebAssemblyDirectory",
    "ProgramTables", "StubAddresses", "StubReturnSites", "MethodTable", "SlotHandlers", "InlinedStrings",
};

namespace {

constexpr uint64_t image_magic = 0x3130544f414e5542; // "BUNAOT01"
constexpr uint32_t program_tables_magic = 0x44505943;
constexpr uint32_t first_supported_version = 6;
constexpr uint32_t last_supported_version = 8;

// Offsets in ImageHeader. The engine promises to keep those in front of the options.
constexpr size_t offset_of_sections = 112;
constexpr size_t offset_of_entries_used = 388;
constexpr size_t stub_frame_kinds = 20;
constexpr size_t size_behind_entries_used = (stub_frame_kinds + 1 + 7) * sizeof(uint32_t);
constexpr uint32_t max_entries_used_words = 4096 / 32;

constexpr uint64_t size_of_string_header = 24;
constexpr uint64_t size_of_string_record = 8;
constexpr uint64_t size_of_stub_address = 16;
constexpr uint64_t size_of_regexp = 32;
constexpr uint64_t size_of_module = 40;
constexpr uint32_t absent_stub = 0xffffffff;

// Offsets in ProgramTables.
constexpr uint64_t offset_of_closure_functions = 56;
constexpr uint64_t offset_of_ranges = 68;
constexpr unsigned program_table_count = 103;

// Tables that are read here. Their numbers are the same in every supported version.
enum Table : unsigned {
    functionNames = 27,
    functionNameGroups = 28,
    functionRecordNumbers = 29,
    functionRecords = 30,
    unsharedFunctionRecords = 31,
    sourceFunctions = 32,
    closureFactNumbers = 34,
    closureFacts = 35,
    modules = 66,
};

struct FormatError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

template<typename... Arguments>
[[noreturn]] void fail(std::format_string<Arguments...> format, Arguments&&... arguments)
{
    throw FormatError(std::format(format, std::forward<Arguments>(arguments)...));
}

template<typename T>
T load_from(std::span<const uint8_t> bytes, uint64_t offset)
{
    static_assert(std::is_trivially_copyable_v<T>);
    if (offset > bytes.size() || bytes.size() - offset < sizeof(T))
        fail("read of {} bytes at 0x{:x} is outside the metadata", sizeof(T), offset);
    T value;
    std::memcpy(&value, bytes.data() + offset, sizeof(T));
    return value;
}

constexpr uint64_t round_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1) / alignment * alignment; }

void append_utf8(std::string& out, uint32_t code_point)
{
    if (code_point < 0x80)
        out += static_cast<char>(code_point);
    else if (code_point < 0x800) {
        out += static_cast<char>(0xc0 | code_point >> 6);
        out += static_cast<char>(0x80 | (code_point & 0x3f));
    } else if (code_point < 0x10000) {
        out += static_cast<char>(0xe0 | code_point >> 12);
        out += static_cast<char>(0x80 | (code_point >> 6 & 0x3f));
        out += static_cast<char>(0x80 | (code_point & 0x3f));
    } else {
        out += static_cast<char>(0xf0 | code_point >> 18);
        out += static_cast<char>(0x80 | (code_point >> 12 & 0x3f));
        out += static_cast<char>(0x80 | (code_point >> 6 & 0x3f));
        out += static_cast<char>(0x80 | (code_point & 0x3f));
    }
}

// Names of JavaScript functions are arbitrary text; keep what a disassembler takes as an identifier.
std::string identifier_from(std::string_view prefix, std::string_view text)
{
    constexpr size_t longest = 160;
    std::string result(prefix);
    for (unsigned char c : text.substr(0, longest)) {
        bool is_plain = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || c == '$';
        result += is_plain ? static_cast<char>(c) : '_';
    }
    return result;
}

std::string printable(std::string_view text, size_t longest = 512)
{
    std::string result;
    for (unsigned char c : text) {
        if (result.size() >= longest) {
            while (!result.empty() && (static_cast<unsigned char>(result.back()) & 0xc0) == 0x80)
                result.pop_back();
            if (!result.empty() && static_cast<unsigned char>(result.back()) >= 0xc0)
                result.pop_back();
            return result + "...";
        }
        if (c == '\n')
            result += "\\n";
        else if (c < 0x20 || c == 0x7f)
            result += std::format("\\x{:02x}", c);
        else
            result += static_cast<char>(c);
    }
    return result;
}

// ---- image/AOTPrefixCode.h -------------------------------------------------

constexpr unsigned max_code_length = 15;
constexpr unsigned end_of_stream = 256;

struct PrefixCodeView {
    uint64_t short_words;
    unsigned short_bits;
};

PrefixCodeView prefix_code(std::span<const uint8_t> codes, unsigned number)
{
    uint32_t place = load_from<uint32_t>(codes, number * sizeof(uint32_t));
    return { place >> 6, 64 - (place & 63) };
}

class PrefixCodeReader {
public:
    PrefixCodeReader(std::span<const uint8_t> bytes, uint64_t offset)
        : m_bytes(bytes)
        , m_cursor(offset)
    {
        if (offset > bytes.size())
            fail("coded text starts at 0x{:x}, behind its section", offset);
    }

    unsigned read(PrefixCodeView code)
    {
        if (!code.short_bits || code.short_bits > max_code_length)
            fail("prefix code with {} short bits", code.short_bits);
        while (m_bit_count < max_code_length) {
            // Behind the end there are only ones, which are no word of any code.
            m_bits = m_bits << 8 | (m_cursor < m_bytes.size() ? m_bytes[m_cursor] : 0xff);
            ++m_cursor;
            m_bit_count += 8;
        }
        uint16_t word = load_from<uint16_t>(m_bytes, code.short_words + sizeof(uint16_t) * peek(code.short_bits));
        if (unsigned length = word >> 8) {
            skip(length);
            return word & 0xff;
        }
        return read_long_word(code);
    }

private:
    unsigned peek(unsigned count) const { return static_cast<unsigned>(m_bits >> (m_bit_count - count) & ((1u << count) - 1)); }

    void skip(unsigned count)
    {
        if (count > m_bit_count)
            fail("prefix code word of {} bits", count);
        m_bit_count -= count;
    }

    unsigned read_long_word(PrefixCodeView code)
    {
        uint64_t end = code.short_words + (sizeof(uint16_t) << code.short_bits);
        uint32_t first_word = load_from<uint16_t>(m_bytes, end);
        uint64_t counts = end + 2 * sizeof(uint16_t);
        uint64_t bytes = counts + max_code_length + load_from<uint16_t>(m_bytes, end + sizeof(uint16_t));
        for (unsigned length = code.short_bits + 1; length <= max_code_length; ++length) {
            uint32_t word = peek(length);
            uint32_t count = load_from<uint8_t>(m_bytes, counts + length - 1);
            if (word - first_word < count) {
                skip(length);
                return load_from<uint8_t>(m_bytes, bytes + (word - first_word));
            }
            bytes += count;
            first_word = (first_word + count) << 1;
        }
        return end_of_stream;
    }

    std::span<const uint8_t> m_bytes;
    uint64_t m_cursor;
    uint64_t m_bits { 0 };
    unsigned m_bit_count { 0 };
};

// ---- image/AOTCodedTexts.cpp -----------------------------------------------

constexpr std::array<uint8_t, 11> text_punctuation { 0, '.', '(', ')', '_', '$', ' ', '"', '\'', '[', ']' };
constexpr unsigned other_byte_code = 28 + text_punctuation.size();
constexpr unsigned prefix_length_code = other_byte_code + 1;
constexpr unsigned text_code_count = prefix_length_code + 1;
constexpr unsigned texts_in_group = 8;

constexpr auto code_by_previous_byte = [] {
    std::array<uint8_t, 256> codes {};
    codes.fill(other_byte_code);
    for (unsigned letter = 0; letter < 26; ++letter) {
        codes['a' + letter] = static_cast<uint8_t>(letter);
        codes['A' + letter] = 26;
    }
    for (unsigned digit = '0'; digit <= '9'; ++digit)
        codes[digit] = 27;
    for (size_t index = 0; index < text_punctuation.size(); ++index)
        codes[text_punctuation[index]] = static_cast<uint8_t>(28 + index);
    return codes;
}();

// ---- image/AOTImageText.h --------------------------------------------------

struct StringWord {
    uint32_t bits;

    uint32_t number() const { return bits & ((1u << 24) - 1); }
    bool is_16bit() const { return bits >> 24 & 1; }
    bool has_no_header() const { return bits >> 27 & 1; }
    bool has_listed_hash() const { return bits >> 29 & 1; }
    bool is_coded() const { return bits >> 31 && !has_listed_hash(); }
    bool is_placed() const { return bits >> 31 && has_listed_hash(); }
};

// ---- stubs/AOTStubKey.h ----------------------------------------------------

struct StubKey {
    uint64_t bits;

    constexpr unsigned field(unsigned shift, unsigned width) const { return static_cast<unsigned>(bits >> shift & ((1ull << width) - 1)); }
    unsigned immediate() const { return static_cast<uint32_t>(bits); }
    bool has_immediate() const { return field(32, 1); }
    unsigned operand_register_plus_one() const { return field(33, 6); }
    unsigned caller_frame() const { return field(39, 3); }
    unsigned count() const { return field(42, 6); }
    unsigned form() const { return field(48, 7); }
    unsigned family_plus_one() const { return field(55, 9); }
};

constexpr std::array<std::string_view, 4> caller_frames { "", "Frameless", "StubFrame", "KeepsNoFPRs" };

std::string register_name(Architecture architecture, unsigned index)
{
    static constexpr std::array<std::string_view, 16> x86_names {
        "rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi", "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15",
    };
    if (architecture == Architecture::X86_64 && index < x86_names.size())
        return std::string(x86_names[index]);
    return std::format("x{}", index);
}

bool is_consistent(const EngineTables& tables, StubKey key)
{
    unsigned family_number = key.family_plus_one() - 1;
    if (family_number >= tables.families.size())
        return false;
    const StubFamily& family = tables.families[family_number];
    if (key.has_immediate()) {
        if (!(family.flags & StubFamily::takes_immediate))
            return false;
        if (family.flags & StubFamily::immediate_is_operation && key.immediate() / 8 >= tables.entries.size())
            return false;
    }
    return key.form() < std::max<unsigned>(family.form_count, 1) && key.count() >= family.min_count
        && key.count() <= family.max_count && key.caller_frame() < caller_frames.size();
}

std::string stub_name(const EngineTables& tables, Architecture architecture, StubKey key)
{
    const StubFamily& family = tables.families[key.family_plus_one() - 1];
    std::string name = std::format("stub_{}", family.name);
    if (family.form_count)
        name += std::format("_{}", tables.forms[family.first_form + key.form()]);
    if (family.flags & StubFamily::counted)
        name += std::format("_n{}", key.count());
    if (key.caller_frame())
        name += std::format("_{}", caller_frames[key.caller_frame()]);
    if (unsigned reg = key.operand_register_plus_one())
        name += std::format("_{}", register_name(architecture, reg - 1));
    if (key.has_immediate()) {
        if (family.flags & StubFamily::immediate_is_operation)
            name += std::format("__{}", tables.entries[key.immediate() / 8]);
        else
            name += std::format("_i{}", key.immediate());
    }
    return name;
}

// ---- object/AOTFunctionData.h ----------------------------------------------

struct FunctionKind {
    uint16_t bits;

    bool is_async() const { return bits >> 4 & 1; }
    bool is_generator() const { return bits >> 5 & 1; }
    bool is_commonjs_module() const { return bits >> 7 & 1; }
    bool is_in_runtime_module() const { return bits >> 8 & 1; }
    unsigned accessor() const { return bits >> 9 & 3; }
    bool is_constructor() const { return bits >> 11 & 1; }
    unsigned callable() const { return bits >> 12 & 3; }
    bool is_derived_constructor() const { return bits >> 14 & 1; }

    std::string describe() const
    {
        std::string result;
        auto add = [&](bool holds, std::string_view word) {
            if (holds)
                (result += result.empty() ? "" : " ") += word;
        };
        add(is_in_runtime_module(), "runtime");
        add(is_async(), "async");
        add(is_derived_constructor(), "derived");
        add(accessor() == 1, "getter");
        add(accessor() == 2, "setter");
        add(is_generator(), "generator");
        if (is_constructor())
            add(true, "class constructor");
        else if (is_commonjs_module())
            add(true, "CommonJS module");
        else if (!accessor())
            add(true, callable() == 1 ? "arrow" : callable() == 2 ? "method" : "function");
        return result;
    }
};

} // namespace

// ---- Header ----------------------------------------------------------------

std::expected<Header, std::string> Image::read_header(std::span<const uint8_t> bytes, uint64_t available)
{
    try {
        if (load_from<uint64_t>(bytes, 0) != image_magic)
            fail("no BUNAOT01 magic");
        Header header {};
        header.format_version = load_from<uint32_t>(bytes, 72);
        if (header.format_version < first_supported_version || header.format_version > last_supported_version)
            fail("image format version {} is not supported (only {} to {})", header.format_version, first_supported_version, last_supported_version);
        header.stamp = load_from<uint64_t>(bytes, 8);
        header.identity = load_from<std::array<uint8_t, 16>>(bytes, 16);
        header.size = load_from<uint64_t>(bytes, 32);
        header.code_offset = load_from<uint64_t>(bytes, 40);
        header.code_size = load_from<uint64_t>(bytes, 48);
        header.address = load_from<uint64_t>(bytes, 56);
        header.executable_size = load_from<uint64_t>(bytes, 64);
        header.target_features = load_from<uint64_t>(bytes, 80);
        header.omits_function_source = load_from<uint8_t>(bytes, 89);
        uint8_t architecture = load_from<uint8_t>(bytes, 90);
        if (architecture > static_cast<uint8_t>(Architecture::X86_64))
            fail("unknown architecture {}", architecture);
        header.architecture = static_cast<Architecture>(architecture);
        header.reference_width = load_from<uint8_t>(bytes, 91);
        header.cage_shift = load_from<uint32_t>(bytes, 104);
        header.position_independent = load_from<uint8_t>(bytes, 93);

        if (header.size > available)
            fail("the image has {} bytes but the file only {}", header.size, available);
        if (header.code_offset > header.size || header.code_size > header.size - header.code_offset)
            fail("the code lies outside the image");
        if (header.code_offset > std::numeric_limits<uint32_t>::max() || header.code_size > std::numeric_limits<uint32_t>::max())
            fail("the metadata or the code is larger than 4 GB");
        if (header.executable_size > header.code_size)
            fail("the executable part is larger than the code");
        if (header.address > std::numeric_limits<uint64_t>::max() - header.size)
            fail("the image wraps around the address space");

        uint64_t end_of_sections = 0;
        for (size_t index = 0; index < section_count; ++index) {
            Range range = load_from<Range>(bytes, offset_of_sections + index * sizeof(Range));
            if (range.offset < end_of_sections || uint64_t { range.offset } + range.size > header.code_offset)
                fail("section {} is out of place", section_names[index]);
            end_of_sections = uint64_t { range.offset } + range.size;
            header.sections[index] = range;
        }

        header.function_count = load_from<uint32_t>(bytes, 336);
        header.functions_end = load_from<uint32_t>(bytes, 344);
        header.shared_code_size = load_from<uint32_t>(bytes, 352);
        header.wasm_code = load_from<Range>(bytes, 356);
        header.ffi_code = load_from<Range>(bytes, 364);
        header.regexp_code_offset = load_from<uint32_t>(bytes, 372);
        header.constants = load_from<Range>(bytes, 376);
        header.flags = load_from<uint32_t>(bytes, 384);
        auto lies_in_code = [&](Range range) { return uint64_t { range.offset } + range.size <= header.code_size; };
        if (header.functions_end > header.executable_size || header.shared_code_size > header.functions_end
            || !lies_in_code(header.wasm_code) || !lies_in_code(header.ffi_code) || !lies_in_code(header.constants)
            || header.regexp_code_offset > header.executable_size)
            fail("a part of the code is out of place");

        // `entriesUsed` has a bit for each entry of the engine's runtime table, so its length depends on the build.
        // The numbers behind it say how large some sections are, and only the right length makes them agree.
        uint64_t header_string_size = header.position_independent ? size_of_string_record : size_of_string_header;
        for (uint32_t words = 1; words <= max_entries_used_words; ++words) {
            uint64_t end = offset_of_entries_used + words * sizeof(uint32_t) + size_behind_entries_used;
            if (round_up(end, 8) > header.section(Section::Functions).offset)
                break;
            auto word = [&](unsigned index) { return load_from<uint32_t>(bytes, end - (8 - index) * sizeof(uint32_t)); };
            if (word(4) * header_string_size == header.section(Section::StringHeaders).size
                && word(3) <= word(4)
                && word(3) <= header.section(Section::Identifiers).size
                && uint64_t { word(5) } * 4 <= header.section(Section::Strings).size
                && uint64_t { word(7) } * 8 <= header.section(Section::StringConstants).size
                && header.section(Section::StringConstants).size % 4 == 0
                && word(0) * size_of_stub_address <= header.section(Section::StubAddresses).size) {
                header.entries_used_words = words;
                header.stubs_found_by_key = word(0);
                header.last_shape = word(1);
                header.end_of_closure_numbers = word(2);
                header.end_of_identifiers = word(3);
                header.end_of_string_headers = word(4);
                header.string_words = word(5);
                header.coded_texts = word(6);
                header.placed_constants = word(7);
            }
        }
        if (!header.entries_used_words)
            fail("the end of the header does not agree with the sections");
        return header;
    } catch (const FormatError& error) {
        return std::unexpected(error.what());
    }
}

// ---- Access ----------------------------------------------------------------

template<typename T>
T Image::load(uint64_t offset) const { return load_from<T>(m_bytes, offset); }

uint32_t Image::number24(uint64_t offset) const
{
    auto bytes = load<std::array<uint8_t, 3>>(offset);
    return bytes[0] | bytes[1] << 8 | bytes[2] << 16;
}

uint64_t Image::section_offset(Section id, uint64_t offset, uint64_t size) const
{
    const Range& range = m_header.section(id);
    if (offset > range.size || size > range.size - offset)
        fail("0x{:x} is outside section {}", offset, section_names[static_cast<unsigned>(id)]);
    return range.offset + offset;
}

uint32_t Image::section_word(Section id, uint64_t index) const
{
    return load<uint32_t>(section_offset(id, index * sizeof(uint32_t), sizeof(uint32_t)));
}

template<typename Step>
void Image::attempt(std::string_view what, Step&& step)
{
    try {
        step();
    } catch (const FormatError& error) {
        m_warnings.push_back(std::format("cannot read the {}: {}", what, error.what()));
    }
}

std::expected<Image, std::string> Image::create(std::vector<uint8_t> metadata, uint64_t available)
{
    auto header = read_header(metadata, available);
    if (!header)
        return std::unexpected(header.error());
    if (metadata.size() < header->code_offset)
        return std::unexpected("the metadata is cut off");

    Image image;
    image.m_header = *header;
    image.m_bytes = std::move(metadata);
    image.attempt("function table", [&] { image.read_functions(); });
    image.attempt("module table", [&] { image.read_modules(); });
    image.attempt("function names", [&] { image.name_functions(); });
    image.select_tables();
    image.attempt("stubs", [&] { image.read_stubs(); });
    image.attempt("regular expressions", [&] { image.read_regexps(); });
    image.finish_items();
    return image;
}

// ---- Strings (image/AOTImageText.cpp) ----------------------------------------

TextRange Image::text_range(uint64_t offset, uint64_t length, bool is_16bit) const
{
    uint64_t size = length * (is_16bit ? 2 : 1);
    return { section_offset(Section::Text, offset, size), static_cast<uint32_t>(size), is_16bit };
}

std::string Image::decode(const Location& location) const
{
    if (!location.range)
        return coded_text(location.code);
    auto [start, size, is_16bit] = *location.range;
    uint64_t length = is_16bit ? size / 2 : size;
    std::string result;
    if (!is_16bit) {
        for (uint8_t byte : std::span(m_bytes).subspan(start, length))
            append_utf8(result, byte);
        return result;
    }
    for (uint64_t index = 0; index < length; ++index) {
        uint32_t unit = load<uint16_t>(start + index * 2);
        if (unit >= 0xd800 && unit < 0xe000) {
            uint32_t next = unit < 0xdc00 && index + 1 < length ? load<uint16_t>(start + index * 2 + 2) : 0;
            if (next >= 0xdc00 && next < 0xe000) {
                unit = 0x10000 + ((unit - 0xd800) << 10) + (next - 0xdc00);
                ++index;
            } else
                unit = 0xfffd;
        }
        append_utf8(result, unit);
    }
    return result;
}

std::string Image::coded_text(uint32_t number) const
{
    if (number >= m_header.coded_texts)
        fail("coded text {} of {}", number, m_header.coded_texts);
    uint64_t start = uint64_t { m_header.string_words } * sizeof(uint32_t);
    const Range& strings = m_header.section(Section::Strings);
    std::span<const uint8_t> codes = std::span(m_bytes).subspan(section_offset(Section::Strings, start, 0), strings.size - start);

    uint64_t index = prefix_code(codes, text_code_count).short_words;
    uint64_t group_count = (uint64_t { m_header.coded_texts } + texts_in_group - 1) / texts_in_group;
    uint64_t groups = index + group_count * sizeof(uint32_t);
    PrefixCodeReader reader(codes, groups + load_from<uint32_t>(codes, index + number / texts_in_group * sizeof(uint32_t)));

    std::string result;
    for (uint32_t next = number - number % texts_in_group; next <= number; ++next) {
        result.resize(next % texts_in_group ? std::min<size_t>(reader.read(prefix_code(codes, prefix_length_code)), result.size()) : 0);
        uint8_t previous = result.empty() ? 0 : static_cast<uint8_t>(result.back());
        for (;;) {
            unsigned byte = reader.read(prefix_code(codes, code_by_previous_byte[previous]));
            if (!byte || byte == end_of_stream)
                break;
            previous = static_cast<uint8_t>(byte);
            result += static_cast<char>(byte);
            if (result.size() > codes.size() * 8)
                fail("coded text {} does not end", number);
        }
    }
    return result;
}

TextRange Image::long_string(uint64_t number, bool is_16bit) const
{
    uint32_t place = section_word(Section::LongStrings, number);
    if (uint32_t length = place & 0xff)
        return text_range(place >> 8, length, is_16bit);
    return text_range(section_word(Section::LongStrings, number + 1), section_word(Section::LongStrings, number + 2), is_16bit);
}

TextRange Image::string_of_header(uint32_t number) const
{
    if (number >= m_header.end_of_string_headers)
        fail("string header {} of {}", number, m_header.end_of_string_headers);
    if (m_header.position_independent) {
        uint64_t record = section_offset(Section::StringHeaders, number * size_of_string_record, size_of_string_record);
        uint32_t place = load<uint32_t>(record);
        uint32_t flags = load<uint32_t>(record + 4);
        if (!flags)
            return {};
        bool is_16bit = flags >> 24 & 1;
        if (uint32_t length = place & 0xff)
            return text_range(place >> 8, length, is_16bit);
        return long_string(place >> 8, is_16bit);
    }
    // A WTF::StringImpl: refCount, length, characters, hashAndFlags.
    uint64_t header = section_offset(Section::StringHeaders, number * size_of_string_header, size_of_string_header);
    uint32_t length = load<uint32_t>(header + 4);
    if (!length)
        return {};
    uint64_t characters = load<uint64_t>(header + 8) - (m_header.address + m_header.section(Section::Text).offset);
    return text_range(characters, length, !(load<uint32_t>(header + 16) & 4));
}

Image::Location Image::locate_word(uint32_t bits) const
{
    StringWord word { bits };
    if (!bits)
        fail("missing string word");
    if (!word.has_no_header())
        return { "header", string_of_header(word.number()) };
    if (word.is_placed()) {
        if (word.number() >= m_header.placed_constants)
            fail("placed string {} of {}", word.number(), m_header.placed_constants);
        uint32_t place = section_word(Section::StringConstants, word.number());
        return { "placed", text_range(place >> 7, place & 127, word.is_16bit()) };
    }
    if (word.is_coded())
        return { "coded", std::nullopt, word.number() };
    return { "long", long_string(word.number(), word.is_16bit()) };
}

std::optional<std::string> Image::string(uint32_t id) const
{
    if (id < m_header.end_of_identifiers)
        return id ? std::optional(decode({ "header", string_of_header(id) })) : std::nullopt;
    id -= m_header.end_of_identifiers;
    if (id >= m_header.string_words)
        return coded_text(id - m_header.string_words);
    uint32_t bits = section_word(Section::Strings, id);
    return bits ? std::optional(decode(locate_word(bits))) : std::nullopt;
}

uint32_t Image::constant_count() const
{
    return m_header.section(Section::StringConstants).size / 4 - m_header.placed_constants;
}

Image::Location Image::locate_constant(uint32_t index) const
{
    if (index >= constant_count())
        fail("string constant {} of {}", index, constant_count());
    uint32_t bits = section_word(Section::StringConstants, index);
    if (index >= m_header.placed_constants)
        return locate_word(bits);
    // ImageStringWord::ofPlacedConstant has no is16Bit flag.
    if ((bits & 127) < 2)
        fail("invalid placed string length {}", bits & 127);
    return { "placed", text_range(bits >> 7, bits & 127, false) };
}

std::expected<StringConstant, std::string> Image::string_constant(uint32_t index) const
{
    try {
        Location location = locate_constant(index);
        uint64_t offset = section_offset(Section::StringConstants, uint64_t { index } * 4, 4);
        return StringConstant { decode(location), location.storage, offset, location.range };
    } catch (const FormatError& error) {
        return std::unexpected(error.what());
    }
}

// ---- Program tables (object/AOTProgramTables.h) ------------------------------

Range Image::program_table(unsigned index) const
{
    uint64_t tables = section_offset(Section::ProgramTables, 0, offset_of_ranges + program_table_count * sizeof(Range));
    if (load<uint32_t>(tables) != program_tables_magic)
        fail("the program tables have no magic");
    return load<Range>(tables + offset_of_ranges + index * sizeof(Range));
}

uint64_t Image::table_element(unsigned table, uint64_t index, size_t size) const
{
    Range range = program_table(table); // whose size counts elements
    if (index >= range.size)
        fail("element {} of program table {}, which has {}", index, table, range.size);
    return section_offset(Section::ProgramTables, range.offset + index * size, size);
}

uint32_t Image::source_of(uint32_t function) const
{
    uint32_t first_closure = load<uint32_t>(section_offset(Section::ProgramTables, offset_of_closure_functions, 4));
    if (function < first_closure || !program_table(sourceFunctions).size)
        return function;

    // AscendingNumberTable: 32 numbers to a group, listed or as the gaps between ones in a bit set.
    constexpr uint32_t is_listed = 1u << 31;
    auto word = [&](uint64_t index) { return load<uint32_t>(table_element(sourceFunctions, index, 4)); };
    uint32_t index = function - first_closure;
    uint32_t entry = index % 32;
    uint32_t base = word(index / 32 * 2);
    uint32_t place = word(index / 32 * 2 + 1);
    if (place & is_listed)
        return word(uint64_t { place & ~is_listed } + entry);
    if (!entry)
        return base;
    uint64_t at = place / 32;
    uint32_t bits = word(at) & ~0u << place % 32;
    uint32_t ones_left = entry;
    while (static_cast<uint32_t>(std::popcount(bits)) < ones_left) {
        ones_left -= std::popcount(bits);
        bits = word(++at);
    }
    while (--ones_left)
        bits &= bits - 1;
    return base + static_cast<uint32_t>(at * 32 + std::countr_zero(bits) - place) - (entry - 1);
}

std::optional<uint32_t> Image::name_of(uint32_t function) const
{
    uint32_t source = source_of(function);
    uint32_t named = load<uint32_t>(table_element(functionNameGroups, source / 32 * 2, 4));
    if (!(named >> source % 32 & 1))
        return std::nullopt;
    uint32_t first = load<uint32_t>(table_element(functionNameGroups, source / 32 * 2 + 1, 4));
    return number24(table_element(functionNames, uint64_t { first } + std::popcount(named & ((1u << source % 32) - 1)), 3));
}

uint16_t Image::kind_of(uint32_t function) const
{
    uint32_t first_closure = load<uint32_t>(section_offset(Section::ProgramTables, offset_of_closure_functions, 4));
    if (function >= first_closure && function - first_closure < program_table(closureFactNumbers).size) {
        uint16_t number = load<uint16_t>(table_element(closureFactNumbers, function - first_closure, 2));
        return load<uint16_t>(table_element(closureFacts, number, 4));
    }
    uint8_t number = load<uint8_t>(table_element(functionRecordNumbers, function, 1));
    if (number != 0xff)
        return load<uint16_t>(table_element(functionRecords, number, 4));
    uint32_t first = 0;
    uint32_t last = program_table(unsharedFunctionRecords).size;
    while (first < last) {
        uint32_t middle = first + (last - first) / 2;
        if (load<uint32_t>(table_element(unsharedFunctionRecords, middle, 8)) < function)
            first = middle + 1;
        else
            last = middle;
    }
    uint64_t record = table_element(unsharedFunctionRecords, first, 8);
    if (load<uint32_t>(record) != function)
        fail("function {} has no record", function);
    return load<uint16_t>(record + 4);
}

std::optional<unsigned> Image::length_of(uint32_t function) const
{
    uint32_t first_closure = load<uint32_t>(section_offset(Section::ProgramTables, offset_of_closure_functions, 4));
    if (function < first_closure || function - first_closure >= program_table(closureFactNumbers).size)
        return std::nullopt;
    uint16_t number = load<uint16_t>(table_element(closureFactNumbers, function - first_closure, 2));
    uint8_t length = load<uint8_t>(table_element(closureFacts, number, 4) + 2);
    return length == 0xff ? std::nullopt : std::optional<unsigned>(length);
}

// ---- Functions (image/AOTImageFormat.h) --------------------------------------

void Image::read_functions()
{
    const uint32_t count = m_header.function_count;
    if (!count)
        return;

    // FunctionStarts: a base for 32 functions and 16 bits for each, or a list where 16 bits are too few.
    constexpr uint32_t is_wide = 1u << 31;
    uint64_t groups = (uint64_t { count } + 2) / 2;
    std::vector<CodeItem> items;
    // Each function has at least the 16 bits of its step: a count that lies about that must not allocate.
    section_offset(Section::FunctionStarts, 0, uint64_t { count } * sizeof(uint16_t));
    items.reserve(count);
    for (uint32_t function = 0; function < count; ++function) {
        uint32_t start = section_word(Section::FunctionStarts, groups + function / 32);
        if (start & is_wide)
            start = section_word(Section::FunctionStarts, groups + (start & ~is_wide) + function % 32);
        else
            start += load<uint16_t>(section_offset(Section::FunctionStarts, function * sizeof(uint16_t), sizeof(uint16_t)));
        if (start >= m_header.functions_end || (!items.empty() && start <= items.back().code_start))
            fail("function {} starts at 0x{:x}", function, start);
        items.push_back({ .code_start = start, .code_end = 0, .index = function, .kind = ItemKind::Function, .name = {} });
    }
    m_items = std::move(items);

    // ImageFunctions: the number of a function follows from the last listed one in front of it.
    uint32_t listed_places = section_word(Section::Functions, 0);
    bool has_whole_places = listed_places == std::numeric_limits<uint32_t>::max();
    uint64_t first_group = 3 + (has_whole_places ? uint64_t { count } : (uint64_t { count } + 1) / 2);
    uint64_t numbers = first_group + (uint64_t { count } + 31) / 32 * 3 + (has_whole_places ? 0 : listed_places);
    if (section_word(Section::Functions, 2) != count)
        fail("the function table is of {} functions, not {}", section_word(Section::Functions, 2), count);
    std::vector<uint32_t> ids(count);
    for (uint32_t function = 0; function < count; ++function) {
        uint32_t entry = function % 32;
        uint64_t group = first_group + function / 32 * 3;
        uint32_t listed = ~section_word(Section::Functions, group) & std::numeric_limits<uint32_t>::max() >> (31 - entry);
        if (!listed)
            fail("function {} has no number", function);
        uint64_t place = uint64_t { section_word(Section::Functions, group + 1) } + std::popcount(listed) - 1;
        ids[function] = number24(section_offset(Section::Functions, numbers * 4 + place * 3, 3)) + entry - (31 - std::countl_zero(listed));
    }
    m_function_ids = std::move(ids);
}

void Image::read_modules()
{
    constexpr uint32_t starts_in_compiled_code = 0xfffffe;
    constexpr uint16_t is_entry_point = 1 << 6;
    uint32_t count = program_table(modules).size;
    // The last row only ends the lists of the one in front of it.
    for (uint32_t index = 0; index + 1 < count; ++index) {
        uint64_t row = table_element(modules, index, size_of_module);
        uint32_t body = number24(row + 15);
        uint32_t name = load<uint32_t>(row);
        if (body >= starts_in_compiled_code || name == std::numeric_limits<uint32_t>::max())
            continue;
        // A module that is no longer found by its path has its number for a name.
        std::string path = string(name).value_or(std::format("#{}", index));
        // The table has the closure entry of the body. That is often not compiled, unlike the function it is an entry of.
        m_module_of_source.try_emplace(source_of(body), std::move(path), body, !!(load<uint16_t>(row + 12) & is_entry_point));
    }
}

void Image::name_functions()
{
    if (m_function_ids.empty())
        return;
    std::unordered_map<std::string, uint32_t> uses;
    std::unordered_map<uint32_t, uint32_t> entry_of_body;
    for (CodeItem& item : m_items) {
        uint32_t id = m_function_ids[item.index];
        if (auto found = m_module_of_source.find(source_of(id)); found != m_module_of_source.end()) {
            const Module& module = found->second;
            item.name = identifier_from("js_module_", module.name);
            if (module.is_entry_point && (id == module.body || !entry_of_body.contains(module.body)))
                entry_of_body[module.body] = item.index;
        } else if (std::optional<uint32_t> name = name_of(id)) {
            unsigned accessor = FunctionKind { kind_of(id) }.accessor();
            item.name = identifier_from(accessor == 1 ? "js_get_" : accessor == 2 ? "js_set_" : "js_", string(*name).value_or(""));
        }
        if (!item.name.empty())
            ++uses[item.name];
    }
    // Names repeat a lot, and a function has several bodies. Its number tells them apart in the same way each time.
    for (CodeItem& item : m_items) {
        if (auto used = uses.find(item.name); used != uses.end() && used->second > 1)
            item.name += std::format("__f{}", m_function_ids[item.index]);
    }
    // In the order of the module table, whose first rows are what the program was built from.
    std::vector<std::pair<uint32_t, uint32_t>> entries(entry_of_body.begin(), entry_of_body.end());
    std::ranges::sort(entries);
    for (auto [body, index] : entries)
        m_entry_points.push_back({ m_items[index].code_start, m_module_of_source.at(source_of(body)).name });
}

// ---- Stubs -------------------------------------------------------------------

void Image::select_tables()
{
    const Range& stubs = m_header.section(Section::StubAddresses);
    auto fits = [&](const EngineTables& tables) {
        if ((tables.entries.size() + 31) / 32 != m_header.entries_used_words)
            return false;
        for (uint32_t entry = static_cast<uint32_t>(tables.entries.size()); entry < m_header.entries_used_words * 32; ++entry) {
            if (load<uint32_t>(offset_of_entries_used + entry / 32 * 4) >> entry % 32 & 1)
                return false;
        }
        for (uint64_t offset = 0; offset + size_of_stub_address <= stubs.size; offset += size_of_stub_address) {
            if (!is_consistent(tables, { load<uint64_t>(stubs.offset + offset) }))
                return false;
        }
        return true;
    };
    for (bool same_version : { true, false }) {
        for (const EngineTables& tables : engine_tables) {
            if ((tables.format_version == m_header.format_version) == same_version && fits(tables)) {
                m_tables = &tables;
                return;
            }
        }
    }
    m_warnings.emplace_back("the stubs are of an engine that this loader has no names for; regenerate src/aot_tables.inc");
}

void Image::read_stubs()
{
    const Range& copies = m_header.section(Section::SharedCodeCopies);
    for (uint32_t index = 0; index < copies.size / 4; ++index) {
        uint32_t copy = section_word(Section::SharedCodeCopies, index);
        if (uint64_t { copy } + m_header.shared_code_size > m_header.functions_end)
            fail("copy {} of the stubs is at 0x{:x}", index, copy);
        m_shared_copies.push_back(copy);
    }

    std::unordered_map<uint32_t, std::string> names;
    const uint64_t count = m_header.section(Section::StubAddresses).size / size_of_stub_address;
    for (uint32_t index = 0; index < count; ++index) {
        uint64_t row = section_offset(Section::StubAddresses, index * size_of_stub_address, size_of_stub_address);
        StubKey key { load<uint64_t>(row) };
        uint32_t offset = load<uint32_t>(row + 8);
        if (offset == absent_stub)
            continue;
        if (offset >= m_header.shared_code_size)
            fail("stub {} is at 0x{:x}", index, offset);
        std::string name = m_tables ? stub_name(*m_tables, m_header.architecture, key) : "";
        if (auto [known, is_new] = names.try_emplace(offset, name); !is_new) {
            std::string& aliases = m_stub_aliases[offset];
            (aliases += aliases.empty() ? "" : ", ") += name;
            continue;
        }
        bool noreturn = m_tables && m_tables->families[key.family_plus_one() - 1].flags & StubFamily::noreturn;
        for (size_t copy = 0; copy < m_shared_copies.size(); ++copy) {
            std::string name_in_copy = copy && !name.empty() ? std::format("{}__copy{}", name, copy) : name;
            m_items.push_back({ m_shared_copies[copy] + offset, 0, index, ItemKind::Stub, noreturn, std::move(name_in_copy) });
        }
    }
}

// ---- Regular expressions (runtime/AOTRegExpRecord.h) -------------------------

void Image::read_regexps()
{
    constexpr uint32_t no_regexp = std::numeric_limits<uint32_t>::max();
    const uint32_t base = m_header.regexp_code_offset;
    const uint64_t size = m_header.executable_size - base;
    const uint64_t count = m_header.section(Section::RegExps).size / size_of_regexp;
    if (!size || !count)
        return;
    m_items.push_back({ base, 0, no_regexp, ItemKind::RegExp, false, "re_shared" });
    for (uint32_t index = 0; index < count; ++index) {
        uint64_t row = section_offset(Section::RegExps, index * size_of_regexp, size_of_regexp);
        uint8_t bits = load<uint8_t>(row + 30);
        if (bits & 3) // only RegExpRecordForm::Code has code
            continue;
        uint32_t for_8bit = load<uint32_t>(row + 8);
        uint32_t for_16bit = load<uint32_t>(row + 12);
        bool has_8bit_alone = bits >> 5 & 1;
        if (for_8bit >= size || for_16bit >= size)
            fail("regular expression {} has code at 0x{:x} and 0x{:x}", index, for_8bit, for_16bit);
        m_items.push_back({ base + for_8bit, 0, index, ItemKind::RegExp, false, std::format("re_{}", index) });
        m_items.push_back({ base + for_16bit, 0, has_8bit_alone ? no_regexp : index, ItemKind::RegExp, false, has_8bit_alone ? "re_no_16bit_code" : std::format("re_{}_16bit", index) });
    }
}

void Image::finish_items()
{
    if (m_header.ffi_code.size)
        m_items.push_back({ m_header.ffi_code.offset, 0, 0, ItemKind::FFI, false, "ffi_invoke" });

    // Several regular expressions can share code; the first is as good as any.
    std::ranges::stable_sort(m_items, {}, &CodeItem::code_start);
    auto repeated = std::ranges::unique(m_items, {}, &CodeItem::code_start);
    m_items.erase(repeated.begin(), repeated.end());

    std::vector<uint32_t> copies = m_shared_copies;
    std::ranges::sort(copies);
    for (size_t index = 0; index < m_items.size(); ++index) {
        CodeItem& item = m_items[index];
        uint64_t next = index + 1 < m_items.size() ? m_items[index + 1].code_start : std::numeric_limits<uint64_t>::max();
        auto next_copy = std::ranges::upper_bound(copies, item.code_start);
        uint64_t limit = next_copy == copies.end() ? std::numeric_limits<uint64_t>::max() : *next_copy;
        switch (item.kind) {
        case ItemKind::Function:
            limit = std::min<uint64_t>(limit, m_header.functions_end);
            break;
        case ItemKind::RegExp:
            limit = m_header.executable_size;
            break;
        case ItemKind::Stub:
        case ItemKind::FFI:
            // The image lists the stubs that are looked up by their key. Far more pieces of shared code lie between
            // and behind them, which only compiled code calls, so the next stub in the list is not where one ends.
            continue;
        }
        item.code_end = static_cast<uint32_t>(std::min(next, limit));
    }
}

// ---- What a loader shows -----------------------------------------------------

std::string Image::describe(const CodeItem& item) const
{
    try {
        switch (item.kind) {
        case ItemKind::Function: {
            if (m_function_ids.empty())
                return std::format("fn #{}", item.index);
            uint32_t id = m_function_ids[item.index];
            uint32_t source = source_of(id);
            std::string result = std::format("fn #{} id {}", item.index, id);
            if (source != id)
                result += std::format(" of {}", source);
            uint32_t first_closure = load<uint32_t>(section_offset(Section::ProgramTables, offset_of_closure_functions, 4));
            uint32_t end_of_closures = load<uint32_t>(section_offset(Section::ProgramTables, offset_of_closure_functions + 4, 4));
            result += id < first_closure ? ", body" : id < end_of_closures ? ", closure entry" : ", derived unit";
            result += std::format(", {}", FunctionKind { kind_of(id) }.describe());
            if (std::optional<unsigned> length = length_of(id))
                result += std::format(", length {}", *length);
            if (auto module = m_module_of_source.find(source); module != m_module_of_source.end())
                result += std::format("\nmodule {}", printable(module->second.name));
            else if (std::optional<uint32_t> name = name_of(id))
                result += std::format("\n{}", printable(string(*name).value_or("")));
            return result;
        }
        case ItemKind::Stub: {
            uint64_t row = section_offset(Section::StubAddresses, item.index * size_of_stub_address, size_of_stub_address);
            std::string result = std::format("stub key 0x{:016x}", load<uint64_t>(row));
            if (load<uint32_t>(row + 12))
                result += ", uses the calling convention of functions";
            for (uint32_t copy : m_shared_copies) {
                if (item.code_start < copy)
                    continue;
                if (auto aliases = m_stub_aliases.find(item.code_start - copy); aliases != m_stub_aliases.end() && !aliases->second.empty())
                    return result + "\nalso " + aliases->second;
            }
            return result;
        }
        case ItemKind::RegExp: {
            uint64_t row = item.index * size_of_regexp;
            if (row >= m_header.section(Section::RegExps).size)
                return {};
            row = section_offset(Section::RegExps, row, size_of_regexp);
            std::string result = std::format("/{}/", printable(string(load<uint32_t>(row)).value_or("")));
            uint16_t flags = load<uint16_t>(row + 28);
            for (unsigned flag = 0; flag < 8; ++flag) {
                if (flags >> flag & 1)
                    result += "dgimsuvy"[flag];
            }
            return result;
        }
        case ItemKind::FFI:
            return "invokes a native function; the entries of callbacks follow";
        }
    } catch (const FormatError&) {
    }
    return {};
}

std::vector<Region> Image::regions() const
{
    std::vector<Region> regions;
    // Each region reaches to the next one, so that the padding between them is loaded as well.
    auto begin = [&](std::string name, uint64_t start, bool is_code) {
        if (!regions.empty()) {
            if (regions.back().start == start)
                regions.pop_back();
            else
                regions.back().end = start;
        }
        regions.push_back({ std::move(name), start, m_header.size, is_code });
    };
    begin("header", 0, false);
    for (size_t index = 0; index < section_count; ++index) {
        if (m_header.sections[index].size)
            begin(std::string(section_names[index]), m_header.sections[index].offset, false);
    }

    const uint64_t code = m_header.code_offset;
    struct Part {
        std::string_view name;
        uint64_t start;
        bool exists;
    };
    uint64_t end_of_constants = uint64_t { m_header.constants.offset } + m_header.constants.size;
    bool stubs_lead = std::ranges::find(m_shared_copies, 0u) != m_shared_copies.end() && m_header.shared_code_size;
    uint32_t first_function = m_header.shared_code_size;
    if (auto item = std::ranges::find(m_items, ItemKind::Function, &CodeItem::kind); item != m_items.end())
        first_function = item->code_start;
    std::vector<Part> parts {
        { "stubs", 0, stubs_lead },
        { "functions", stubs_lead ? first_function : 0, m_header.functions_end > 0 },
        { "wasm", m_header.wasm_code.offset, m_header.wasm_code.size > 0 },
        { "ffi", m_header.ffi_code.offset, m_header.ffi_code.size > 0 },
        { "regexp", m_header.regexp_code_offset, m_header.regexp_code_offset < m_header.executable_size },
        { "code_rodata", m_header.executable_size, m_header.executable_size < m_header.code_size },
        { "constants", m_header.constants.offset, m_header.constants.size > 0 },
        { "code_tail", std::max(end_of_constants, m_header.executable_size), std::max(end_of_constants, m_header.executable_size) < m_header.code_size },
    };
    std::erase_if(parts, [](const Part& part) { return !part.exists; });
    std::ranges::stable_sort(parts, {}, &Part::start);
    for (const Part& part : parts)
        begin(std::string(part.name), code + part.start, part.start < m_header.executable_size && part.name != "constants");
    if (regions.back().start == m_header.size)
        regions.pop_back();
    return regions;
}

std::vector<ProgramTable> Image::program_tables() const
{
    std::vector<ProgramTable> result;
    const EngineTables* tables = m_tables;
    for (const EngineTables& known : engine_tables) {
        if (!tables && known.format_version == m_header.format_version)
            tables = &known;
    }
    if (!tables)
        return result;
    try {
        for (unsigned index = 0; index < program_table_count; ++index) {
            Range range = program_table(index);
            // One table lies among the constants behind the code, so the image is the limit and not the section.
            uint64_t offset = uint64_t { m_header.section(Section::ProgramTables).offset } + range.offset;
            if (range.size && offset < m_header.size)
                result.push_back({ offset, range.size, tables->program_tables[index] });
        }
    } catch (const FormatError&) {
        result.clear();
    }
    return result;
}

std::vector<TextRange> Image::texts() const
{
    std::vector<TextRange> ranges;
    auto collect = [&](uint32_t count, auto locate) {
        for (uint32_t i = 0; i < count; ++i) {
            try {
                if (auto range = locate(i); range && range->size)
                    ranges.push_back(*range);
            } catch (const FormatError&) {
                // A damaged record must not hide the rest of the table.
            }
        }
    };
    collect(m_header.end_of_string_headers, [&](uint32_t i) -> std::optional<TextRange> {
        return i ? std::optional(string_of_header(i)) : std::nullopt;
    });
    collect(m_header.string_words, [&](uint32_t i) -> std::optional<TextRange> {
        StringWord word { section_word(Section::Strings, i) };
        return word.has_no_header() ? locate_word(word.bits).range : std::nullopt;
    });
    collect(constant_count(), [&](uint32_t i) { return locate_constant(i).range; });
    std::ranges::sort(ranges, [](const TextRange& a, const TextRange& b) {
        return a.offset != b.offset ? a.offset < b.offset : a.size > b.size;
    });
    uint64_t end = 0;
    std::erase_if(ranges, [&](const TextRange& range) {
        if (range.offset < end)
            return true;
        end = range.offset + range.size;
        return false;
    });
    return ranges;
}

std::span<const std::string_view> Image::runtime_entries() const
{
    return m_tables ? m_tables->entries : std::span<const std::string_view> {};
}

} // namespace bunaot

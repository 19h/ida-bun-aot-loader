#include "aot_image.hpp"

#include "engine.hpp"

#include <algorithm>
#include <bit>
#include <limits>
#include <utility>

namespace bunaot {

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
constexpr uint32_t last_supported_version = 10;

// Offsets in ImageHeader. The engine promises to keep those in front of the options.
constexpr size_t offset_of_sections = 112;
constexpr size_t offset_of_entries_used = Header::offset_of_entries_used;
constexpr size_t stub_frame_kinds = 20;
constexpr size_t size_behind_entries_used = (stub_frame_kinds + 1 + 7) * sizeof(uint32_t);
constexpr uint32_t max_entries_used_words = 4096 / 32;

constexpr uint64_t size_of_string_header = 24;
constexpr uint64_t size_of_string_record = 8;
constexpr uint64_t size_of_stub_address = 16;

// Of the ranges in ProgramTables.
constexpr uint64_t offset_of_ranges = 68;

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
constexpr size_t longest_in_front = 1 << 16;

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
    bool has_identifier_number() const { return bits >> 26 & 1; }
    bool has_no_header() const { return bits >> 27 & 1; }
    bool has_listed_hash() const { return bits >> 29 & 1; }
    bool is_coded() const { return bits >> 31 && !has_listed_hash(); }
    bool is_placed() const { return bits >> 31 && has_listed_hash(); }
};

constexpr std::array<std::string_view, 15> well_known_symbols {
    "asyncDispose", "asyncIterator", "dispose", "hasInstance", "isConcatSpreadable", "iterator", "match", "matchAll",
    "replace", "search", "species", "split", "toPrimitive", "toStringTag", "unscopables",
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
        // Format 10 has no address: the field is unused and the image is always position independent.
        header.address = header.format_version >= 10 ? 0 : load_from<uint64_t>(bytes, 56);
        header.executable_size = load_from<uint64_t>(bytes, 64);
        header.size_of_code_of_start = load_from<uint32_t>(bytes, 76);
        header.target_features = load_from<uint64_t>(bytes, 80);
        header.validates = load_from<uint8_t>(bytes, 88) != 0;
        header.omits_function_source = load_from<uint8_t>(bytes, 89) != 0;
        uint8_t architecture = load_from<uint8_t>(bytes, 90);
        if (architecture > static_cast<uint8_t>(Architecture::X86_64))
            fail("unknown architecture {}", architecture);
        header.architecture = static_cast<Architecture>(architecture);
        header.reference_width = load_from<uint8_t>(bytes, 91);
        header.admitted_code = load_from<uint8_t>(bytes, 92);
        header.image_form = load_from<uint8_t>(bytes, 93);
        header.verifies_fast_path_answers = load_from<uint8_t>(bytes, 94) != 0;
        header.position_independent = header.format_version >= 10 || header.image_form != 0;
        header.size_class_progression = load_from<double>(bytes, 96);
        header.marked_block_cage_shift = load_from<uint32_t>(bytes, 104);

        if (header.size > available)
            fail("the image has {} bytes but the file only {}", header.size, available);
        if (header.code_offset > header.size || header.code_size > header.size - header.code_offset)
            fail("the code lies outside the image");
        if (header.code_offset > std::numeric_limits<uint32_t>::max() || header.code_size > std::numeric_limits<uint32_t>::max())
            fail("the metadata or the code is larger than 4 GB");
        if (header.executable_size > header.code_size)
            fail("the executable part is larger than the code");
        if (header.format_version < 10 && header.address > std::numeric_limits<uint64_t>::max() - header.size)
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
        header.max_regexp_output_size = load_from<uint32_t>(bytes, 340);
        header.functions_end = load_from<uint32_t>(bytes, 344);
        header.code_granule_shift = load_from<uint32_t>(bytes, 348);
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
        uint64_t header_string_size = header.string_records() ? size_of_string_record : size_of_string_header;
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
        if (header.format_version >= 10) {
            const uint64_t start = round_up(header.end_of_identifiers, 4);
            const uint32_t size = header.section(Section::Identifiers).size;
            if (start > size || (size - start) % (2 * sizeof(uint32_t)))
                fail("the section Identifiers does not fit {} identifiers", header.end_of_identifiers);
        }
        return header;
    } catch (const FormatError& error) {
        return std::unexpected(error.what());
    }
}

// ---- Access ----------------------------------------------------------------

std::span<const uint8_t> Image::section(Section id) const
{
    const Range& range = m_header.section(id);
    return bytes().subspan(range.offset, range.size);
}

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

std::expected<Image, std::string> Image::create(std::vector<uint8_t> bytes)
{
    auto header = read_header(bytes, bytes.size());
    if (!header)
        return std::unexpected(header.error());

    Image image;
    image.m_header = *header;
    image.m_bytes = std::move(bytes);
    image.m_bytes.resize(header->size);
    image.attempt("program tables", [&] {
        image.read_tables();
        image.read_closures();
    });
    image.attempt("coded strings", [&] {
        const std::span<const uint8_t> strings = image.section(Section::Strings);
        image.m_coded_strings = { strings.subspan(size_t { header->string_words } * sizeof(uint32_t)), header->coded_texts };
        if (const std::span<const uint8_t> inlined = image.section(Section::InlinedStrings); inlined.size() > sizeof(uint32_t))
            image.m_inlined_strings = { inlined.subspan(sizeof(uint32_t)), load_from<uint32_t>(inlined, 0) };
    });
    image.attempt("function table", [&] { image.read_function_starts(); });
    image.attempt("numbers of the functions", [&] { image.read_function_ids(); });
    return image;
}

// ---- Strings (image/AOTImageText.cpp) ----------------------------------------

std::string Image::text(uint64_t offset, uint64_t length, bool is_16bit) const
{
    std::string result;
    uint64_t start = section_offset(Section::Text, offset, length * (is_16bit ? 2 : 1));
    length = std::min<uint64_t>(length, longest_text);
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

CodedTexts::CodedTexts(std::span<const uint8_t> codes, uint32_t count)
{
    const uint64_t index = count ? prefix_code(codes, text_code_count).short_words : 0;
    const uint64_t words = index < codes.size() ? (codes.size() - index) / sizeof(uint32_t) : 0;
    count = static_cast<uint32_t>(std::min<uint64_t>(count, words * texts_in_group));
    const uint64_t groups = index + (uint64_t { count } + texts_in_group - 1) / texts_in_group * sizeof(uint32_t);
    // Real texts are a few times longer than their codes; endless ones would take forever.
    const size_t most_characters = longest_in_front + codes.size() * 16;
    m_ends.reserve(count);
    m_is_missing.reserve(count);
    size_t characters = 0;
    for (uint32_t first = 0; first < count; first += texts_in_group) {
        const uint32_t end = std::min(first + texts_in_group, count);
        try {
            if (characters > most_characters)
                fail("too many characters");
            PrefixCodeReader reader(codes, groups + load_from<uint32_t>(codes, index + first / texts_in_group * sizeof(uint32_t)));
            std::string text;
            for (uint32_t number = first; number < end; ++number) {
                text.resize(number > first ? std::min<size_t>(reader.read(prefix_code(codes, prefix_length_code)), text.size()) : 0);
                bool is_whole = true;
                uint8_t previous = text.empty() ? 0 : static_cast<uint8_t>(text.back());
                for (;;) {
                    unsigned byte = reader.read(prefix_code(codes, code_by_previous_byte[previous]));
                    if (!byte || byte == end_of_stream)
                        break;
                    if (is_whole = text.size() < longest_in_front; !is_whole)
                        break;
                    previous = static_cast<uint8_t>(byte);
                    text += static_cast<char>(byte);
                }
                characters += text.size();
                m_characters.append(text, 0, Image::longest_text);
                m_ends.push_back(static_cast<uint32_t>(m_characters.size()));
                m_is_missing.push_back(false);
                if (!is_whole)
                    fail("coded text {} is too long", number);
            }
        } catch (const FormatError&) {
            characters += longest_in_front;
        }
        m_ends.resize(end, static_cast<uint32_t>(m_characters.size()));
        m_is_missing.resize(end, true);
    }
}

std::string CodedTexts::text(uint32_t number) const
{
    if (number >= count() || m_is_missing[number])
        fail("cannot read coded text {} of {}", number, count());
    const uint32_t start = number ? m_ends[number - 1] : 0;
    std::string result = m_characters.substr(start, m_ends[number] - start);
    // image/AOTStoredStrings.cpp: since 0 ends a text, a character 0 is an overlong sequence.
    constexpr std::string_view encoded_zero = "\xc0\x80";
    for (size_t at = 0; (at = result.find(encoded_zero, at)) != std::string::npos; ++at)
        result.replace(at, encoded_zero.size(), 1, '\0');
    return result;
}

std::string Image::long_string(uint64_t number, bool is_16bit) const
{
    uint32_t place = section_word(Section::LongStrings, number);
    if (uint32_t length = place & 0xff)
        return text(place >> 8, length, is_16bit);
    return text(section_word(Section::LongStrings, number + 1), section_word(Section::LongStrings, number + 2), is_16bit);
}

std::string Image::string_of_header(uint32_t number) const
{
    if (number >= m_header.end_of_string_headers)
        fail("string header {} of {}", number, m_header.end_of_string_headers);
    if (m_header.string_records()) {
        uint64_t record = section_offset(Section::StringHeaders, number * size_of_string_record, size_of_string_record);
        uint32_t place = load<uint32_t>(record);
        uint32_t flags = load<uint32_t>(record + 4);
        if (!flags)
            return {};
        bool is_16bit = flags >> 24 & 1;
        if (uint32_t length = place & 0xff)
            return text(place >> 8, length, is_16bit);
        return long_string(place >> 8, is_16bit);
    }
    // A WTF::StringImpl: format 8 has refCount, length, characters, hashAndFlags; format 9 has
    // hashAndFlags, refCount, characters, length.
    uint64_t header = section_offset(Section::StringHeaders, number * size_of_string_header, size_of_string_header);
    const bool reordered = m_header.reordered_string_headers();
    uint32_t length = load<uint32_t>(header + (reordered ? 16 : 4));
    if (!length)
        return {};
    uint64_t characters = load<uint64_t>(header + 8) - (m_header.address + m_header.section(Section::Text).offset);
    return text(characters, length, !(load<uint32_t>(header + (reordered ? 0 : 16)) & 4));
}

std::optional<std::string> Image::string(uint32_t id) const
{
    if (id < m_header.end_of_identifiers) {
        if (!id)
            return std::nullopt;
        std::string result = string_of_header(id);
        // The header of a symbol or private name is empty.
        return result.empty() ? text_of_other_key(id).value_or("") : result;
    }
    id -= m_header.end_of_identifiers;
    if (id < m_header.string_words)
        return string_of_word(section_word(Section::Strings, id));
    return m_coded_strings.text(id - m_header.string_words);
}

std::optional<std::string> Image::string_of_word(uint32_t bits) const
{
    StringWord word { bits };
    if (!word.bits)
        return std::nullopt;
    if (!word.has_no_header()) {
        const uint32_t number = word.number();
        if (word.has_identifier_number() && number > 0 && number < m_header.end_of_identifiers)
            return string(number);
        return string_of_header(number);
    }
    if (word.is_placed()) {
        uint32_t place = section_word(Section::StringConstants, word.number());
        return text(place >> 7, place & 127, word.is_16bit());
    }
    if (word.is_coded())
        return m_coded_strings.text(word.number());
    return long_string(word.number(), word.is_16bit());
}

// ---- Property keys (image/AOTImageText.h, PropertyKeyKind) --------------------

KeyKind Image::key_kind(uint32_t id) const
{
    if (id >= m_header.end_of_identifiers)
        return KeyKind::Text;
    unsigned kind = load<uint8_t>(section_offset(Section::Identifiers, id, 1)) & 7;
    return kind > static_cast<unsigned>(KeyKind::RegisteredSymbol) ? KeyKind::Text : static_cast<KeyKind>(kind);
}

// Rows of {number, StringID + 1} behind the kinds, ascending, for the keys that are not plain text.
std::optional<std::string> Image::text_of_other_key(uint32_t id) const
{
    uint64_t start = round_up(m_header.end_of_identifiers, 4);
    uint32_t size = m_header.section(Section::Identifiers).size;
    uint64_t first = 0;
    uint64_t last = size > start ? (size - start) / 8 : 0;
    while (first < last) {
        uint64_t middle = first + (last - first) / 2;
        uint32_t number = section_word(Section::Identifiers, start / 4 + middle * 2);
        if (number == id) {
            uint32_t text = section_word(Section::Identifiers, start / 4 + middle * 2 + 1) - 1;
            // A name of its own would lead back here.
            return text < m_header.end_of_identifiers ? string_of_header(text) : string(text);
        }
        if (number < id)
            first = middle + 1;
        else
            last = middle;
    }
    return std::nullopt;
}

std::string Image::key(uint32_t id) const
{
    if (!id || id >= m_header.end_of_identifiers)
        fail("property key {} of {}", id, m_header.end_of_identifiers);
    switch (key_kind(id)) {
    case KeyKind::Text:
        return string_of_header(id);
    case KeyKind::EnginePrivateName:
        return "@@" + text_of_other_key(id).value_or("?");
    case KeyKind::ModulePrivateName:
        return "@" + text_of_other_key(id).value_or("?");
    case KeyKind::PrivateName:
        return text_of_other_key(id).value_or("#?");
    case KeyKind::WellKnownSymbol: {
        unsigned number = load<uint8_t>(section_offset(Section::Identifiers, id, 1)) >> 3;
        return std::format("Symbol.{}", number < well_known_symbols.size() ? well_known_symbols[number] : "?");
    }
    case KeyKind::CreatedSymbol:
        return std::format("Symbol({})", text_of_other_key(id).value_or(""));
    case KeyKind::RegisteredSymbol:
        return std::format("Symbol.for({})", quoted(text_of_other_key(id).value_or("")));
    }
    return {};
}

std::string Image::access(uint32_t id) const
{
    std::string text = key(id);
    switch (key_kind(id)) {
    case KeyKind::Text:
        return is_identifier(text) ? "." + text : std::format("[{}]", quoted(text));
    case KeyKind::WellKnownSymbol:
    case KeyKind::CreatedSymbol:
    case KeyKind::RegisteredSymbol:
        return std::format("[{}]", printable(text));
    default:
        return "." + printable(text);
    }
}

bool is_identifier(std::string_view text)
{
    if (text.empty() || (text[0] >= '0' && text[0] <= '9'))
        return false;
    return std::ranges::all_of(text, [](unsigned char c) {
        return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || c == '$' || c >= 0x80;
    });
}

// ---- Program tables (object/AOTProgramTables.h) ------------------------------

void Image::read_tables()
{
    const EngineTables* names = nullptr;
    for (const EngineTables& known : engine_tables()) {
        if (known.format_version == m_header.format_version) {
            names = &known;
            break;
        }
        if (!names && known.format_version > m_header.format_version)
            names = &known;
    }
    if (!names)
        fail("no names for format version {}", m_header.format_version);
    std::vector<std::string_view> table_names(names->program_tables.begin(), names->program_tables.end());
    const bool format7 = m_header.format_version == 7 && names->format_version == 7;
    if (format7)
        std::erase(table_names, "staticsLayout"); // The generated names can be from either revision.
    const uint64_t directory_size = offset_of_ranges + table_names.size() * sizeof(Range);
    const uint64_t start = section_offset(Section::ProgramTables, 0, directory_size);
    if (load<uint32_t>(start) != program_tables_magic)
        fail("they have no magic");
    // joinTableParts pads its header to eight bytes with zeroes. Where the later format 7 has four
    // padding bytes, the earlier one has the offset of moduleStartSteps, even when that table is empty.
    const uint64_t section_size = m_header.section(Section::ProgramTables).size;
    const bool older_format7 = format7 && directory_size + 4 <= section_size && load<uint32_t>(start + directory_size);
    if (older_format7) {
        const Range last = load<Range>(section_offset(Section::ProgramTables, directory_size, sizeof(Range)));
        if (last.offset < directory_size + sizeof(Range) || last.offset % 4
            || uint64_t { last.offset } + uint64_t { last.size } * 4 > section_size)
            fail("the format 7 moduleStartSteps range does not fit the program tables");
        const auto runs = std::ranges::find(table_names, "staticsRuns");
        if (runs == table_names.end())
            fail("no staticsRuns in the format 7 directory");
        table_names.insert(runs, "staticsLayout");
    }
    std::vector<Table> tables;
    Range by_hash {};
    for (size_t index = 0; index < table_names.size(); ++index) {
        Range range = load<Range>(start + offset_of_ranges + index * sizeof(Range)); // whose size counts elements
        if (table_names[index] == "identifiersByHash")
            by_hash = range;
        uint64_t offset = start + range.offset;
        if (range.size && offset >= m_header.size)
            fail("table {} is at 0x{:x}", table_names[index], offset);
        // Each element has a byte at least. A count that lies must not make others go through billions of them.
        const uint32_t count = range.size ? static_cast<uint32_t>(std::min<uint64_t>(range.size, m_header.size - offset)) : 0;
        tables.push_back({ offset, count, table_names[index] });
    }
    // Machine code probes this table without testing a bound (image/AOTImage.cpp: hasWellFormedIdentifiersByHash).
    if (m_header.format_version >= 10 && by_hash.size) {
        const uint64_t end = uint64_t { by_hash.offset } + uint64_t { by_hash.size } * sizeof(uint32_t);
        if (by_hash.offset < directory_size || by_hash.offset % alignof(uint32_t) || end > section_size || by_hash.size < 4)
            fail("the table identifiersByHash is not well formed");
        const uint64_t at = start + by_hash.offset;
        const uint32_t slots = load<uint32_t>(at);
        const uint32_t buckets = load<uint32_t>(at + 4);
        const uint32_t number_bits = load<uint32_t>(at + 8);
        const uint32_t others = load<uint32_t>(at + 12);
        const uint64_t displacements = (uint64_t { buckets } + buckets % 2) / 2;
        if (!slots || !std::has_single_bit(buckets) || !number_bits || number_bits >= 32
            || 4 + uint64_t { slots } + displacements + 2 * uint64_t { others } != by_hash.size)
            fail("the table identifiersByHash is not well formed");
    }
    m_tables = std::move(tables);
    m_older_format7_tables = older_format7;
}

void Image::read_closures()
{
    const Table records = table("functionRecordNumbers");
    const uint32_t first = program_word(56);
    const uint32_t end = program_word(60);
    if (records.count)
        element(records, records.count - 1, 1);
    if (first > end || end > records.count)
        fail("closures from {} to {} of {} functions", first, end, records.count);
    m_closures = { first, end };
    m_sources = table("sourceFunctions");
}

Table Image::table(std::string_view name) const
{
    auto found = std::ranges::find(m_tables, name, &Table::name);
    return found != m_tables.end() ? *found : Table { 0, 0, name };
}

uint64_t Image::element(const Table& table, uint64_t index, size_t size) const
{
    if (index >= table.count)
        fail("element {} of program table {}, which has {}", index, table.name, table.count);
    uint64_t offset = table.offset + index * size;
    if (offset > m_bytes.size() || size > m_bytes.size() - offset)
        fail("element {} of program table {} is outside the image", index, table.name);
    return offset;
}

uint32_t Image::program_word(uint64_t offset) const
{
    return load<uint32_t>(section_offset(Section::ProgramTables, offset, sizeof(uint32_t)));
}

uint32_t Image::source_of(uint32_t function) const
{
    if (!m_closures)
        fail("the numbers of the closures are not known");
    const uint32_t first_closure = m_closures->first;
    if (function < first_closure || !m_sources.count)
        return function;

    // AscendingNumberTable: 32 numbers to a group, listed or as the gaps between ones in a bit set of limited length.
    constexpr uint32_t is_listed = 1u << 31;
    constexpr uint32_t longest_span = 512;
    auto word = [&](uint64_t index) { return load<uint32_t>(element(m_sources, index, 4)); };
    uint32_t index = function - first_closure;
    uint32_t entry = index % 32;
    uint32_t base = word(index / 32 * 2);
    uint32_t place = word(index / 32 * 2 + 1);
    if (place & is_listed)
        return word(uint64_t { place & ~is_listed } + entry);
    if (!entry)
        return base;
    uint64_t at = place / 32;
    const uint64_t last = at + longest_span / 32 + 1;
    uint32_t bits = word(at) & ~0u << place % 32;
    uint32_t ones_left = entry;
    while (static_cast<uint32_t>(std::popcount(bits)) < ones_left) {
        ones_left -= std::popcount(bits);
        if (at == last)
            fail("the source of function {} is not where it should be", function);
        bits = word(++at);
    }
    while (--ones_left)
        bits &= bits - 1;
    return base + static_cast<uint32_t>(at * 32 + std::countr_zero(bits) - place) - (entry - 1);
}

FunctionRecord Image::record_of(uint32_t function) const
{
    const Table numbers = table("functionRecordNumbers");
    uint8_t number = load<uint8_t>(element(numbers, function, 1));
    if (number != 0xff)
        return load<FunctionRecord>(element(table("functionRecords"), number, 4));
    const Table unshared = table("unsharedFunctionRecords");
    uint32_t first = 0;
    uint32_t last = unshared.count;
    while (first < last) {
        uint32_t middle = first + (last - first) / 2;
        if (load<uint32_t>(element(unshared, middle, 8)) < function)
            first = middle + 1;
        else
            last = middle;
    }
    uint64_t record = element(unshared, first, 8);
    if (load<uint32_t>(record) != function)
        fail("function {} has no record", function);
    return load<FunctionRecord>(record + 4);
}

std::optional<uint32_t> Image::stated_name_of(uint32_t function) const
{
    const uint32_t source = source_of(function);
    const Table groups = table("functionNameGroups");
    if (!groups.count)
        return std::nullopt;
    uint32_t named = load<uint32_t>(element(groups, source / 32 * 2, 4));
    if (!(named >> source % 32 & 1))
        return std::nullopt;
    uint32_t first = load<uint32_t>(element(groups, source / 32 * 2 + 1, 4));
    return number24(element(table("functionNames"), uint64_t { first } + std::popcount(named & ((1u << source % 32) - 1)), 3));
}

std::string FunctionKind::describe() const
{
    std::string result;
    auto add = [&](bool holds, std::string_view word) {
        if (holds)
            (result += result.empty() ? "" : " ") += word;
    };
    add(is_in_runtime_module(), "runtime");
    add(is_async(), "async");
    add(is_derived_constructor(), "derived");
    add(is_getter(), "getter");
    add(is_setter(), "setter");
    add(is_generator(), "generator");
    if (is_constructor())
        add(true, "class constructor");
    else if (is_commonjs_module())
        add(true, "CommonJS module");
    else if (!is_getter() && !is_setter())
        add(true, is_arrow() ? "arrow" : is_method() ? "method" : "function");
    return result;
}

// ---- Functions (image/AOTImageFormat.h) --------------------------------------

void Image::read_function_starts()
{
    const uint32_t count = m_header.function_count;
    if (!count)
        return;

    // FunctionStarts: a base for 32 functions and 16 bits for each, or a list where 16 bits are too few.
    constexpr uint32_t is_wide = 1u << 31;
    uint64_t groups = (uint64_t { count } + 2) / 2;
    std::vector<uint32_t> starts;
    // Each function has at least the 16 bits of its step: a count that lies about that must not allocate.
    section_offset(Section::FunctionStarts, 0, uint64_t { count } * sizeof(uint16_t));
    starts.reserve(size_t { count } + 1);
    for (uint32_t function = 0; function < count; ++function) {
        uint32_t start = section_word(Section::FunctionStarts, groups + function / 32);
        if (start & is_wide)
            start = section_word(Section::FunctionStarts, groups + (start & ~is_wide) + function % 32);
        else
            start += load<uint16_t>(section_offset(Section::FunctionStarts, function * sizeof(uint16_t), sizeof(uint16_t)));
        if (start >= m_header.functions_end || (!starts.empty() && start <= starts.back()))
            fail("function {} starts at 0x{:x}", function, start);
        starts.push_back(start);
    }
    starts.push_back(m_header.functions_end);
    m_function_starts = std::move(starts);
}

void Image::read_function_ids()
{
    const uint32_t count = m_header.function_count;
    if (!count)
        return;

    // ImageFunctions: the number of a function follows from the last listed one in front of it.
    uint32_t listed_places = section_word(Section::Functions, 0);
    bool has_whole_places = listed_places == std::numeric_limits<uint32_t>::max();
    uint64_t first_group = 3 + (has_whole_places ? uint64_t { count } : (uint64_t { count } + 1) / 2);
    uint64_t numbers = first_group + (uint64_t { count } + 31) / 32 * 3 + (has_whole_places ? 0 : listed_places);
    if (section_word(Section::Functions, 2) != count)
        fail("the function table is of {} functions, not {}", section_word(Section::Functions, 2), count);
    // Each group of 32 has three words, so a count that lies cannot make this allocate much more than there is.
    section_word(Section::Functions, first_group + uint64_t { count - 1 } / 32 * 3);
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
    // Large code has copies of the stubs in between; normally there is one in front.
    std::span<const uint8_t> copies = section(Section::SharedCodeCopies);
    bool has_first_copy = copies.size() >= 4 && !load_from<uint32_t>(copies, 0);
    bool stubs_lead = has_first_copy && m_header.shared_code_size;
    uint32_t first_function = m_function_starts.empty() ? m_header.shared_code_size : m_function_starts.front();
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

uint32_t Image::constant_count() const
{
    return m_header.section(Section::StringConstants).size / 4 - m_header.placed_constants;
}

std::vector<uint32_t> Image::shared_copies() const
{
    const uint64_t count = m_header.section(Section::SharedCodeCopies).size / 4;
    std::vector<uint32_t> result;
    result.reserve(count);
    for (uint64_t index = 0; index < count; ++index) {
        const uint32_t copy = section_word(Section::SharedCodeCopies, index);
        if (uint64_t { copy } + m_header.shared_code_size > m_header.functions_end)
            fail("copy {} of the stubs is at 0x{:x}", index, copy);
        result.push_back(copy);
    }
    return result;
}

namespace {

// The range in section Text that a string describes. `offset` is from its start.
std::optional<TextRange> range_in_text(const Image& image, uint64_t offset, uint64_t length, bool is_16bit)
{
    const Range& section = image.header().section(Section::Text);
    const uint64_t size = length * (is_16bit ? 2 : 1);
    if (!size || offset >= section.size || size > section.size - offset)
        return std::nullopt;
    return TextRange { section.offset + offset, static_cast<uint32_t>(size), is_16bit };
}

} // namespace

std::expected<StringConstant, std::string> Image::string_constant(uint32_t index) const
{
    try {
        if (index >= constant_count())
            fail("string constant {} of {}", index, constant_count());
        const uint64_t word_offset = section_offset(Section::StringConstants, uint64_t { index } * 4, 4);
        const uint32_t bits = section_word(Section::StringConstants, index);
        std::string value;
        std::string_view storage;
        std::optional<TextRange> range;

        auto from_word = [&](uint32_t word_bits) {
            StringWord word { word_bits };
            if (!word.bits)
                fail("missing string word");
            storage = !word.has_no_header() ? "header" : word.is_placed() ? "placed" : word.is_coded() ? "coded" : "long";
            if (!word.has_no_header()) {
                const uint32_t number = word.number();
                if (number >= m_header.end_of_string_headers)
                    fail("string header {} of {}", number, m_header.end_of_string_headers);
                if (m_header.string_records()) {
                    const uint64_t record = section_offset(Section::StringHeaders, number * size_of_string_record, size_of_string_record);
                    const uint32_t place = load<uint32_t>(record);
                    const uint32_t flags = load<uint32_t>(record + 4);
                    const bool is_16bit = flags >> 24 & 1;
                    if (!flags) {
                        value.clear();
                    } else if (const uint32_t length = place & 0xff) {
                        value = text(place >> 8, length, is_16bit);
                        range = range_in_text(*this, place >> 8, length, is_16bit);
                    } else {
                        const uint32_t long_place = section_word(Section::LongStrings, place >> 8);
                        if (const uint32_t length = long_place & 0xff) {
                            value = text(long_place >> 8, length, is_16bit);
                            range = range_in_text(*this, long_place >> 8, length, is_16bit);
                        } else {
                            const uint32_t offset = section_word(Section::LongStrings, uint64_t { place >> 8 } + 1);
                            const uint32_t long_length = section_word(Section::LongStrings, uint64_t { place >> 8 } + 2);
                            value = text(offset, long_length, is_16bit);
                            range = range_in_text(*this, offset, long_length, is_16bit);
                        }
                    }
                } else {
                    const bool reordered = m_header.reordered_string_headers();
                    const uint64_t header = section_offset(Section::StringHeaders, number * size_of_string_header, size_of_string_header);
                    const uint32_t length = load<uint32_t>(header + (reordered ? 16 : 4));
                    const uint64_t characters = load<uint64_t>(header + 8) - (m_header.address + m_header.section(Section::Text).offset);
                    const bool is_16bit = !(load<uint32_t>(header + (reordered ? 0 : 16)) & 4);
                    if (!length) {
                        value.clear();
                    } else {
                        value = text(characters, length, is_16bit);
                        range = range_in_text(*this, characters, length, is_16bit);
                    }
                }
                return;
            }
            if (word.is_placed()) {
                const uint32_t number = word.number();
                if (number >= m_header.placed_constants)
                    fail("placed string {} of {}", number, m_header.placed_constants);
                const uint32_t place = section_word(Section::StringConstants, number);
                const uint32_t length = place & 127;
                value = text(place >> 7, length, word.is_16bit());
                range = range_in_text(*this, place >> 7, length, word.is_16bit());
                return;
            }
            if (word.is_coded()) {
                value = coded_strings().text(word.number());
                return;
            }
            const uint32_t place = section_word(Section::LongStrings, word.number());
            if (const uint32_t length = place & 0xff) {
                value = text(place >> 8, length, word.is_16bit());
                range = range_in_text(*this, place >> 8, length, word.is_16bit());
            } else {
                const uint32_t offset = section_word(Section::LongStrings, uint64_t { word.number() } + 1);
                const uint32_t long_length = section_word(Section::LongStrings, uint64_t { word.number() } + 2);
                value = text(offset, long_length, word.is_16bit());
                range = range_in_text(*this, offset, long_length, word.is_16bit());
            }
        };

        if (index >= m_header.placed_constants) {
            from_word(bits);
        } else {
            const uint32_t length = bits & 127;
            if (length < 2)
                fail("invalid placed string length {}", length);
            storage = "placed";
            value = text(bits >> 7, length, false);
            range = range_in_text(*this, bits >> 7, length, false);
        }
        return StringConstant { std::move(value), storage, word_offset, range };
    } catch (const FormatError& error) {
        return std::unexpected(error.what());
    }
}

std::expected<StringHeaderInfo, std::string> Image::string_header(uint32_t id) const
{
    try {
        if (id >= m_header.end_of_string_headers)
            fail("string header {} of {}", id, m_header.end_of_string_headers);
        StringHeaderInfo result {};
        if (m_header.string_records()) {
            const uint64_t record = section_offset(Section::StringHeaders, uint64_t { id } * size_of_string_record, size_of_string_record);
            const uint32_t place = load<uint32_t>(record);
            result.flags = load<uint32_t>(record + 4);
            result.is_16bit = result.flags >> 24 & 1;
            if (!result.flags)
                return result;
            // Format 10 materializes atoms from the records of text identifiers. Symbols resolve through the runtime.
            result.is_atom = m_header.format_version >= 10
                ? id != 0 && id < m_header.end_of_identifiers && key_kind(id) == KeyKind::Text
                : (result.flags >> 25 & 1);
            if (const uint32_t length = place & 0xff) {
                result.value = text(place >> 8, length, result.is_16bit);
                result.range = range_in_text(*this, place >> 8, length, result.is_16bit);
                return result;
            }
            const uint32_t long_place = section_word(Section::LongStrings, place >> 8);
            if (const uint32_t length = long_place & 0xff) {
                result.value = text(long_place >> 8, length, result.is_16bit);
                result.range = range_in_text(*this, long_place >> 8, length, result.is_16bit);
            } else {
                const uint32_t offset = section_word(Section::LongStrings, uint64_t { place >> 8 } + 1);
                const uint32_t long_length = section_word(Section::LongStrings, uint64_t { place >> 8 } + 2);
                result.value = text(offset, long_length, result.is_16bit);
                result.range = range_in_text(*this, offset, long_length, result.is_16bit);
            }
            return result;
        }
        const bool reordered = m_header.reordered_string_headers();
        const uint64_t header = section_offset(Section::StringHeaders, uint64_t { id } * size_of_string_header, size_of_string_header);
        result.flags = load<uint32_t>(header + (reordered ? 0 : 16));
        result.is_16bit = !(result.flags & 4);
        result.is_atom = result.flags & 0x10;
        result.is_symbol = result.flags & 0x20;
        const uint32_t length = load<uint32_t>(header + (reordered ? 16 : 4));
        if (!length)
            return result;
        const uint64_t characters = load<uint64_t>(header + 8) - (m_header.address + m_header.section(Section::Text).offset);
        result.value = text(characters, length, result.is_16bit);
        result.range = range_in_text(*this, characters, length, result.is_16bit);
        return result;
    } catch (const FormatError& error) {
        return std::unexpected(error.what());
    }
}

std::vector<TextRange> Image::texts() const
{
    const Range& section = m_header.section(Section::Text);
    std::vector<TextRange> ranges;
    auto add = [&](uint64_t offset, uint64_t length, bool is_16bit) {
        uint64_t size = length * (is_16bit ? 2 : 1);
        if (size && offset < section.size && size <= section.size - offset)
            ranges.push_back({ section.offset + offset, static_cast<uint32_t>(size), is_16bit });
    };
    auto add_long = [&](uint64_t number, bool is_16bit) {
        uint32_t place = section_word(Section::LongStrings, number);
        if (uint32_t length = place & 0xff)
            add(place >> 8, length, is_16bit);
        else
            add(section_word(Section::LongStrings, number + 1), section_word(Section::LongStrings, number + 2), is_16bit);
    };
    try {
        for (uint64_t number = 1; number < m_header.end_of_string_headers; ++number) {
            if (m_header.string_records()) {
                uint64_t record = section_offset(Section::StringHeaders, number * size_of_string_record, size_of_string_record);
                uint32_t place = load<uint32_t>(record);
                bool is_16bit = load<uint32_t>(record + 4) >> 24 & 1;
                if (!load<uint32_t>(record + 4))
                    continue;
                if (place & 0xff)
                    add(place >> 8, place & 0xff, is_16bit);
                else
                    add_long(place >> 8, is_16bit);
                continue;
            }
            const bool reordered = m_header.reordered_string_headers();
            uint64_t header = section_offset(Section::StringHeaders, number * size_of_string_header, size_of_string_header);
            add(load<uint64_t>(header + 8) - (m_header.address + section.offset), load<uint32_t>(header + (reordered ? 16 : 4)),
                !(load<uint32_t>(header + (reordered ? 0 : 16)) & 4));
        }
        for (uint32_t index = 0; index < m_header.string_words; ++index) {
            StringWord word { section_word(Section::Strings, index) };
            if (!word.bits || !word.has_no_header())
                continue;
            if (word.is_placed()) {
                uint32_t place = section_word(Section::StringConstants, word.number());
                add(place >> 7, place & 127, word.is_16bit());
            } else if (!word.is_coded())
                add_long(word.number(), word.is_16bit());
        }
    } catch (const FormatError&) {
        // What was found so far is still right.
    }
    auto sort_without_overlaps = [](std::vector<TextRange>& texts) {
        std::ranges::sort(texts, [](const TextRange& a, const TextRange& b) {
            return a.offset != b.offset ? a.offset < b.offset : a.size > b.size;
        });
        uint64_t end = 0;
        std::erase_if(texts, [&](const TextRange& text) {
            if (text.offset < end)
                return true;
            end = text.offset + text.size;
            return false;
        });
    };
    sort_without_overlaps(ranges);

    // Constants of the code that have no StringID: {length:7, place:25} each, then words like those of section Strings.
    // They can be parts of the others, which have the older rights.
    std::vector<TextRange> strings = std::exchange(ranges, {});
    const uint64_t rows = m_header.section(Section::StringConstants).size / sizeof(uint32_t);
    for (uint64_t row = 0; row < rows; ++row) {
        const uint32_t word = section_word(Section::StringConstants, row);
        if (row < m_header.placed_constants) {
            add(word >> 7, word & 127, false);
            continue;
        }
        StringWord string { word };
        if (!string.bits || !string.has_no_header())
            continue; // a header, which is in the list above
        if (string.is_placed()) {
            const uint32_t place = section_word(Section::StringConstants, string.number());
            add(place >> 7, place & 127, string.is_16bit());
        } else if (!string.is_coded()) {
            add_long(string.number(), string.is_16bit());
        }
    }
    sort_without_overlaps(ranges);
    std::erase_if(ranges, [&](const TextRange& text) {
        auto next = std::ranges::lower_bound(strings, text.offset, {}, &TextRange::offset);
        return (next != strings.end() && next->offset < text.offset + text.size)
            || (next != strings.begin() && std::prev(next)->offset + std::prev(next)->size > text.offset);
    });
    ranges.insert(ranges.end(), strings.begin(), strings.end());
    std::ranges::sort(ranges, {}, &TextRange::offset);
    return ranges;
}

} // namespace bunaot

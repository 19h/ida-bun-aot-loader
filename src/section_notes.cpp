#include "section_notes.hpp"

#include "numbers.hpp"
#include "prefix_code.hpp"
#include "support.hpp"

#include <algorithm>
#include <bit>
#include <array>
#include <format>
#include <ranges>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace bunaot {

namespace {

std::string_view kind_name(KeyKind kind)
{
    switch (kind) {
    case KeyKind::Text: return "text";
    case KeyKind::EnginePrivateName: return "engine private name";
    case KeyKind::PrivateName: return "private name";
    case KeyKind::WellKnownSymbol: return "well-known symbol";
    case KeyKind::CreatedSymbol: return "created symbol";
    case KeyKind::ModulePrivateName: return "module private name";
    case KeyKind::RegisteredSymbol: return "registered symbol";
    }
    return "key";
}

std::string name_piece(std::string_view text, size_t longest = 32)
{
    std::string result = part_of_name(text);
    if (result.size() > longest)
        result.resize(longest);
    return result;
}

} // namespace

SectionNotes::SectionNotes(const Image& image, const InstanceLayout& instance, const Objects& objects)
    : m_image(image)
    , m_instance(instance)
    , m_objects(objects)
{
}

void SectionNotes::annotate(Annotations& notes) const
{
    std::unordered_set<uint64_t> named;
    std::unordered_set<uint64_t> data_at;
    named.reserve(notes.names.size());
    data_at.reserve(notes.data.size());
    for (const DataName& name : notes.names)
        named.insert(name.at);
    for (const DataItem& item : notes.data)
        data_at.insert(item.at);
    auto add_name = [&](uint64_t at, std::string name) {
        if (!name.empty() && named.insert(at).second)
            notes.names.push_back({ at, std::move(name) });
    };
    auto add_section = [&](Section id, std::string_view type, std::string_view name, bool data) {
        const Range& range = m_image.header().section(id);
        if (!range.size)
            return;
        add_name(range.offset, std::format("aot_{}", name));
        if (data && !type.empty() && !data_at.contains(range.offset)) {
            notes.data.push_back({ range.offset, type, range.size });
            data_at.insert(range.offset);
        }
    };
    auto isolated = [&](auto&& pass) {
        try {
            pass();
        } catch (const FormatError&) {
            // A malformed table must not take the annotations of the others with it.
        }
    };
    isolated([&] { annotate_header(notes); });
    isolated([&] { annotate_string_headers(notes); });
    isolated([&] { annotate_string_words(notes); });
    isolated([&] { annotate_long_strings(notes); });
    isolated([&] { annotate_string_constants(notes); });
    isolated([&] { annotate_identifiers(notes); });
    isolated([&] { annotate_names_of_sites(notes); });
    isolated([&] { annotate_frames(notes); });
    isolated([&] { annotate_field_table(notes); });
    isolated([&] { annotate_identifier_tables(notes); });
    isolated([&] { annotate_allocation_tables(notes); });
    isolated([&] { annotate_object_tables(notes); });
    isolated([&] { annotate_position_and_fault_tables(notes); });
    // The readers own most section arrays; the positions, fault sites and side tables are byte streams that none of
    // them types.
    add_section(Section::Positions, "byte", "Positions", true);
    add_section(Section::FaultSites, "byte", "FaultSites", true);
    add_section(Section::SideTables, "byte", "SideTables", true);
    add_section(Section::RegExps, "", "RegExps", false);
    add_section(Section::RegExpHashes, "", "RegExpHashes", false);
    add_section(Section::RegExpDetails, "", "RegExpDetails", false);
    add_section(Section::WebAssemblyDirectory, "", "WebAssemblyDirectory", false);
    add_section(Section::InlinedStrings, "", "InlinedStrings", false);
    add_section(Section::StubReturnSites, "", "StubReturnSites", false);
}


namespace {

std::string_view image_flag_name(unsigned bit)
{
    static constexpr std::array<std::string_view, 15> names {
        "obfuscated", "admits unknown JavaScript", "loads modules by name", "allows library source",
        "shows ways between module objects", "loads code outside image", "built with library", "shows entries of require cache",
        "runs entry points again", "lets global object go", "sets main module path", "has reloadable modules",
        "refuses originals beside mocks", "records order", "takes names from tables",
    };
    return bit < names.size() ? names[bit] : "?";
}

} // namespace

void SectionNotes::annotate_header(Annotations& notes) const
{
    const Header& header = m_image.header();
    const std::span<const uint8_t> bytes = m_image.bytes();
    auto comment_at = [&](uint64_t at, std::string text) { notes.comment(at, Topic::Data, std::move(text)); };
    comment_at(0, std::format("BUNAOT01 image, format {}, {} bytes, code at 0x{:x} of {} bytes", header.format_version,
                    header.size, header.code_offset, header.code_size));
    const uint64_t header_address = load_from<uint64_t>(bytes, 56);
    comment_at(32, std::format("image size 0x{:x}, code offset 0x{:x}, code size 0x{:x}, {} 0x{:x}", header.size,
                    header.code_offset, header.code_size, header.format_version >= 10 ? "unused" : "address", header_address));
    comment_at(72, std::format("format version {}", header.format_version));
    const uint64_t target_features = header.size >= 88 ? load_from<uint64_t>(bytes, 80) : 0;
    comment_at(80, std::format("target CPU features 0x{:x}", target_features));
    if (header.size >= 96) {
        const uint8_t validates = load_from<uint8_t>(bytes, 88);
        const uint8_t omits = load_from<uint8_t>(bytes, 89);
        const uint8_t architecture = load_from<uint8_t>(bytes, 90);
        const uint8_t reference_width = load_from<uint8_t>(bytes, 91);
        const uint8_t admitted = load_from<uint8_t>(bytes, 92);
        const uint8_t image_form = load_from<uint8_t>(bytes, 93);
        const uint8_t verifies = load_from<uint8_t>(bytes, 94);
        comment_at(88, std::format("recorded options: validates={}, omits function source={}, architecture={}, "
                                   "reference width={} ({}), admitted code=0x{:x}, image form={}, verifies fast path answers={}",
                        bool(validates), bool(omits), architecture, reference_width, reference_width ? "wide" : "narrow",
                        admitted, header.format_version >= 10 ? std::string("unused") : std::to_string(image_form), bool(verifies)));
        if (header.format_version >= 10)
            comment_at(93, "unused in format 10");
        else
            comment_at(93, std::format("image form {}", image_form));
    }
    for (size_t index = 0; index < section_count; ++index) {
        const Range& range = header.section(static_cast<Section>(index));
        if (!range.size)
            continue;
        comment_at(112 + index * sizeof(Range),
            std::format("section {}: offset 0x{:x}, size 0x{:x} ({})", section_names[index], range.offset, range.size,
                range.size));
    }
    std::string flags;
    for (unsigned bit = 0; bit < 15; ++bit) {
        if (header.flags >> bit & 1) {
            if (!flags.empty())
                flags += ", ";
            flags += image_flag_name(bit);
        }
    }
    comment_at(384, flags.empty() ? std::format("image flags 0x{:08x}", header.flags)
                                  : std::format("image flags 0x{:08x}: {}", header.flags, flags));
    if (const uint32_t words = header.entries_used_words; words) {
        const uint64_t at = 388 + uint64_t { words } * 4;
        comment_at(388, std::format("runtime entries used: {} words of bits behind", words));
        comment_at(at, std::format("runtime counts: {} stubs found by key, {} shapes, {} closure numbers, {} identifiers, {} string "
                                   "headers, {} string words, {} coded texts, {} placed constants",
                         header.stubs_found_by_key, header.last_shape, header.end_of_closure_numbers, header.end_of_identifiers,
                         header.end_of_string_headers, header.string_words, header.coded_texts, header.placed_constants));
    }
    const Range& tables = header.section(Section::ProgramTables);
    if (tables.size >= 68) {
        auto word = [&](uint64_t offset) { return m_image.load<uint32_t>(tables.offset + offset); };
        try {
            comment_at(tables.offset, std::format("AOTProgramTables magic 0x{:08x}, flags 0x{:08x}, {} shapes", word(0),
                            word(4), word(28)));
            comment_at(tables.offset + 4, std::format("program table flags 0x{:08x}", word(4)));
            comment_at(tables.offset + 8, std::format("instance sizes: statics {}, string cells {}, global bindings {}, site caches {}, method table {}",
                            word(8), word(12), word(16), word(20), word(24)));
            comment_at(tables.offset + 28, std::format("{} shapes, {} first environment shape, {} layout indices", word(28),
                            word(32), word(36)));
            comment_at(tables.offset + 40, std::format("field table: {} rows, {} columns", word(40), word(44)));
            comment_at(tables.offset + 48, std::format("{} closure cells, type numbers shifted by {}", word(48), word(52)));
            comment_at(tables.offset + 56, std::format("closure functions: first {}, end {}, {} omitted words", word(56),
                            word(60), word(64)));
        } catch (const FormatError&) {
        }
    }
}

void SectionNotes::annotate_string_words(Annotations& notes) const
{
    const Range& section = m_image.header().section(Section::Strings);
    const uint32_t words = std::min<uint32_t>(m_image.header().string_words, section.size / 4);
    if (!words)
        return;
    const uint64_t first_id = m_image.header().end_of_identifiers;
    for (uint32_t index = 0; index < words; ++index) {
        const uint32_t bits = m_image.section_word(Section::Strings, index);
        std::optional<std::string> text;
        try {
            text = m_image.string_of_word(bits);
        } catch (const FormatError&) {
            text = std::nullopt;
        }
        const uint64_t row = section.offset + uint64_t { index } * 4;
        const uint32_t number = bits & 0xffffff;
        const bool is_16bit = bits >> 24 & 1;
        const bool has_no_header = bits >> 27 & 1;
        const bool atom = bits >> 25 & 1;
        const bool identifier = bits >> 26 & 1;
        const bool listed = bits >> 29 & 1;
        const bool coded = bits >> 31 && !listed;
        const bool placed = bits >> 31 && listed;
        if (!text) {
            notes.comment(row, Topic::Data, std::format("StringID 0x{:x} (unreadable)", first_id + index));
            continue;
        }
        std::string line = std::format("StringID 0x{:x}: {}", first_id + index, quoted(*text, 160));
        if (is_16bit)
            line += " [UTF-16]";
        if (atom)
            line += " [atom]";
        if (identifier)
            line += " [identifier]";
        if (!has_no_header)
            line += std::format(" [StringHeaders 0x{:x}]", number);
        else if (placed)
            line += std::format(" [StringConstants 0x{:x}]", number);
        else if (coded)
            line += " [coded]";
        else
            line += std::format(" [LongStrings 0x{:x}]", number);
        notes.comment(row, Topic::Data, std::move(line));
        const std::string piece = name_piece(*text);
        notes.names.push_back({ row, piece.empty() ? std::format("str_{:x}", first_id + index)
                                                   : std::format("str_{:x}_{}", first_id + index, piece) });
        if (!has_no_header) {
            const Range& headers = m_image.header().section(Section::StringHeaders);
            const uint64_t row_size = m_image.header().end_of_string_headers && headers.size
                ? headers.size / m_image.header().end_of_string_headers
                : 0;
            if (number < m_image.header().end_of_string_headers && row_size)
                notes.references.push_back({ row, headers.offset + uint64_t { number } * row_size, ReferenceKind::Data });
        } else if (placed && number < m_image.header().placed_constants) {
            notes.references.push_back(
                { row, m_image.header().section(Section::StringConstants).offset + uint64_t { number } * 4, ReferenceKind::Data });
        } else if (!coded) {
            const uint64_t at = uint64_t { number } * 4;
            if (at + 4 <= m_image.header().section(Section::LongStrings).size)
                notes.references.push_back({ row, m_image.header().section(Section::LongStrings).offset + at, ReferenceKind::Data });
        }
    }
}

void SectionNotes::annotate_long_strings(Annotations& notes) const
{
    const Header& header = m_image.header();
    const Range& section = header.section(Section::LongStrings);
    const Range& text_section = header.section(Section::Text);
    const uint32_t words = section.size / 4;
    // A long-string word has no bit for its width; the StringWord that points at it does.
    std::unordered_map<uint32_t, bool> is_16bit;
    auto note_width = [&](uint32_t bits) {
        const bool has_no_header = bits >> 27 & 1;
        const bool listed = bits >> 29 & 1;
        const bool coded = bits >> 31 && !listed;
        const bool placed = bits >> 31 && listed;
        if (has_no_header && !coded && !placed)
            is_16bit.try_emplace(bits & 0xffffff, bool(bits >> 24 & 1));
    };
    const Range& strings = header.section(Section::Strings);
    for (uint32_t index = 0; index < std::min<uint32_t>(header.string_words, strings.size / 4); ++index)
        note_width(m_image.section_word(Section::Strings, index));
    const Range& constants_section = header.section(Section::StringConstants);
    const uint64_t rows = constants_section.size / 4;
    const uint64_t placed_rows = std::min<uint64_t>(header.placed_constants, rows);
    for (uint64_t row = placed_rows; row < rows - placed_rows; ++row)
        note_width(m_image.load<uint32_t>(constants_section.offset + row * 4));

    for (uint32_t index = 0; index < words;) {
        const uint32_t first = m_image.section_word(Section::LongStrings, index);
        uint32_t offset = 0;
        uint32_t length = 0;
        uint32_t step = 1;
        if (const uint32_t compact = first & 0xff) {
            offset = first >> 8;
            length = compact;
        } else if (index + 2 < words) {
            offset = m_image.section_word(Section::LongStrings, index + 1);
            length = m_image.section_word(Section::LongStrings, index + 2);
            step = 3;
        } else {
            break;
        }
        const bool wide = is_16bit.contains(index) && is_16bit[index];
        const uint64_t row = section.offset + uint64_t { index } * 4;
        std::string line = std::format("long string at word 0x{:x}: Text+0x{:x}, {} characters{}", index, offset, length,
            wide ? " [UTF-16]" : "");
        const uint64_t bytes = uint64_t { length } * (wide ? 2 : 1);
        if (length && offset < text_section.size && bytes <= text_section.size - offset) {
            try {
                line += " " + quoted(m_image.text(offset, length, wide), 120);
            } catch (const FormatError&) {
            }
            notes.references.push_back({ row, text_section.offset + offset, ReferenceKind::Data });
        }
        notes.comment(row, Topic::Data, std::move(line));
        notes.names.push_back({ row, std::format("longstr_{:x}", index) });
        index += step;
    }
}

void SectionNotes::annotate_string_headers(Annotations& notes) const
{
    const Range& section = m_image.header().section(Section::StringHeaders);
    const uint32_t end = m_image.header().end_of_string_headers;
    if (!section.size || !end)
        return;
    const uint32_t row_size = section.size / end;
    if (row_size != 8 && row_size != 24)
        return;
    for (uint32_t id = 1; id < end; ++id) {
        const std::expected<StringHeaderInfo, std::string> info = m_image.string_header(id);
        if (!info)
            continue;
        const uint64_t place = section.offset + uint64_t { id } * row_size;
        KeyKind kind = KeyKind::Text;
        try {
            kind = m_image.key_kind(id);
        } catch (const FormatError&) {
            continue;
        }
        if (kind == KeyKind::Text) {
            std::string line = info->value.empty() ? std::format("StringHeader 0x{:x} (empty)", id)
                                                   : std::format("StringHeader 0x{:x} {}", id, quoted(info->value, 200));
            if (info->is_16bit)
                line += " [UTF-16]";
            if (info->is_atom)
                line += " [atom]";
            if (info->is_symbol)
                line += " [symbol]";
            notes.comment(place, Topic::Data, std::move(line));
            if (info->range)
                notes.references.push_back({ place, info->range->offset, ReferenceKind::Data });
        } else {
            std::string key;
            try {
                key = m_image.key(id);
            } catch (const FormatError&) {
                key = "?";
            }
            std::string line = std::format("StringHeader 0x{:x} {} [{}]", id, printable(key, 200), kind_name(kind));
            if (!info->value.empty() && info->value != key)
                line += " " + quoted(info->value, 120);
            if (info->is_atom)
                line += " [atom]";
            if (info->is_symbol)
                line += " [symbol]";
            notes.comment(place, Topic::Data, std::move(line));
            if (info->range)
                notes.references.push_back({ place, info->range->offset, ReferenceKind::Data });
        }
    }
}

void SectionNotes::annotate_identifiers(Annotations& notes) const
{
    const Range& section = m_image.header().section(Section::Identifiers);
    const uint64_t end = std::min<uint64_t>(m_image.header().end_of_identifiers, section.size);
    if (!section.size)
        return;
    if (end) {
        notes.names.push_back({ section.offset, "aot_Identifiers" });
        notes.data.push_back({ section.offset, "AOTIdentifierByte", static_cast<uint32_t>(end) });
        for (uint32_t id = 1; id < end; ++id) {
            KeyKind kind = KeyKind::Text;
            std::string key;
            try {
                kind = m_image.key_kind(id);
                key = m_image.key(id);
            } catch (const FormatError&) {
                continue;
            }
            std::string line = kind == KeyKind::Text
                ? (key.empty() ? std::format("StringID 0x{:x} (empty)", id)
                               : std::format("StringID 0x{:x} {}", id, quoted(key, 200)))
                : std::format("StringID 0x{:x} {} [{}]", id, printable(key, 200), kind_name(kind));
            notes.comment(section.offset + id, Topic::Data, std::move(line));
        }
    }
    const uint64_t start = round_up(end, 4);
    if (section.size > start && (section.size - start) / 8) {
        const uint32_t count = static_cast<uint32_t>((section.size - start) / 8);
        const uint64_t other = section.offset + start;
        notes.names.push_back({ other, "aot_OtherIdentifiers" });
        notes.data.push_back({ other, "AOTOtherIdentifier", count });
        const Range& headers = m_image.header().section(Section::StringHeaders);
        const uint64_t header_row_size = m_image.header().end_of_string_headers && !headers.size
            ? 0
            : headers.size / std::max<uint32_t>(1, m_image.header().end_of_string_headers);
        for (uint32_t index = 0; index < count; ++index) {
            const uint64_t row = m_image.section_offset(Section::Identifiers, start + uint64_t { index } * 8, 8);
            const uint32_t number = m_image.load<uint32_t>(row);
            const uint32_t text = m_image.load<uint32_t>(row + 4);
            std::string key = "?";
            try {
                key = m_image.key(number);
            } catch (const FormatError&) {
            }
            notes.comment(row, Topic::Data,
                std::format("StringID 0x{:x} {} [text StringID 0x{:x}]", number, printable(key, 200), text ? text - 1 : 0));
            if (number < m_image.header().end_of_string_headers && header_row_size)
                notes.references.push_back({ row, headers.offset + uint64_t { number } * header_row_size, ReferenceKind::Data });
        }
    }
}

void SectionNotes::annotate_string_constants(Annotations& notes) const
{
    const Range& section = m_image.header().section(Section::StringConstants);
    const uint64_t rows = section.size / sizeof(uint32_t);
    const uint64_t placed = std::min<uint64_t>(m_image.header().placed_constants, rows);
    if (!rows)
        return;
    if (placed) {
        notes.names.push_back({ section.offset, "aot_StringConstants_placed" });
        notes.data.push_back({ section.offset, "AOTPlacedString", static_cast<uint32_t>(placed) });
    }
    if (rows > placed * 2) {
        const uint64_t middle = section.offset + placed * 4;
        const uint32_t count = static_cast<uint32_t>(rows - placed * 2);
        notes.names.push_back({ middle, "aot_StringConstants_words" });
        notes.data.push_back({ middle, "AOTStringWord", count });
    }
    if (placed) {
        const uint64_t hashes = section.offset + (rows - placed) * 4;
        notes.names.push_back({ hashes, "aot_StringConstants_hashes" });
        notes.data.push_back({ hashes, "dword", static_cast<uint32_t>(placed) });
    }
    const uint32_t constants = m_image.constant_count();
    for (uint32_t index = 0; index < constants; ++index) {
        const uint64_t row = m_image.section_offset(Section::StringConstants, uint64_t { index } * 4, 4);
        const std::expected<StringConstant, std::string> constant = m_image.string_constant(index);
        if (!constant) {
            notes.comment(row, Topic::Data, std::format("StringConstant[{}] unreadable: {}", index, constant.error()));
            continue;
        }
        std::string line = std::format("StringConstant[{}]", index);
        if (constant->storage != "header")
            line += std::format(" ({})", constant->storage);
        line += " ";
        line += constant->value.empty() ? "(empty)" : quoted(constant->value, 240);
        notes.comment(row, Topic::Data, std::move(line));
        const std::string piece = name_piece(constant->value);
        notes.names.push_back({ row, piece.empty() ? std::format("strconst_{}", index)
                                                   : std::format("strconst_{}_{}", index, piece) });
        if (constant->range)
            notes.references.push_back({ row, constant->range->offset, ReferenceKind::Data });
    }
    for (uint32_t index = 0; index < placed; ++index) {
        const uint64_t row = section.offset + (rows - placed + index) * 4;
        const uint32_t hash = m_image.load<uint32_t>(row);
        notes.comment(row, Topic::Data, std::format("hash of StringConstant[{}]: 0x{:08x}", index, hash));
        notes.names.push_back({ row, std::format("strhash_{}", index) });
        if (index < rows - placed)
            notes.references.push_back({ row, section.offset + uint64_t { index } * 4, ReferenceKind::Data });
    }
}

void SectionNotes::annotate_names_of_sites(Annotations& notes) const
{
    const Range& section = m_image.header().section(Section::NamesOfSites);
    if (!section.size || !m_instance.site_caches)
        return;
    const Range& headers = m_image.header().section(Section::StringHeaders);
    const uint64_t header_row_size = headers.size && m_image.header().end_of_string_headers
        ? headers.size / m_image.header().end_of_string_headers
        : 0;
    for (uint32_t site = 0; site < m_instance.site_caches && uint64_t { site } * 2 + 2 <= section.size;) {
        const uint64_t row = section.offset + uint64_t { site } * 2;
        const uint16_t half = m_image.load<uint16_t>(row);
        uint32_t key = half;
        uint32_t slots = 1;
        if (half == 0xffff && uint64_t { site + 2 } * 2 + 2 <= section.size) {
            key = m_image.load<uint16_t>(row + 2) | uint32_t { m_image.load<uint16_t>(row + 4) } << 16;
            slots = 3;
        }
        site += slots;
        if (!key || key >= m_image.header().end_of_identifiers)
            continue;
        std::string access;
        try {
            access = m_image.access(key);
        } catch (const FormatError&) {
            access = "?";
        }
        notes.comment(row, Topic::Data,
            std::format("site name{}: {}", slots > 1 ? " (wide)" : "", printable(access, 200)));
        if (key < m_image.header().end_of_string_headers && header_row_size)
            notes.references.push_back({ row, headers.offset + uint64_t { key } * header_row_size, ReferenceKind::Data });
    }
}

void SectionNotes::annotate_frames(Annotations& notes) const
{
    const Range& section = m_image.header().section(Section::Frames);
    const uint32_t count = section.size / 8;
    for (uint32_t index = 0; index < count; ++index) {
        const uint64_t row = m_image.section_offset(Section::Frames, uint64_t { index } * 8, 8);
        const uint32_t saved = m_image.load<uint32_t>(row);
        const uint16_t start = m_image.load<uint16_t>(row + 4);
        const uint16_t size = m_image.load<uint16_t>(row + 6);
        notes.comment(row, Topic::Data,
            std::format("frame {}: saves registers 0x{:x} from slot {}, size {} bytes", index, saved, start,
                uint32_t { size } * 16));
    }
}


void SectionNotes::annotate_field_table(Annotations& notes) const
{
    const Table field_table = m_image.table("fieldTable");
    const Table record_indices = m_image.table("fieldRecordIndices");
    if (!field_table.count)
        return;
    uint32_t rows = 0;
    try {
        rows = m_image.program_word(40);
    } catch (const FormatError&) {
        return;
    }
    if (!rows || rows >= field_table.count || rows != m_image.program_word(40))
        return;
    const uint64_t entries = field_table.count - rows;
    const Range& headers = m_image.header().section(Section::StringHeaders);
    const uint64_t header_row = m_image.header().end_of_string_headers && headers.size
        ? headers.size / m_image.header().end_of_string_headers
        : 0;
    std::unordered_map<uint32_t, uint32_t> shape_of_row;
    for (const Layout& layout : m_objects.layouts()) {
        if (!layout.shape || layout.shape > rows)
            continue;
        try {
            const uint32_t first = m_image.load<uint32_t>(m_image.element(field_table, rows - layout.shape, 4));
            if (first && !shape_of_row.contains(first))
                shape_of_row.emplace(first, layout.shape);
            if (first && layout.shape <= rows) {
                const uint64_t at = m_image.element(field_table, rows - layout.shape, 4);
                notes.comment(at, Topic::Data,
                    std::format("row of shape {} ({}): field table entries from {}", layout.shape,
                        printable(m_objects.label(layout.shape), 80), first));
            }
        } catch (const FormatError&) {
        }
    }
    static constexpr std::array<std::string_view, 5> form_names { "inline value", "inline int32", "inline narrow cell",
        "out-of-line value", "field" };
    for (uint64_t index = 0; index < entries; ++index) {
        try {
            const uint64_t at = m_image.element(field_table, rows + index, 4);
            const uint32_t word = m_image.load<uint32_t>(at);
            if (!word)
                continue;
            const uint32_t name = word >> 16;
            const unsigned form = word >> 13 & 7;
            const uint32_t operand = word & 0x1fff;
            uint32_t shape = 0;
            if (name <= index) {
                if (auto found = shape_of_row.find(static_cast<uint32_t>(index - name)); found != shape_of_row.end())
                    shape = found->second;
            }
            const Layout* layout_ptr = shape ? m_objects.find_layout(shape) : nullptr;
            std::string key = "?";
            if (name && name < m_image.header().end_of_identifiers) {
                try {
                    key = m_image.access(name);
                } catch (const FormatError&) {
                }
            }
            std::string line = std::format("field {}", printable(key, 100));
            if (shape)
                line += std::format(" of {}", printable(m_objects.label(shape), 80));
            line += std::format(": form {}, operand 0x{:x} (entry {})",
                form < form_names.size() ? form_names[form] : "unknown", operand, index);
            notes.comment(at, Topic::Data, std::move(line));
            if (name && name < m_image.header().end_of_string_headers && header_row)
                notes.references.push_back({ at, headers.offset + uint64_t { name } * header_row, ReferenceKind::Data });
            if (layout_ptr)
                notes.references.push_back({ at, layout_ptr->at, ReferenceKind::Data });
            if (index < record_indices.count) {
                const uint64_t index_at = m_image.element(record_indices, index, 2);
                const uint16_t bits = m_image.load<uint16_t>(index_at);
                std::string flags;
                if (bits >> 15 & 1)
                    flags += " stored-without-type-test";
                if (bits >> 14 & 1)
                    flags += " takes-every-int32";
                if (bits >> 13 & 1)
                    flags += " defined-by-every-int32";
                notes.comment(index_at, Topic::Data,
                    std::format("field #{} of the layout record, flags:{}", bits & 0x1fff, flags.empty() ? " none" : flags));
                if (layout_ptr)
                    notes.references.push_back({ index_at, layout_ptr->at, ReferenceKind::Data });
            }
        } catch (const FormatError&) {
        }
    }
}


void SectionNotes::annotate_identifier_tables(Annotations& notes) const
{
    const Header& header = m_image.header();
    const Range& headers = header.section(Section::StringHeaders);
    const Range& strings = header.section(Section::Strings);
    const uint64_t header_row = header.end_of_string_headers && headers.size
        ? headers.size / header.end_of_string_headers
        : 0;
    auto place_of_id = [&](uint32_t id) -> std::optional<uint64_t> {
        if (!id)
            return std::nullopt;
        if (id < header.end_of_identifiers && header_row && id < header.end_of_string_headers)
            return headers.offset + uint64_t { id } * header_row;
        if (id >= header.end_of_identifiers) {
            const uint64_t index = id - header.end_of_identifiers;
            if (index < header.string_words && index * 4 + 4 <= strings.size)
                return strings.offset + index * 4;
        }
        return std::nullopt;
    };
    auto text_of_id = [&](uint32_t id) -> std::string {
        try {
            if (id && id < header.end_of_identifiers) {
                std::string key = m_image.key(id);
                if (!key.empty())
                    return key;
            }
            if (const std::optional<std::string> text = m_image.string(id))
                return *text;
        } catch (const FormatError&) {
        }
        return "?";
    };
    auto comment_id = [&](uint64_t at, std::string_view what, uint32_t id, std::string_view prefix = "") {
        (void)what;
        const std::string text = text_of_id(id);
        std::string line = std::format("{}StringID 0x{:x}: {}", prefix, id, printable(text, 200));
        notes.comment(at, Topic::Data, std::move(line));
        if (const std::optional<uint64_t> place = place_of_id(id))
            notes.references.push_back({ at, *place, ReferenceKind::Data });
    };
    // identifiersOfEngineSymbols and (before format 10) identifiersOfEngineNames are lists of StringIDs.
    for (std::string_view name : { "identifiersOfEngineSymbols", "identifiersOfEngineNames" }) {
        const Table table = m_image.table(name);
        if (!table.count)
            continue;
        for (uint32_t row = 0; row < table.count; ++row) {
            const uint64_t at = m_image.element(table, row, 4);
            const uint32_t id = m_image.load<uint32_t>(at);
            if (name == "identifiersOfEngineNames" && row + 1 == table.count) {
                notes.comment(at, Topic::Data, std::format("fingerprint of engine and host names: 0x{:08x}", id));
                continue;
            }
            if (!id) {
                notes.comment(at, Topic::Data, std::format("{}[{}] is absent (0)", name, row));
                continue;
            }
            comment_id(at, name, id, std::format("{}[{}] ", name, row));
        }
    }
    const Table key_cells = m_image.table("keyCellIdentifiers");
    for (uint32_t row = 0; row < key_cells.count; ++row) {
        const uint64_t at = m_image.element(key_cells, row, 4);
        const uint32_t id = m_image.load<uint32_t>(at);
        comment_id(at, "keyCellIdentifiers", id, std::format("keyCellIdentifiers[{}] ", row));
    }
    const Table hashes = m_image.table("identifiersByHash");
    if (hashes.count >= 4) {
        const uint32_t slots = m_image.load<uint32_t>(m_image.element(hashes, 0, 4));
        const uint32_t buckets = m_image.load<uint32_t>(m_image.element(hashes, 1, 4));
        const uint32_t number_bits = m_image.load<uint32_t>(m_image.element(hashes, 2, 4));
        const uint32_t others = m_image.load<uint32_t>(m_image.element(hashes, 3, 4));
        notes.comment(m_image.element(hashes, 0, 4), Topic::Data,
            std::format("IdentifierTable: {} slots, {} buckets, {} number bits, {} other keys in {} words", slots, buckets,
                number_bits, others, hashes.count));
        const uint64_t displacement_words = (uint64_t { buckets } + 1) / 2;
        if (number_bits && number_bits < 32 && uint64_t { slots } + 4 <= hashes.count) {
            const uint32_t mask = (1u << number_bits) - 1;
            for (uint32_t slot = 0; slot < slots; ++slot) {
                const uint64_t at = m_image.element(hashes, 4 + slot, 4);
                const uint32_t entry = m_image.load<uint32_t>(at);
                if (!entry)
                    continue;
                const uint32_t id = (entry & mask) - 1;
                comment_id(at, "hash slot", id,
                    std::format("hash slot {} (high hash 0x{:x}) ", slot, entry >> number_bits));
            }
            if (uint64_t { slots } + 4 + displacement_words <= hashes.count) {
                for (uint32_t bucket = 0; bucket < buckets; ++bucket) {
                    const uint64_t word = 4 + slots + bucket / 2;
                    const uint64_t at = m_image.element(hashes, word, 4);
                    const uint32_t bits = m_image.load<uint32_t>(at);
                    const uint16_t displacement = static_cast<uint16_t>(bucket % 2 ? bits >> 16 : bits & 0xffff);
                    if (!displacement)
                        continue;
                    // One comment can hold only one displacement; report the second bucket on the same word only
                    // when it differs, which is rare enough to skip.
                    notes.comment(at, Topic::Data, std::format("hash displacement of bucket {}: {}", bucket, displacement));
                }
            }
            const uint64_t others_start = hashes.count >= uint64_t { others } * 2
                ? hashes.count - uint64_t { others } * 2
                : hashes.count;
            if (others_start >= uint64_t { slots } + 4 + displacement_words) {
                for (uint32_t index = 0; index < others; ++index) {
                    const uint64_t at = m_image.element(hashes, others_start + uint64_t { index } * 2, 4);
                    const uint32_t hash = m_image.load<uint32_t>(at);
                    const uint32_t id = m_image.load<uint32_t>(at + 4);
                    comment_id(at, "hash other", id, std::format("hash other {} (hash 0x{:08x}) ", index, hash));
                }
            }
        }
    }
    const Table absent = m_image.table("namesTakenForAbsent");
    for (uint32_t row = 0; row < absent.count; ++row) {
        const uint64_t at = m_image.element(absent, row, 4);
        notes.comment(at, Topic::Data, std::format("name taken for absent: FNV hash 0x{:08x}", m_image.load<uint32_t>(at)));
    }
    const Table locked = m_image.table("lockedAbsentNames");
    for (uint32_t row = 0; row < locked.count; ++row) {
        const uint64_t at = m_image.element(locked, row, 8);
        const uint64_t word = m_image.load<uint64_t>(at);
        notes.comment(at, Topic::Data,
            std::format("locked absent name: holder builtin #{}, FNV hash 0x{:08x}", word >> 32, static_cast<uint32_t>(word)));
    }
}


void SectionNotes::annotate_allocation_tables(Annotations& notes) const
{
    const Table rows = m_image.table("allocationRows");
    const Table forms = m_image.table("allocationForms");
    for (uint32_t row = 0; row < rows.count; ++row) {
        try {
            const uint64_t at = m_image.element(rows, row, 6);
            const uint32_t shape = m_image.number24(at);
            const uint32_t form = m_image.number24(at + 3);
            std::string line = std::format("allocation {}: shape {}", row, shape);
            if (m_objects.find_layout(shape))
                line += std::format(" ({})", printable(m_objects.label(shape), 80));
            line += std::format(", allocation form {}", form);
            notes.comment(at, Topic::Data, std::move(line));
        } catch (const FormatError&) {
        }
    }
    for (uint32_t row = 0; row < forms.count; ++row) {
        try {
            const uint64_t at = m_image.element(forms, row, 10);
            const uint16_t low_order = m_image.load<uint16_t>(at);
            const uint16_t high_order = m_image.load<uint16_t>(at + 2);
            const uint32_t shape = m_image.number24(at + 4);
            const uint8_t bits = m_image.load<uint8_t>(at + 7);
            const uint16_t low_size = m_image.load<uint16_t>(at + 8);
            const uint32_t words = uint32_t { bits } >> 2 << 16 | low_size;
            std::string line = std::format("allocation form {}: order word 0x{:x}, size {} bytes", row,
                uint32_t { high_order } << 16 | low_order, words * 8);
            if (bits & 1)
                line += ", born unfinished";
            if (bits >> 1 & 1)
                line += ", constructed";
            if (const Layout* layout = m_objects.find_layout(shape)) {
                line += std::format(", shape {} ({})", shape, printable(m_objects.label(shape), 80));
                notes.references.push_back({ at, layout->at, ReferenceKind::Data });
            } else
                line += std::format(", shape {}", shape);
            notes.comment(at, Topic::Data, std::move(line));
            notes.names.push_back({ at, std::format("allocform_{}", row) });
        } catch (const FormatError&) {
        }
    }
    const Table constructed = m_image.table("constructedAllocations");
    for (uint32_t row = 0; row < constructed.count; ++row) {
        try {
            const uint64_t at = m_image.element(constructed, row, 6);
            const uint32_t allocation = m_image.number24(at);
            const uint32_t function = m_image.number24(at + 3);
            notes.comment(at, Topic::Data,
                std::format("constructed allocation {}: allocation row {}, constructor function {}", row, allocation, function));
        } catch (const FormatError&) {
        }
    }
}


void SectionNotes::annotate_object_tables(Annotations& notes) const
{
    const Header& header = m_image.header();
    auto id_text = [&](uint32_t id) -> std::string {
        try {
            if (id && id < header.end_of_identifiers) {
                std::string key = m_image.key(id);
                if (!key.empty())
                    return key;
            }
            if (const std::optional<std::string> text = m_image.string(id))
                return text->empty() ? std::format("0x{:x}", id) : *text;
        } catch (const FormatError&) {
        }
        return std::format("0x{:x}", id);
    };
    auto refer_id = [&](uint64_t at, uint32_t id) {
        if (!id)
            return;
        const Range& headers = header.section(Section::StringHeaders);
        if (id < header.end_of_identifiers && id < header.end_of_string_headers && header.end_of_string_headers && headers.size) {
            const uint64_t row_size = headers.size / header.end_of_string_headers;
            if (id * row_size + row_size <= headers.size)
                notes.references.push_back({ at, headers.offset + id * row_size, ReferenceKind::Data });
            return;
        }
        const Range& strings = header.section(Section::Strings);
        const uint64_t index = id - header.end_of_identifiers;
        if (index < header.string_words && index * 4 + 4 <= strings.size)
            notes.references.push_back({ at, strings.offset + index * 4, ReferenceKind::Data });
    };

    const Table layout_sets = m_image.table("layoutSets");
    for (uint32_t row = 0; row < layout_sets.count; ++row) {
        const uint64_t at = m_image.element(layout_sets, row, 16);
        const uint32_t last = m_image.load<uint32_t>(at);
        const uint32_t count = m_image.load<uint32_t>(at + 4);
        const uint32_t bit_set = m_image.load<uint32_t>(at + 8);
        const uint32_t name = m_image.load<uint32_t>(at + 12);
        const bool has_bit_set = bit_set && bit_set != UINT32_MAX;
        notes.comment(at, Topic::Data,
            std::format("layout set {}: shapes {}..{}, bit set {}, name {}", row, count ? last - count + 1 : last, last,
                has_bit_set ? std::format("ProgramTables+0x{:x}", bit_set) : std::string("none"),
                name && name != UINT32_MAX ? id_text(name) : std::string("none")));
        notes.names.push_back({ at, std::format("layoutset_{}", row) });
        if (name && name != UINT32_MAX)
            refer_id(at + 12, name);
        const Range& tables = header.section(Section::ProgramTables);
        const uint64_t bit_place = tables.offset + bit_set;
        if (has_bit_set && bit_place + 8 <= uint64_t { tables.offset } + tables.size)
            notes.references.push_back({ at + 8, bit_place, ReferenceKind::Data });
    }

    for (uint32_t row = 0; row < m_image.table("methodTableDependents").count; ++row) {
        const uint64_t at = m_image.element(m_image.table("methodTableDependents"), row, 12);
        notes.comment(at, Topic::Data,
            std::format("method table dependent {}: guard bit 0x{:x}, distance to entry 0x{:x}, selector 0x{:x}", row,
                m_image.load<uint32_t>(at), m_image.load<uint32_t>(at + 4), m_image.load<uint32_t>(at + 8)));
        notes.names.push_back({ at, std::format("mtdep_{}", row) });
    }
    for (uint32_t row = 0; row < m_image.table("classGuardCounts").count; ++row) {
        const uint64_t at = m_image.element(m_image.table("classGuardCounts"), row, 8);
        notes.comment(at, Topic::Data, std::format("class guard count {}: guard bit 0x{:x}, offset of count 0x{:x}", row,
                                      m_image.load<uint32_t>(at), m_image.load<uint32_t>(at + 4)));
    }
    for (uint32_t row = 0; row < m_image.table("namesOfClassGuards").count; ++row) {
        const uint64_t at = m_image.element(m_image.table("namesOfClassGuards"), row, 4);
        const uint32_t id = m_image.load<uint32_t>(at);
        notes.comment(at, Topic::Data, std::format("name of class guard {}: StringID 0x{:x} {}", row, id, printable(id_text(id), 120)));
        refer_id(at, id);
    }
    for (uint32_t row = 0; row < m_image.table("classesBelowWithGuardsOfNames").count; ++row) {
        const uint64_t at = m_image.element(m_image.table("classesBelowWithGuardsOfNames"), row, 8);
        const uint32_t name = m_image.load<uint32_t>(at);
        const uint32_t class_and_side = m_image.load<uint32_t>(at + 4);
        notes.comment(at, Topic::Data,
            std::format("class below guard of name {}: classAndSide 0x{:x} (class {}, side {})", printable(id_text(name), 100),
                class_and_side, class_and_side & 0x7fffffff, class_and_side >> 31));
        refer_id(at, name);
    }
    for (uint32_t row = 0; row < m_image.table("assignedMembers").count; ++row) {
        const uint64_t at = m_image.element(m_image.table("assignedMembers"), row, 28);
        notes.comment(at, Topic::Data,
            std::format("assigned member {}: classAndSide 0x{:x}, name {}, guardBit 0x{:x}, method {} getter {} setter {}, holdsValue 0x{:x}",
                row, m_image.load<uint32_t>(at), printable(id_text(m_image.load<uint32_t>(at + 4)), 80),
                m_image.load<uint32_t>(at + 8), m_image.load<uint32_t>(at + 12), m_image.load<uint32_t>(at + 16),
                m_image.load<uint32_t>(at + 20), m_image.load<uint32_t>(at + 24)));
        refer_id(at + 4, m_image.load<uint32_t>(at + 4));
    }
    for (uint32_t row = 0; row < m_image.table("addedPrototypeNames").count; ++row) {
        const uint64_t at = m_image.element(m_image.table("addedPrototypeNames"), row, 8);
        const uint32_t class_layout = m_image.load<uint32_t>(at);
        const uint32_t name = m_image.load<uint32_t>(at + 4);
        notes.comment(at, Topic::Data,
            std::format("added prototype name {}: class {} ({}) name {}", row, class_layout,
                printable(m_objects.class_label(class_layout), 80), printable(id_text(name), 100)));
        if (const Class* made = m_objects.find_class(class_layout))
            if (made->at)
                notes.references.push_back({ at, made->at, ReferenceKind::Data });
        refer_id(at + 4, name);
    }
    for (std::string_view table_name : { "returnedCaptures", "keyedLookups" }) {
        const Table table = m_image.table(table_name);
        for (uint32_t row = 0; row < table.count; ++row) {
            const uint64_t at = m_image.element(table, row, 8);
            const uint64_t bits = m_image.load<uint64_t>(at);
            const uint32_t closure_plus_one = static_cast<uint32_t>(bits) & 0x3fffff;
            const uint32_t base = static_cast<uint32_t>(bits >> 22) & 0x3ff;
            const uint32_t offset = static_cast<uint32_t>(bits >> 32) & 0xffffff;
            const uint32_t form = static_cast<uint32_t>(bits >> 56) & 0xff;
            notes.comment(at, Topic::Data,
                std::format("{} {}: closure {}, base {}, offset 0x{:x}, form {}", table_name, row,
                    closure_plus_one ? closure_plus_one - 1 : 0, base, offset, form));
            notes.names.push_back({ at, std::format("{}_{}", table_name == "returnedCaptures" ? "capture" : "lookup", row) });
        }
    }
    for (uint32_t row = 0; row < m_image.table("parsedRecordNames").count; ++row) {
        const uint64_t at = m_image.element(m_image.table("parsedRecordNames"), row, 4);
        const uint32_t id = m_image.load<uint32_t>(at);
        notes.comment(at, Topic::Data, std::format("parsed record {}: name {}", row, printable(id_text(id), 120)));
        notes.names.push_back({ at, std::format("parsedrec_{}", row) });
        refer_id(at, id);
    }
    const Table parsed_starts = m_image.table("parsedRecordStarts");
    const Table parsed_shapes = m_image.table("parsedRecordShapes");
    for (uint32_t row = 0; row < parsed_starts.count; ++row) {
        const uint64_t at = m_image.element(parsed_starts, row, 4);
        const uint32_t start = m_image.load<uint32_t>(at);
        notes.comment(at, Topic::Data, std::format("parsed record {}: first shape {}", row, start));
        if (start < parsed_shapes.count)
            notes.references.push_back({ at, m_image.element(parsed_shapes, start, 3), ReferenceKind::Data });
    }
    for (uint32_t row = 0; row < parsed_shapes.count; ++row) {
        const uint64_t at = m_image.element(parsed_shapes, row, 3);
        const uint32_t shape = m_image.number24(at);
        std::string line = std::format("parsed record shape {}: {}", row, shape);
        if (const Layout* layout = m_objects.find_layout(shape)) {
            line += std::format(" ({})", printable(m_objects.label(shape), 80));
            notes.references.push_back({ at, layout->at, ReferenceKind::Data });
        }
        notes.comment(at, Topic::Data, std::move(line));
    }

    // Runtime type records: the types table holds the number of types, group masks and byte offsets into ProgramTables.
    const Table types = m_image.table("types");
    if (types.count >= 3) {
        const uint32_t count = m_image.load<uint32_t>(types.offset);
        const uint64_t group_words = (uint64_t { count } + 31) / 32 * 2;
        const uint64_t groups = types.offset + 4;
        const uint64_t offsets = groups + group_words * 4;
        const uint64_t table_end = types.offset + uint64_t { types.count } * 4;
        if (count && offsets <= table_end && group_words * 4 <= table_end - groups
            && (table_end - offsets) / 4 >= (count + 31) / 32) {
            notes.comment(types.offset, Topic::Data,
                std::format("types index: {} types, {} group words, offsets at +0x{:x}", count, group_words, offsets - types.offset));
            const Range& program = header.section(Section::ProgramTables);
            for (uint32_t index = 0; index < count; ++index) {
                const uint64_t group = groups + uint64_t { index / 32 } * 8;
                const uint32_t have = m_image.load<uint32_t>(group);
                if (!(have >> (index % 32) & 1))
                    continue;
                const uint32_t rank = m_image.load<uint32_t>(group + 4);
                const uint32_t within = std::popcount(have & ((1u << (index % 32)) - 1));
                const uint64_t offset_word = offsets + (uint64_t { rank } + within) * 4;
                if (offset_word + 4 > table_end)
                    continue;
                const uint32_t type_offset = m_image.load<uint32_t>(offset_word);
                if (!type_offset || uint64_t { type_offset } + 8 > program.size)
                    continue;
                const uint64_t at = program.offset + type_offset;
                const uint16_t primitives = m_image.load<uint16_t>(at);
                const uint8_t flags = m_image.load<uint8_t>(at + 2);
                const uint16_t tests = m_image.load<uint16_t>(at + 4);
                const uint16_t literals = m_image.load<uint16_t>(at + 6);
                const uint64_t optional = (flags & 1 ? 4 : 0) + (flags & 2 ? 1 : 0) + (flags & 4 ? 1 : 0);
                const uint64_t size = 8 + uint64_t { tests } * 8 + (uint64_t { literals } + optional) * 4;
                if (type_offset + size > program.size) {
                    notes.comment(at, Topic::Data, std::format("type {}: ProgramTables+0x{:x} (truncated)", index, type_offset));
                    continue;
                }
                const std::string description = m_objects.type_text(type_offset);
                std::string line = std::format("type {}: {}", index, description.empty() ? "object" : description);
                line += std::format(" [primitives 0x{:x}, flags 0x{:x}, {} cell tests, {} literal strings, {} bytes]", primitives,
                    flags, tests, literals, size);
                notes.comment(at, Topic::Data, std::move(line));
                notes.names.push_back({ at, std::format("type_{}", index) });
                for (uint32_t test = 0; test < tests; ++test) {
                    const uint64_t test_at = at + 8 + uint64_t { test } * 8;
                    const uint32_t word = m_image.load<uint32_t>(test_at);
                    const uint32_t operand = m_image.load<uint32_t>(test_at + 4);
                    if ((word & 0xff) == 3 && operand && uint64_t { operand } + 12 <= program.size) // ShapeIn
                        notes.references.push_back({ test_at, program.offset + operand, ReferenceKind::Data });
                }
                for (uint32_t literal = 0; literal < literals && literal < 4; ++literal) {
                    const uint64_t literal_at = at + 8 + (uint64_t { tests } * 2 + literal) * 4;
                    const uint32_t id = m_image.load<uint32_t>(literal_at);
                    if (id)
                        refer_id(literal_at, id);
                }
            }
        }
    }
}


void SectionNotes::annotate_position_and_fault_tables(Annotations& notes) const
{
    const Header& header = m_image.header();
    // FaultSites: header, checkpoints for blocks of 64 sites, first words, prefix codes, then coded steps.
    {
        const Range& fault = header.section(Section::FaultSites);
        if (fault.size >= 16) {
            const uint32_t count = m_image.load<uint32_t>(fault.offset);
            const uint32_t first_words_count = m_image.load<uint32_t>(fault.offset + 4);
            const uint32_t default_second = m_image.load<uint32_t>(fault.offset + 8);
            const uint32_t code_bytes = m_image.load<uint32_t>(fault.offset + 12);
            const uint64_t blocks = (uint64_t { count } + 63) / 64;
            const uint64_t checkpoints = fault.offset + 16;
            const uint64_t first_words = checkpoints + blocks * 8;
            const uint64_t codes = first_words + uint64_t { first_words_count } * 4;
            const uint64_t steps = codes + code_bytes;
            notes.comment(fault.offset, Topic::Data,
                std::format("FaultSites: {} sites in {} blocks, {} first words, default second word 0x{:x}, codes at +0x{:x} ({} bytes), coded steps at +0x{:x}",
                    count, blocks, first_words_count, default_second, codes - fault.offset, code_bytes, steps - fault.offset));
            notes.names.push_back({ fault.offset, "faultsites_header" });
            if (blocks) {
                notes.names.push_back({ checkpoints, "fault_checkpoints" });
                for (uint64_t block = 0; block < blocks; ++block) {
                    const uint64_t at = checkpoints + block * 8;
                    if (at + 8 > fault.offset + fault.size)
                        break;
                    notes.comment(at, Topic::Data,
                        std::format("fault block {}: code +0x{:x}, steps place 0x{:x}", block,
                            m_image.load<uint32_t>(at), m_image.load<uint32_t>(at + 4)));
                }
            }
            if (first_words_count && first_words < fault.offset + fault.size)
                notes.names.push_back({ first_words, "fault_first_words" });
            if (codes < fault.offset + fault.size)
                notes.names.push_back({ codes, "fault_codes" });
            if (steps < fault.offset + fault.size)
                notes.names.push_back({ steps, "fault_steps" });
        }
    }
    // Positions: prefix codes, an offset for each group of 16 functions, then the coded positions per function.
    {
        const Range& positions = header.section(Section::Positions);
        if (positions.size >= 16) {
            try {
                const PrefixCodes codes(m_image.section(Section::Positions), 21);
                const uint64_t entries = positions.offset + codes.size();
                notes.comment(positions.offset, Topic::Data,
                    std::format("Positions: prefix codes {} bytes, per-function offsets at +0x{:x}, {} bytes of coded source positions",
                        codes.size(), codes.size(), positions.size));
                notes.names.push_back({ positions.offset, "positions_codes" });
                if (entries < positions.offset + positions.size)
                    notes.names.push_back({ entries, "position_entry_offsets" });
            } catch (const FormatError&) {
                notes.comment(positions.offset, Topic::Data,
                    std::format("Positions: {} bytes of coded source positions", positions.size));
            }
        }
    }
    {
        const Range& side = header.section(Section::SideTables);
        if (side.size) {
            notes.comment(side.offset, Topic::Data,
                std::format("SideTables: prefix-coded side tables of {} functions, {} bytes of code positions, handlers, inline frames and call sites",
                    header.function_count, side.size));
            notes.names.push_back({ side.offset, "side_tables_codes" });
        }
    }
}

} // namespace bunaot

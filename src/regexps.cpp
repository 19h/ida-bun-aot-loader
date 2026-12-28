#include "regexps.hpp"

#include "arm64.hpp"
#include "character_class.hpp"
#include "constants.hpp"
#include "regexp_routines.hpp"
#include "regexp_uses.hpp"
#include "x86.hpp"

#include <algorithm>
#include <map>
#include <unordered_map>
#include <unordered_set>

namespace bunaot {

namespace {

// runtime/AOTRegExpRecord.h
struct Record {
    enum Bits : uint8_t { form = 3, has_named_groups = 1 << 4, has_8bit_code_alone = 1 << 5 };
    enum SpecificPattern : uint8_t { character_class = 9, character_class_plus = 10 };

    uint32_t pattern;
    uint32_t atom;
    uint32_t code_8bit; // from Header::regexp_code_offset
    uint32_t code_16bit;
    uint32_t group_count;
    uint32_t minimum_size;
    uint32_t details; // offset in RegExpDetails, if the record has any
    uint16_t flags;
    uint8_t bits;
    uint8_t specific_pattern;

    bool has_code() const { return !(bits & form); }
};
static_assert(sizeof(Record) == 32);

struct NamedGroups {
    uint32_t duplicate_count;
    uint32_t name_count;
    uint32_t group_count;
    uint32_t word_count;
};

struct CharacterSet {
    std::array<uint64_t, 4> latin1;
    uint32_t first_range;
    uint32_t range_count; // bit 31: the ranges are those that do not match
};

// In front of each matcher (image/AOTRegExpMatcher.cpp).
struct MatcherHeader {
    uint32_t longest;
    uint32_t record;
};

constexpr uint32_t shared_alignment = 16;
constexpr uint32_t size_of_bit_planes = 0x10000;
constexpr uint32_t size_of_latin1_forms = 0x100 * 2;
constexpr uint32_t size_of_bmp_forms = 0x10000 * 2;

constexpr const char* prototype_of_code
    = "__int64 __fastcall f(const void *input, unsigned __int64 start, unsigned __int64 length, int *output, void *context)";

// The start of a direct call or jump that leaves the code of a regular expression for shared code in [first, last).
void collect_calls(
    const Image& image, uint32_t start, uint32_t end, uint32_t first, uint32_t last, std::vector<uint32_t>& found)
{
    std::span<const uint8_t> code = image.code().first(end);
    auto add = [&](uint64_t target) {
        if (target >= first && target < last)
            found.push_back(static_cast<uint32_t>(target));
    };
    if (image.is_x86()) {
        x86::Instruction instruction;
        for (uint32_t at = start; at < end; at += instruction.length) {
            if (!x86::decode(code.subspan(at), instruction))
                instruction.length = 1;
            else if (instruction.is_call() || instruction.is_jump() || instruction.is_conditional_jump())
                add(instruction.target(at));
        }
        return;
    }
    for (uint64_t at = round_up(start, 4); at + 4 <= end; at += 4) {
        const arm64::Instruction instruction = arm64::decode(load_from<uint32_t>(code, at));
        if (instruction.operation == arm64::Operation::Call || instruction.operation == arm64::Operation::Jump
            || instruction.operation == arm64::Operation::ConditionalJump)
            add(instruction.target(at));
    }
}

bool is_space(uint32_t character)
{
    return (character >= 9 && character <= 13) || character == 0x20 || character == 0xa0 || character == 0x1680
        || (character >= 0x2000 && character <= 0x200a) || character == 0x2028 || character == 0x2029 || character == 0x202f
        || character == 0x205f || character == 0x3000 || character == 0xfeff;
}

bool is_word(uint32_t character)
{
    return (character >= '0' && character <= '9') || (character >= 'A' && character <= 'Z')
        || (character >= 'a' && character <= 'z') || character == '_';
}

// yarr/YarrSharedTables.cpp: for each 16-bit unit bit 0 for \s and bit 1 for \w.
bool are_bit_planes(std::span<const uint8_t> bytes)
{
    if (bytes.size() < size_of_bit_planes)
        return false;
    for (uint32_t character = 0; character < size_of_bit_planes; ++character) {
        if (bytes[character] != (is_space(character) | is_word(character) << 1))
            return false;
    }
    return true;
}

// Tables that give the character that stands for all that are equal without regard to case.
bool are_canonical_forms(std::span<const uint8_t> bytes, uint32_t size)
{
    if (bytes.size() < size)
        return false;
    for (uint32_t character = 0; character < 0x80; ++character) {
        uint32_t form = character >= 'a' && character <= 'z' ? character - 0x20 : character;
        if (load_from<uint16_t>(bytes, uint64_t { character } * 2) != form)
            return false;
    }
    constexpr uint32_t final_sigma = 0x3c2;
    constexpr uint32_t capital_sigma = 0x3a3;
    return size <= final_sigma * 2 || load_from<uint16_t>(bytes, final_sigma * 2) == capital_sigma;
}

// yarr/YarrClassTable.cpp, in the form for the shared routine: for each 256 characters where the 256 bits for them are, then
// ranges for what is far behind.
std::string text_of_class_table(std::span<const uint8_t> bytes)
{
    constexpr uint32_t first_surrogate_page = 0xd8;
    constexpr uint32_t place_of_limit = first_surrogate_page * 2;
    constexpr uint32_t place_of_ranges = place_of_limit + 4;
    constexpr uint32_t upper_index = place_of_ranges + 4 + 32;
    constexpr uint32_t most_pages = 4096;
    constexpr uint32_t most_trailing_ranges = 5;
    constexpr size_t most_ranges = 20;
    if (bytes.size() < upper_index)
        return {};
    const auto pages = load_from<uint32_t>(bytes, place_of_limit);
    const auto ranges = load_from<uint32_t>(bytes, place_of_ranges);
    if (pages < first_surrogate_page || pages > most_pages)
        return {};
    CharacterClass set;
    auto add = [&](uint32_t first, uint32_t last) {
        for (; first < 256 && first <= last; ++first)
            set.add(first);
        if (first > last)
            return;
        if (!set.ranges.empty() && set.ranges.back().second + 1 == first)
            set.ranges.back().second = last;
        else
            set.ranges.emplace_back(first, last);
    };
    for (uint32_t page = 0; page < pages && set.ranges.size() <= most_ranges; ++page) {
        const uint32_t at = page < first_surrogate_page ? page * 2 : upper_index + (page - first_surrogate_page) * 2;
        const int64_t slot = load_from<int16_t>(bytes, at);
        for (uint32_t word = page * 8; word < page * 8 + 8; ++word) {
            uint64_t bits = load_from<uint32_t>(bytes, static_cast<uint64_t>((slot + word) * 4));
            while (bits) {
                const uint32_t first = std::countr_zero(bits);
                const uint32_t end = first + std::countr_one(bits >> first);
                add(word * 32 + first, word * 32 + end - 1);
                bits = bits >> end << end;
            }
        }
    }
    if (ranges) {
        const auto count = load_from<uint32_t>(bytes, ranges);
        if (count > most_trailing_ranges)
            return {};
        for (uint32_t index = 0; index < count; ++index) {
            const auto [first, length]
                = load_from<std::array<uint32_t, 2>>(bytes, uint64_t { ranges } + 4 + uint64_t { index } * 8);
            set.ranges.emplace_back(first, first + length);
        }
    }
    if (set.ranges.size() > most_ranges) {
        set.ranges.resize(most_ranges);
        set.is_cut = true;
    }
    return text_of(set);
}

} // namespace

RegExps::RegExps(const Image& image)
    : m_image(image)
{
    try {
        find_units();
        find_ends_and_tables();
    } catch (const FormatError& error) {
        m_warnings.push_back(std::format("cannot read the code of the regular expressions: {}", error.what()));
    }
}

uint32_t RegExps::count() const { return m_image.header().section(Section::RegExps).size / sizeof(Record); }

uint64_t RegExps::row(uint32_t record) const
{
    return m_image.section_offset(Section::RegExps, uint64_t { record } * sizeof(Record), sizeof(Record));
}

std::string RegExps::literal(uint32_t record) const
{
    if (record >= count())
        fail("regular expression {} of {}", record, count());
    return literal(record, m_image.load<Record>(row(record)).flags);
}

std::string RegExps::literal(uint32_t record, uint16_t flags) const
{
    std::string result = "/";
    try {
        result += printable(m_image.string(m_image.load<Record>(row(record)).pattern).value_or(""));
    } catch (const FormatError&) {
        result += "(unreadable)";
    }
    result += '/';
    for (unsigned flag = 0; flag < 8; ++flag) {
        if (flags >> flag & 1)
            result += "dgimsuvy"[flag];
    }
    return result;
}

std::optional<uint32_t> RegExps::record_at(uint32_t code_offset) const
{
    auto found = std::ranges::lower_bound(m_records_of_code, std::pair(code_offset, 0u));
    return found != m_records_of_code.end() && found->first == code_offset ? std::optional(found->second) : std::nullopt;
}

// image/AOTRegExpSection.cpp: shared routines, code for 8-bit strings, code for 16-bit strings, matchers, failure.
void RegExps::find_units()
{
    const Header& header = m_image.header();
    const uint32_t base = header.regexp_code_offset;
    if (!count() || base >= header.executable_size)
        return;
    const uint32_t end = static_cast<uint32_t>(header.executable_size);
    uint32_t bad_count = 0;
    uint32_t failure = none;
    for (uint32_t index = 0; index < count(); ++index) {
        const auto record = m_image.load<Record>(row(index));
        if (!record.has_code())
            continue;
        if (record.code_8bit >= end - base || record.code_16bit >= end - base) {
            ++bad_count;
            continue;
        }
        m_units.push_back({ base + record.code_8bit, 0, index, Kind::For8Bit });
        m_records_of_code.emplace_back(base + record.code_8bit, index);
        if (record.bits & Record::has_8bit_code_alone) {
            failure = std::min(failure, base + record.code_16bit);
            continue;
        }
        m_units.push_back({ base + record.code_16bit, 0, index, Kind::For16Bit });
        m_records_of_code.emplace_back(base + record.code_16bit, index);
    }
    if (bad_count)
        m_warnings.push_back(std::format("{} regular expressions have code outside of the image", bad_count));
    if (m_units.empty())
        return;
    if (failure != none)
        m_units.push_back({ failure, 0, none, Kind::Failure });
    std::ranges::stable_sort(m_units, {}, &Unit::start);

    // Functions take the address of a matcher, nothing else tells where one is.
    const uint32_t last_body
        = std::ranges::max(m_units, {}, [](const Unit& unit) { return unit.kind == Kind::Failure ? 0 : unit.start; }).start;
    std::vector<Unit> matchers;
    for (const PlaceUse& use : uses_in_functions(m_image, last_body + 1, std::min(failure, end))) {
        if (!(use.use & PlaceUse::address) || use.place < last_body + sizeof(MatcherHeader)
            || (!matchers.empty() && matchers.back().start == use.place))
            continue;
        auto header_of_matcher = load_from<MatcherHeader>(m_image.code(), use.place - sizeof(MatcherHeader));
        if ((header_of_matcher.longest != 64 && header_of_matcher.longest != none) || header_of_matcher.record >= count())
            continue;
        matchers.push_back({ use.place, 0, header_of_matcher.record, Kind::Matcher });
        m_records_of_code.emplace_back(use.place, header_of_matcher.record);
    }
    if (!std::ranges::is_sorted(matchers, std::less_equal {}, &Unit::record)) {
        m_warnings.push_back("the matchers of the regular expressions are not in order");
        matchers.clear();
    }
    m_units.insert(m_units.end(), matchers.begin(), matchers.end());
    std::ranges::stable_sort(m_units, {}, &Unit::start);
    auto repeated = std::ranges::unique(m_units, {}, &Unit::start);
    m_units.erase(repeated.begin(), repeated.end());
    std::ranges::sort(m_records_of_code);
}

void RegExps::find_ends_and_tables()
{
    if (m_units.empty())
        return;
    const Header& header = m_image.header();
    const uint32_t end = static_cast<uint32_t>(header.executable_size);
    const uint32_t tables_end = std::min<uint32_t>(header.constants.offset, static_cast<uint32_t>(m_image.code().size()));
    auto set_ends = [&] {
        for (size_t index = 0; index < m_units.size(); ++index) {
            Unit& unit = m_units[index];
            const Unit* next = index + 1 < m_units.size() ? &m_units[index + 1] : nullptr;
            unit.end = next ? next->start : end;
            if (next && next->kind == Kind::Matcher)
                unit.end = std::max(unit.start + 1, next->start - static_cast<uint32_t>(sizeof(MatcherHeader)));
            // Only these are aligned; the rest follows without a gap.
            if (!next || next->kind == Kind::Shared || next->kind == Kind::Failure || unit.kind == Kind::Shared)
                unit.end = end_without_padding(m_image, unit.start, unit.end);
        }
    };
    set_ends();

    const uint32_t base = header.regexp_code_offset;
    const uint32_t first_body = m_units.front().start;
    std::vector<std::vector<uint32_t>> calls(max_workers);
    std::vector<std::vector<PlaceUse>> uses(max_workers);
    collect_uses(m_image, base, first_body, end, tables_end, uses[0]);
    parallel_for(m_units.size(), [&](size_t from, size_t to, unsigned worker) {
        for (size_t index = from; index < to; ++index) {
            const Unit& unit = m_units[index];
            collect_calls(m_image, unit.start, unit.end, base, first_body, calls[worker]);
            collect_uses(m_image, unit.start, unit.end, end, tables_end, uses[worker]);
        }
    });

    std::vector<uint32_t> routines;
    for (const std::vector<uint32_t>& part : calls)
        std::ranges::copy_if(
            part, std::back_inserter(routines), [&](uint32_t start) { return !((start - base) % shared_alignment); });
    std::ranges::sort(routines);
    auto repeated_routines = std::ranges::unique(routines);
    routines.erase(repeated_routines.begin(), repeated_routines.end());
    std::vector<Unit> shared;
    for (uint32_t start : routines)
        shared.push_back({ start, 0, none, Kind::Shared });
    m_units.insert(m_units.begin(), shared.begin(), shared.end());
    set_ends();

    std::vector<uint32_t> places;
    for (const std::vector<PlaceUse>& part : uses) {
        for (const PlaceUse& use : part)
            places.push_back(use.place);
    }
    std::ranges::sort(places);
    auto repeated_places = std::ranges::unique(places);
    places.erase(repeated_places.begin(), repeated_places.end());
    for (size_t index = 0; index < places.size(); ++index)
        m_tables.push_back({ places[index], (index + 1 < places.size() ? places[index + 1] : tables_end) - places[index] });
}

void RegExps::add_code(std::vector<CodeItem>& items) const
{
    const uint32_t base = m_image.header().regexp_code_offset;
    for (const Unit& unit : m_units) {
        CodeItem item { .code_start = unit.start, .code_end = unit.end, .index = unit.record, .kind = ItemKind::RegExp, .folder = "regexp" };
        switch (unit.kind) {
        case Kind::Shared: {
            RegExpRoutine routine = describe_regexp_routine(m_image, unit.start, unit.end);
            item.name = std::format("re_{}_{:x}", routine.name(), unit.start - base);
            item.comment = routine.comment();
            item.prototype = std::move(routine.prototype);
            item.folder = "regexp/shared";
            break;
        }
        case Kind::Failure:
            item.name = "re_no_16bit_code";
            item.comment = "stands for the code that a regular expression does not have; the interpreter takes over";
            item.prototype = prototype_of_code;
            break;
        case Kind::Matcher:
            item.name = std::format("re_{}_match", unit.record);
            item.comment = literal(unit.record);
            item.prototype = prototype_of_matcher(m_image, unit.start, unit.end);
            item.folder = "regexp/match";
            break;
        case Kind::For8Bit:
        case Kind::For16Bit: {
            constexpr size_t most_literals = 5;
            item.name = std::format("re_{}{}", unit.record, unit.kind == Kind::For16Bit ? "_16bit" : "");
            item.prototype = prototype_of_code;
            // Regular expressions with equal code share it.
            auto record = std::ranges::lower_bound(m_records_of_code, std::pair(unit.start, 0u));
            size_t number = 0;
            for (; record != m_records_of_code.end() && record->first == unit.start; ++record, ++number) {
                if (number < most_literals)
                    item.comment += (number ? "\n" : "") + literal(record->second);
            }
            if (number > most_literals)
                item.comment += std::format("\nand {} more", number - most_literals);
            break;
        }
        }
        items.push_back(std::move(item));
    }
}

void RegExps::annotate(Annotations& notes) const
{
    if (!count())
        return;
    const Range& hashes = m_image.header().section(Section::RegExpHashes);
    const uint64_t rows = row(0);
    notes.data.push_back({ rows, "AOTRegExp", count() });
    if (hashes.size >= 8)
        notes.data.push_back({ hashes.offset, "AOTRegExpHash", hashes.size / 8 });
    const Range& details = m_image.header().section(Section::RegExpDetails);
    for (uint32_t record = 0; record < count(); ++record) {
        const uint64_t at = rows + uint64_t { record } * sizeof(Record);
        notes.comment(at, Topic::Data, literal(record));
        notes.names.push_back({ at, std::format("regexp_{}", record) });
        const auto row = m_image.load<Record>(at);
        if (row.details && row.details < details.size)
            notes.references.push_back({ at, details.offset + row.details, ReferenceKind::Data });
    }
    if (hashes.size >= 8) {
        const uint32_t rows_of_hashes = hashes.size / 8;
        for (uint32_t index = 0; index < rows_of_hashes; ++index) {
            const uint64_t at = m_image.section_offset(Section::RegExpHashes, uint64_t { index } * 8, 8);
            const uint32_t hash = m_image.load<uint32_t>(at);
            const uint32_t record = m_image.load<uint32_t>(at + 4);
            if (record < count()) {
                notes.comment(at, Topic::Data, std::format("hash 0x{:08x} of regexp_{}", hash, record));
                notes.names.push_back({ at, std::format("regexp_hash_{}", index) });
                notes.references.push_back({ at, rows + uint64_t { record } * sizeof(Record), ReferenceKind::Data });
            }
        }
    }
    annotate_details(notes);

    for (const Unit& unit : m_units) {
        if (unit.kind == Kind::Matcher)
            notes.data.push_back({ m_image.place_of_code(unit.start - sizeof(MatcherHeader)), "AOTMatcherHeader", 1 });
    }
    std::vector<TableOfClass> classes;
    annotate_code(classes, notes);
    annotate_tables(classes, notes);
}

// Says at each test and search which characters it is about.
void RegExps::annotate_code(std::vector<TableOfClass>& classes, Annotations& notes) const
{
    if (m_units.empty())
        return;
    std::unordered_map<uint32_t, RegExpRoutine> routines;
    size_t first_body = 0;
    for (; first_body < m_units.size() && m_units[first_body].kind == Kind::Shared; ++first_body)
        routines.emplace(
            m_units[first_body].start, describe_regexp_routine(m_image, m_units[first_body].start, m_units[first_body].end));
    const uint32_t end_of_routines = first_body < m_units.size() ? m_units[first_body].start : 0;

    std::vector<std::vector<RegExpUse>> found(max_workers);
    parallel_for(m_units.size() - first_body, [&](size_t from, size_t to, unsigned worker) {
        for (size_t index = first_body + from; index < first_body + to; ++index)
            find_regexp_uses(
                m_image, m_units[index].start, m_units[index].end, m_units.front().start, end_of_routines, found[worker]);
    });

    const uint32_t first_table = static_cast<uint32_t>(m_image.header().executable_size);
    const uint32_t end_of_tables
        = std::min<uint32_t>(m_image.header().constants.offset, static_cast<uint32_t>(m_image.code().size()));
    constexpr size_t most_tables = 1 << 14; // for the time that it takes
    std::map<std::pair<uint32_t, uint32_t>, TableOfClass> tables; // by place, and the bits or the kind of the routine
    for (const std::vector<RegExpUse>& part : found) {
        for (const RegExpUse& use : part) {
            const uint64_t place = m_image.place_of_code(use.at);
            const auto routine = routines.find(use.routine);
            if (use.kind == RegExpUse::Kind::CallWithValue) {
                std::string text
                    = routine != routines.end() ? text_of_search(routine->second, use.sought, use.alternative) : "";
                if (!text.empty())
                    notes.comment(place, Topic::Argument, std::move(text));
                continue;
            }
            if (use.table < first_table || use.table >= end_of_tables)
                continue;
            const uint32_t variant = use.kind == RegExpUse::Kind::Bit ? use.bits : 0x100 + use.routine;
            if (tables.size() >= most_tables && !tables.contains(std::pair(use.table, variant)))
                continue;
            auto [known, is_new] = tables.try_emplace(std::pair(use.table, variant));
            if (is_new) {
                known->second = use.kind == RegExpUse::Kind::Bit ? table_of_bits(use.table, use.bits, end_of_tables)
                    : routine != routines.end()                  ? table_for(routine->second, use.table, end_of_tables)
                                                                 : TableOfClass {};
            }
            if (!known->second.text.empty())
                notes.comment(place, Topic::Argument, known->second.text);
        }
    }
    for (auto& [key, table] : tables) {
        if (table.size)
            classes.push_back(std::move(table));
    }
}

// Byte tables hold eight sets of Latin-1 characters each, one for each bit (addBitPlanes() in image/AOTRegExpSection.cpp).
RegExps::TableOfClass RegExps::table_of_bits(uint32_t start, uint8_t bits, uint32_t end) const
{
    constexpr uint32_t size = 256;
    if (end - start < size)
        return {};
    std::span<const uint8_t> bytes = m_image.code().subspan(start, size);
    CharacterClass set;
    set.is_latin1_only = true;
    for (uint32_t character = 0; character < size; ++character) {
        if (bytes[character] & bits)
            set.add(character);
    }
    const bool is_shared
        = start == m_image.header().executable_size && are_bit_planes(m_image.code().subspan(start, end - start));
    return { .start = start, .size = is_shared ? 0 : size, .kind = "sets", .text = text_of(set), .bits = bits };
}

RegExps::TableOfClass RegExps::table_for(const RegExpRoutine& routine, uint32_t start, uint32_t end) const
{
    std::span<const uint8_t> bytes = m_image.code().subspan(start, end - start);
    TableOfClass result { .start = start };
    if (routine.kind == RegExpRoutine::Kind::FindClass && routine.takes_address && bytes.size() >= 16) {
        result.size = 16;
        result.kind = "members";
        result.text = text_of_search(routine, load_from<std::array<uint64_t, 2>>(bytes, 0));
    } else if (routine.kind == RegExpRoutine::Kind::IsInClass) {
        try {
            result.text = text_of_class_table(bytes);
        } catch (const FormatError&) { // it is not named then
        }
        result.size = result.text.empty() ? 0 : 1;
        result.kind = "class";
    } else if (routine.kind == RegExpRoutine::Kind::FindPrefix && bytes.size() >= 16) {
        result.size = 16;
        result.kind = "prefixes";
    }
    return result;
}

void RegExps::annotate_tables(const std::vector<TableOfClass>& classes, Annotations& notes) const
{
    const uint32_t first = static_cast<uint32_t>(m_image.header().executable_size);
    std::span<const uint8_t> code = m_image.code();
    uint32_t end_of_known = 0;
    auto of_class = classes.begin();
    for (const Table& table : m_tables) {
        if (table.start < end_of_known)
            continue;
        const uint64_t place = m_image.place_of_code(table.start);
        std::span<const uint8_t> bytes = code.subspan(table.start, m_image.header().constants.offset - table.start);
        auto add = [&](std::string name, std::string_view type, uint32_t count, uint32_t size, std::string_view comment = {}) {
            notes.names.push_back({ place, std::move(name) });
            notes.data.push_back({ place, type, count });
            if (!comment.empty())
                notes.comment(place, Topic::Data, std::string(comment));
            end_of_known = table.start + size;
        };
        const std::string offset = std::format("{:x}", table.start - first);
        while (of_class != classes.end() && of_class->start < table.start)
            ++of_class;
        if (table.start == first && are_bit_planes(bytes))
            add("re_classes", "byte", size_of_bit_planes, size_of_bit_planes,
                "for each 16-bit character: 1 if it is in \\s, 2 if it is in \\w");
        else if (table.size >= size_of_bmp_forms && are_canonical_forms(bytes, size_of_bmp_forms))
            add("re_canonical_" + offset, "word", size_of_bmp_forms / 2, size_of_bmp_forms,
                "for each 16-bit character the one that stands for both cases");
        else if (table.size >= size_of_latin1_forms && are_canonical_forms(bytes, size_of_latin1_forms))
            add("re_canonical_latin1_" + offset, "word", size_of_latin1_forms / 2, size_of_latin1_forms,
                "for each Latin-1 character the one that stands for both cases");
        else if (of_class != classes.end() && of_class->start == table.start && table.size >= of_class->size) {
            const bool are_sets = of_class->bits;
            const bool are_words = of_class->kind == "members";
            const uint32_t size = are_sets || are_words ? of_class->size : table.size;
            add(std::format("re_{}_{}", of_class->kind, offset), are_words ? "qword" : "byte", are_words ? size / 8 : size,
                size);
            for (; of_class != classes.end() && of_class->start == table.start; ++of_class) {
                if (!of_class->text.empty())
                    notes.comment(place, Topic::Data,
                        are_sets ? std::format("{:3}: {}", of_class->bits, of_class->text) : of_class->text);
            }
        } else if (table.size)
            add("re_data_" + offset, "byte", table.size, table.size);
    }
}

void RegExps::annotate_details(Annotations& notes) const
{
    constexpr uint32_t most_names = 40;
    constexpr uint32_t most_ranges = 40;
    const Range& section = m_image.header().section(Section::RegExpDetails);
    std::unordered_set<uint32_t> known; // records can share them
    uint32_t bad_count = 0;
    for (uint32_t index = 0; index < count(); ++index) {
        const auto record = m_image.load<Record>(row(index));
        const bool has_names = record.bits & Record::has_named_groups;
        const bool has_set
            = record.specific_pattern == Record::character_class || record.specific_pattern == Record::character_class_plus;
        if ((!has_names && !has_set) || !known.insert(record.details).second)
            continue;
        const uint64_t at = record.details;
        const uint64_t place = section.offset + at;
        try {
            if (has_names) {
                const auto groups
                    = m_image.load<NamedGroups>(m_image.section_offset(Section::RegExpDetails, at, sizeof(NamedGroups)));
                const uint64_t words = m_image.section_offset(
                    Section::RegExpDetails, at + sizeof(NamedGroups), uint64_t { groups.word_count } * 4);
                if (groups.name_count > groups.word_count)
                    fail("more names than words");
                std::string text;
                uint32_t number_of_names = 0;
                for (uint32_t group = 0; group < groups.name_count && number_of_names < most_names; ++group) {
                    // One more than the StringID; the names behind these are plain ones.
                    uint32_t name = m_image.load<uint32_t>(words + uint64_t { group } * 4);
                    if (!name)
                        continue;
                    text += std::format("{}{}: {}", text.empty() ? "groups " : ", ", group,
                        printable(m_image.string(name - 1).value_or("?"), 60));
                    ++number_of_names;
                }
                notes.data.push_back({ place, "AOTRegExpNamedGroups", 1 });
                if (groups.word_count)
                    notes.data.push_back({ words, "dword", groups.word_count });
                if (!text.empty())
                    notes.comment(place, Topic::Data, std::move(text));
            } else {
                const auto set
                    = m_image.load<CharacterSet>(m_image.section_offset(Section::RegExpDetails, at, sizeof(CharacterSet)));
                const uint32_t range_count = set.range_count & 0x7fffffff;
                const uint64_t ranges_at = m_image.section_offset(
                    Section::RegExpDetails, at + sizeof(CharacterSet), uint64_t { range_count } * 8);
                CharacterClass members;
                members.latin1 = set.latin1;
                members.is_cut = range_count > most_ranges;
                for (uint32_t range = 0; range < std::min(range_count, most_ranges); ++range) {
                    const auto [first, last] = m_image.load<std::array<uint32_t, 2>>(ranges_at + uint64_t { range } * 8);
                    members.ranges.emplace_back(first, last);
                }
                if (set.range_count >> 31)
                    members.ranges = gaps_between(members.ranges, members.is_cut);
                notes.data.push_back({ place, "AOTRegExpCharacterSet", 1 });
                if (range_count)
                    notes.data.push_back({ ranges_at, "AOTCharacterRange", range_count });
                notes.comment(place, Topic::Data, text_of(members));
            }
        } catch (const FormatError&) {
            ++bad_count;
        }
    }
    if (bad_count)
        notes.lines.push_back(
            { section.offset, std::format("the details of {} regular expressions do not fit in here", bad_count) });
}

} // namespace bunaot

#include "source_positions.hpp"

#include <tuple>

namespace bunaot {

namespace {

// PositionIndex and RowCode. The first nine are for the first byte of a row, by the frame and the row in front of it.
enum PositionCode : unsigned {
    ColumnDeltaContinuation = 9, LineDeltaContinuation, SourceStart, SourceContinuation, ColumnStart, OtherByte, OwnLine,
    OwnLineContinuation, OwnSource, OwnColumnOnSameLine, OwnColumnOnOtherLine, OwnColumnInOtherSource,
    position_code_count,
};

constexpr uint32_t units_in_position_group = 16;
constexpr uint32_t sites_between_position_checkpoints = 128;

struct PositionState {
    int64_t line { 0 };
    int64_t column { 0 };
    uint32_t source { 0 }; // number of the module + 1
    unsigned previous_row { 0 }; // 1 if it was on another line, 2 if it was on the same one
};

SourcePosition position_of(const PositionState& state)
{
    return { static_cast<uint32_t>(state.line), static_cast<uint32_t>(state.column), state.source - 1 };
}

// A step from the last position of the same inline frame. `code`: of its first byte.
void read_row(PrefixReader& rows, unsigned code, PositionState& state)
{
    // LEB128 of which the first byte is known.
    auto rest = [&](uint8_t byte, unsigned code_of_others) {
        return byte & 0x80 ? uint64_t { byte } - 0x80 + (rows.number(code_of_others, code_of_others) << 7) : uint64_t { byte };
    };
    uint8_t first = rows.byte(code);
    if (!first) {
        // ConstructionStartRow: where the expression begins, or where a caller sees it. Up to three zeros tell which.
        for (unsigned zeros = 0; !first && zeros < 3; ++zeros)
            first = rows.byte(OtherByte);
        uint64_t start = rest(first, OtherByte);
        if (!(start & 1))
            rows.number(OtherByte, OtherByte);
        first = rows.byte(code);
    }
    if (first & 1) {
        state.column += zigzag(rest(first, ColumnDeltaContinuation) >> 1);
        state.previous_row = 2;
    } else {
        uint64_t change = rest(first, LineDeltaContinuation);
        state.line += zigzag(change >> 2);
        if (change & 2)
            state.source = rows.number32(SourceStart, SourceContinuation);
        state.column = rows.number32(ColumnStart, OtherByte);
        state.previous_row = 1;
    }
}

} // namespace

struct PositionReader::Entry {
    bool follows_inline_frames;
    uint64_t count { 0 }; // of sites, if there are checkpoints
    uint64_t checkpoints; // place of their list
    uint64_t end;
    PositionState own;
    PrefixReader rows;
};

PositionReader::PositionReader(const Image& image, uint32_t unit_count)
    : m_section(image.section(Section::Positions))
    , m_codes(m_section, position_code_count)
    , m_count(unit_count)
{
}

PositionReader::Entry PositionReader::find(uint32_t unit) const
{
    if (unit >= m_count)
        fail("position of function {} of {}", unit, m_count);
    const uint64_t entries
        = m_codes.size() + (uint64_t { m_count } + units_in_position_group - 1) / units_in_position_group * 4;
    uint64_t place = entries + load_from<uint32_t>(m_section, m_codes.size() + unit / units_in_position_group * 4);
    PositionState in_front;
    for (uint32_t next = unit - unit % units_in_position_group;; ++next) {
        if (place > m_section.size())
            fail("the positions of function {} are at 0x{:x}", next, place);
        PrefixReader plain(m_codes, m_section, place, m_section.size());
        uint64_t head = plain.plain_number(); // PositionsHead
        Entry entry { (head & 1) != 0, 0, 0, 0, {}, plain };
        if (head & 2)
            entry.count = plain.plain_number();
        entry.checkpoints = plain.place();
        if (head >> 2 > m_section.size() - entry.checkpoints || entry.count > uint64_t { 16 } << 32)
            fail("the positions of function {} have {} bytes", next, head >> 2);
        entry.end = entry.checkpoints + (head >> 2);
        uint64_t checkpoint_count = entry.count ? (entry.count - 1) / sites_between_position_checkpoints : 0;
        uint64_t begin = entry.checkpoints + checkpoint_count * 2;
        uint64_t end = checkpoint_count ? begin + load_from<uint16_t>(m_section, entry.checkpoints) : entry.end;
        if (end > entry.end)
            fail("the positions of function {} are out of bounds", next);
        entry.rows = PrefixReader(m_codes, m_section, begin, end);

        // The position of a function is relative to that of the one in front.
        uint64_t line = entry.rows.number(OwnLine, OwnLineContinuation);
        bool is_in_other_source = line & 1;
        int64_t change = zigzag(line >> 1);
        entry.own.line = (is_in_other_source ? 0 : in_front.line) + change;
        entry.own.source = in_front.source;
        if (is_in_other_source)
            entry.own.source += static_cast<uint32_t>(zigzag(entry.rows.number(OwnSource, SourceContinuation)));
        const unsigned code_of_column = is_in_other_source ? OwnColumnInOtherSource : change ? OwnColumnOnOtherLine : OwnColumnOnSameLine;
        entry.own.column = entry.rows.number32(code_of_column, OtherByte);
        if (entry.own.line < 0 || entry.own.line > none)
            fail("function {} is in line {}", next, entry.own.line);
        if (next == unit)
            return entry;
        in_front = entry.own;
        place = entry.end;
    }
}

SourcePosition PositionReader::of_unit(uint32_t unit) const { return position_of(find(unit).own); }

std::vector<SourcePosition> PositionReader::of_sites(uint32_t unit, const SideTable& table) const
{
    Entry entry = find(unit);
    const uint64_t count = uint64_t { table.sites_without_code } + table.sites.size() + 1;
    const uint64_t inline_count = table.inline_frames.size();
    const uint64_t first_inline_site = table.sites_without_code - inline_count + 1;
    if (entry.count && entry.count != count)
        fail("function {} has {} sites, but {} positions", unit, count, entry.count);
    // Each takes at least a bit.
    if (count > (entry.end - entry.checkpoints) * 8 + 1)
        fail("the positions of {} sites are missing", count);
    if (entry.follows_inline_frames != (inline_count != 0))
        fail("the positions of function {} contradict its inline frames", unit);

    std::vector<SourcePosition> positions { position_of(entry.own) };
    positions.reserve(count);
    std::vector<PositionState> states(inline_count + 1, entry.own);
    std::vector<uint32_t> run_of_state(inline_count + 1, 0);
    uint32_t run = 0;
    uint64_t end_of_run = entry.rows.end();
    uint32_t frame_in_front = 0;
    PrefixReader& rows = entry.rows;
    for (uint64_t site = 1; site < count; ++site) {
        if (site % sites_between_position_checkpoints == 0) {
            rows.align();
            if (rows.place() != end_of_run)
                fail("run {} of the positions does not end where it should", run);
            ++run;
            const bool is_last = run >= (count - 1) / sites_between_position_checkpoints;
            const uint64_t next = is_last
                ? entry.end
                : end_of_run + load_from<uint16_t>(m_section, entry.checkpoints + run * uint64_t { 2 });
            if (next > entry.end)
                fail("run {} of the positions is out of bounds", run);
            rows = PrefixReader(m_codes, m_section, end_of_run, next);
            end_of_run = next;
            frame_in_front = 0;
        }
        uint32_t frame = 0;
        if (site > table.sites_without_code)
            frame = table.sites[site - table.sites_without_code - 1].inline_frame;
        else if (site >= first_inline_site)
            frame = table.inline_frames[site - first_inline_site].parent;
        PositionState& state = states[frame];
        if (run_of_state[frame] != run) {
            state = entry.own;
            run_of_state[frame] = run;
        }
        const unsigned code = (!entry.follows_inline_frames ? 0 : frame == frame_in_front ? 1 : 2) * 3 + state.previous_row;
        frame_in_front = frame;

        read_row(rows, code, state);
        if (state.line < 0 || state.line > none || state.column < 0 || state.column > none)
            fail("site {} is in line {}, column {}", site, state.line, state.column);
        positions.push_back(position_of(state));
    }
    rows.align();
    if (rows.place() != entry.end)
        fail("the positions of function {} end at 0x{:x} instead of 0x{:x}", unit, rows.place(), entry.end);
    return positions;
}

QuotedSources::QuotedSources(const Image& image)
    : m_image(image)
    , m_groups(image.table("quotedSourceGroups"))
    , m_rows(image.table("quotedSourceRows"))
    , m_text(image.table("quotedSourceText"))
{
}

QuotedSources::Group QuotedSources::group(uint32_t index) const
{
    return m_image.load<Group>(m_image.element(m_groups, index, sizeof(Group)));
}

// QuotedSourceRow (ir/schema/image-tables.def)
template<typename Found>
void QuotedSources::walk(uint32_t index, Found&& found) const
{
    constexpr unsigned rows_in_group = 32;
    const Group first = group(index);
    const uint64_t end = index + 1 < m_groups.count ? group(index + 1).rows : m_rows.count;
    uint64_t place = first.rows;
    auto number = [&] {
        uint64_t value = 0;
        for (unsigned shift = 0; shift < 64 && place < end; shift += 7) {
            uint8_t next = m_image.load<uint8_t>(m_image.element(m_rows, place++, 1));
            value |= static_cast<uint64_t>(next & 0x7f) << shift;
            if (!(next & 0x80))
                return value;
        }
        fail("a row of the quoted sources is cut off");
    };
    uint64_t line = first.line;
    uint64_t column = first.column;
    uint64_t start = 0;
    for (unsigned row = 0; row < rows_in_group && place < end; ++row) {
        uint64_t change = number();
        if (change & 1)
            column += change >> 1;
        else {
            line += change >> 1;
            column = number();
        }
        start += static_cast<uint64_t>(zigzag(number()));
        const uint64_t length = number();
        if (length > m_text.count || start > m_text.count - length)
            fail("quoted source {} of group {} is out of bounds", row, index);
        std::string_view text;
        if (length) {
            m_image.element(m_text, start + length - 1, 1);
            const uint8_t* bytes = m_image.bytes().data() + m_image.element(m_text, start, 1);
            text = { reinterpret_cast<const char*>(bytes), length };
        }
        if (found(line, column, text))
            return;
    }
    if (place != end)
        fail("the rows of group {} of the quoted sources do not end where the next ones start", index);
}

std::string_view QuotedSources::find(const SourcePosition& wanted) const
{
    auto key = [](const auto& place) { return std::tuple(place.module, place.line, place.column); };
    uint32_t first = 0;
    for (uint32_t end = m_groups.count; first < end;) {
        uint32_t middle = first + (end - first) / 2;
        if (key(group(middle)) > key(wanted))
            end = middle;
        else
            first = middle + 1;
    }
    std::string_view result;
    if (first && group(first - 1).module == wanted.module) {
        walk(first - 1, [&](uint64_t line, uint64_t column, std::string_view text) {
            if (line != wanted.line || column != wanted.column)
                return false;
            result = text;
            return true;
        });
    }
    return result;
}

void QuotedSources::check() const
{
    for (uint32_t index = 0; index < m_groups.count; ++index)
        walk(index, [](uint64_t, uint64_t, std::string_view) { return false; });
}

} // namespace bunaot

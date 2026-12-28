#include "side_table_reader.hpp"

#include <algorithm>
#include <array>

namespace bunaot {

namespace {

enum Code : unsigned {
    Flags, FrameChangesSize, FirstFrameChange, LaterFrameChange, Frame, FrameMapStart, FrameMapStartContinuation,
    FrameMapSize, HandlerRows, HandlerStart, HandlerSites, HandlerTarget, HandlerTargetContinuation, ConstructedCallee,
    CallSiteHead, CallSiteHeadContinuation, PrologueCheckCount, PrologueCall, PrologueCallContinuation, PrologueResume,
    SitesWithoutCode, InlineFrameCount, InlineFrameParent, InlineFunction, InlineFunctionContinuation, SitesWithDetails,
    SitesSkipped, SiteDetails, SiteDetailsContinuation, SiteDetailsAfterInlined, SiteDetailsAfterInlinedContinuation,
    CalledBuiltin, CalledBuiltinContinuation, Distance, DistanceContinuation, DistanceAfterDetails,
    DistanceAfterDetailsContinuation, Continuation,
    side_table_code_count,
};

constexpr uint64_t side_table_padding = 8;
constexpr unsigned sites_in_block = 64;
constexpr uint64_t size_of_checkpoint = 12;

bool names_builtin(CallSiteKind kind)
{
    return kind == CallSiteKind::InsideBuiltin
        || (kind >= CallSiteKind::InsideBuiltinCallee && kind <= CallSiteKind::ConstructInsideBuiltinCallee);
}

} // namespace

void SideTable::clear()
{
    flags = 0;
    frame = none;
    frame_changes.clear();
    first_frame_map = frame_map_words = 0;
    constructed_callees.clear();
    prologue_checks.clear();
    sites_without_code = 0;
    inline_frames.clear();
    handlers.clear();
    sites.clear();
    end = 0;
}

FrameRow frame_of(const Image& image, const SideTable& table)
{
    return image.load<FrameRow>(image.section_offset(Section::Frames, uint64_t { table.frame } * sizeof(FrameRow), sizeof(FrameRow)));
}

SideTableReader::SideTableReader(const Image& image)
    : m_section(image.section(Section::SideTables))
    , m_starts(image.function_starts())
    , m_codes(m_section, side_table_code_count)
    , m_function_count(image.table("functionRecordNumbers").count)
    , m_frame_count(static_cast<uint32_t>(image.section(Section::Frames).size() / sizeof(FrameRow)))
    , m_frame_map_words(image.section(Section::FrameMaps).size() / sizeof(uint32_t))
    , m_unit_of_offsets(image.is_x86() ? 1 : 4)
{
    if (m_section.size() < m_codes.size() + side_table_padding)
        fail("section SideTables has {} bytes", m_section.size());
    read_places(image);
}

// ImageFunctions (image/AOTImageFormat.h): a step from the place that a group of 32 has in common, or a place in a list.
void SideTableReader::read_places(const Image& image)
{
    constexpr uint16_t is_listed = 0x8000;
    const uint32_t count = image.header().function_count;
    if (count >= m_starts.size())
        fail("{} functions have {} starts", count, m_starts.size());
    if (image.section_word(Section::Functions, 2) != count)
        fail("the function table is of {} functions, not {}", image.section_word(Section::Functions, 2), count);
    const uint32_t listed = image.section_word(Section::Functions, 0);
    const bool has_whole_places = listed == none;
    const uint64_t first_group = 3 + (has_whole_places ? uint64_t { count } : (uint64_t { count } + 1) / 2);
    const uint64_t first_listed = first_group + (uint64_t { count } + 31) / 32 * 3;
    m_places.resize(count);
    for (uint32_t unit = 0; unit < count; ++unit) {
        if (has_whole_places) {
            m_places[unit] = image.section_word(Section::Functions, 3 + uint64_t { unit });
            continue;
        }
        uint16_t step = image.load<uint16_t>(image.section_offset(Section::Functions, 12 + uint64_t { unit } * 2, 2));
        if (!(step & is_listed))
            m_places[unit] = image.section_word(Section::Functions, first_group + unit / 32 * 3 + 2) + step;
        else if (uint32_t number = step & ~is_listed; number < listed)
            m_places[unit] = image.section_word(Section::Functions, first_listed + number);
        else
            fail("the side table of function {} is place {} of {}", unit, number, listed);
    }
}

// What is read of one table, in the order in which it is written.
struct SideTableReader::Stream {
    const SideTableReader& tables;
    SideTable& table;
    uint64_t unit_size;
    uint64_t limit; // of the section
    PrefixReader reader;
    // Whatever has a site takes some code, so that the size of the unit limits the work for hostile numbers.
    uint64_t most_sites { 2 * unit_size / tables.m_unit_of_offsets };
    uint64_t site_count { 0 };
    uint32_t inline_count { 0 };

    uint32_t offset_in_unit(uint64_t offset) const
    {
        if (offset > unit_size / tables.m_unit_of_offsets)
            fail("a side table goes on behind its function");
        return static_cast<uint32_t>(offset * tables.m_unit_of_offsets);
    }
    template<typename Read> void read_part(Read&&);

    struct Details {
        bool are_there { false };
        CallSiteKind kind { CallSiteKind::Plain };
        uint16_t builtin { 0xffff };
        uint32_t frame { 0 };
    };

    void read_frame_changes();
    void read_constructed_callees();
    void read_counts();
    void read_handlers();
    void read_inline_frames();
    std::array<Details, sites_in_block> read_details(unsigned count);
    void read_sites();
};

void SideTableReader::read(uint32_t unit, SideTable& table, Parts parts) const
{
    table.clear();
    const uint64_t limit = m_section.size() - side_table_padding;
    if (m_places[unit] < m_codes.size() || m_places[unit] >= limit)
        fail("the side table is at 0x{:x}", m_places[unit]);
    Stream stream { *this, table, m_starts[unit + 1] - m_starts[unit], limit,
        PrefixReader(m_codes, m_section, m_places[unit], limit) };
    table.flags = stream.reader.byte(Flags);
    if (table.flags & 0x40)
        fail("side table with the flags 0x{:x}", table.flags);
    stream.read_frame_changes();
    if (table.flags & SideTable::HasFrameMaps) {
        table.first_frame_map = stream.reader.number32(FrameMapStart, FrameMapStartContinuation);
        table.frame_map_words = stream.reader.number32(FrameMapSize, Continuation);
        if (uint64_t { table.first_frame_map } + table.frame_map_words > m_frame_map_words)
            fail("the frame maps of a function are out of bounds");
    }
    if (parts == Parts::Head)
        return;
    if (table.flags & SideTable::HasConstructedCallees)
        stream.read_constructed_callees();
    stream.read_counts();
    stream.reader.align();
    if (table.flags & SideTable::HasHandlers)
        stream.read_handlers();
    if (stream.inline_count)
        stream.read_inline_frames();
    if (stream.site_count)
        stream.read_sites();
    table.end = stream.reader.place();
}

void SideTableReader::Stream::read_frame_changes()
{
    uint64_t bytes = reader.number(FrameChangesSize, Continuation);
    if (!bytes)
        return;
    // The number of bytes is given, not that of the changes.
    uint64_t change = 0;
    uint64_t distance = 0;
    unsigned shift = 0;
    for (Code code = FirstFrameChange; bytes; --bytes, code = LaterFrameChange) {
        uint8_t next = reader.byte(code);
        distance |= static_cast<uint64_t>(next & 0x7f) << shift;
        if (next & 0x80) {
            shift += 7;
            if (shift > 28)
                fail("a frame change is too long");
            continue;
        }
        if (!distance && !table.frame_changes.empty())
            fail("a frame changes twice at one place");
        change += distance;
        table.frame_changes.push_back(offset_in_unit(change));
        distance = 0;
        shift = 0;
    }
    table.frame = reader.number32(Frame, Continuation);
    if (table.frame >= tables.m_frame_count)
        fail("frame {} of {}", table.frame, tables.m_frame_count);
}

void SideTableReader::Stream::read_constructed_callees()
{
    uint64_t bytes = reader.number(Continuation, Continuation);
    if (bytes > 10 * most_sites)
        fail("{} bytes of constructed callees", bytes);
    auto next_number = [&] {
        uint64_t value = 0;
        for (unsigned shift = 0; shift < 35; shift += 7) {
            if (!bytes--)
                break;
            uint8_t next = reader.byte(ConstructedCallee);
            value |= static_cast<uint64_t>(next & 0x7f) << shift;
            if (!(next & 0x80))
                return value;
        }
        fail("a constructed callee is cut off");
    };
    uint64_t site = 0;
    while (bytes) {
        uint64_t distance = next_number();
        uint64_t function = next_number();
        site += distance;
        if (!distance || site > none || function >= tables.m_function_count)
            fail("site {} constructs function {}", site, function);
        table.constructed_callees.emplace_back(static_cast<uint32_t>(site), static_cast<uint32_t>(function));
    }
}

void SideTableReader::Stream::read_counts()
{
    if (!(table.flags & SideTable::HasCallSites)) {
        if (table.flags & SideTable::HasInlineFrames)
            fail("inline frames without call sites");
        return;
    }
    uint64_t head = reader.number(CallSiteHead, CallSiteHeadContinuation);
    site_count = head >> 2;
    if (site_count > most_sites)
        fail("{} call sites in {} bytes", site_count, unit_size);
    if ((head & 1) != (table.flags & SideTable::HasInlineFrames))
        fail("a side table contradicts itself about inline frames");
    if (head & 2) {
        uint64_t checks = reader.number(PrologueCheckCount, Continuation);
        if (!checks || checks > most_sites)
            fail("{} checks of the stack", checks);
        for (; checks; --checks) {
            uint32_t call = offset_in_unit(reader.number(PrologueCall, PrologueCallContinuation));
            uint32_t resume = offset_in_unit(reader.number(PrologueResume, Continuation));
            table.prologue_checks.push_back({ call, resume });
        }
    }
    table.sites_without_code = reader.number32(SitesWithoutCode, Continuation);
    if (head & 1) {
        inline_count = reader.number32(InlineFrameCount, Continuation);
        if (inline_count > table.sites_without_code || inline_count > most_sites)
            fail("{} inline frames", inline_count);
    }
}

// A part that starts with its size in bytes.
template<typename Read> void SideTableReader::Stream::read_part(Read&& read)
{
    uint64_t size = reader.plain_number();
    uint64_t begin = reader.place();
    if (size > limit - begin)
        fail("a part of 0x{:x} bytes", size);
    PrefixReader part(tables.m_codes, tables.m_section, begin, begin + size);
    read(part);
    part.align();
    if (part.place() != part.end())
        fail("a part ends at 0x{:x} instead of 0x{:x}", part.place(), part.end());
    reader = PrefixReader(tables.m_codes, tables.m_section, begin + size, limit);
}

void SideTableReader::Stream::read_handlers()
{
    const uint64_t end_of_numbers = uint64_t { table.sites_without_code } + site_count + 1;
    read_part([&](PrefixReader& part) {
        uint64_t rows = part.number(HandlerRows, Continuation);
        if (rows > most_sites)
            fail("{} rows of handlers", rows);
        uint64_t end = 0;
        int64_t target = 0;
        for (; rows; --rows) {
            uint64_t first = end + part.number32(HandlerStart, Continuation);
            end = first + part.number32(HandlerSites, Continuation) + 1;
            uint64_t word = part.number(HandlerTarget, HandlerTargetContinuation);
            target += zigzag(word >> 2);
            if (end > end_of_numbers || target < 0 || target >= static_cast<int64_t>(unit_size))
                fail("a handler at {} for the sites {}..{}", target, first, end);
            table.handlers.push_back({ static_cast<uint32_t>(first), static_cast<uint32_t>(end), static_cast<uint32_t>(target),
                static_cast<HandlerType>(word & 3) });
        }
    });
}

void SideTableReader::Stream::read_inline_frames()
{
    table.inline_frames.reserve(inline_count);
    read_part([&](PrefixReader& part) {
        for (uint32_t number = 1; number <= inline_count; ++number) {
            uint64_t word = part.number(InlineFrameParent, Continuation);
            if (word >> 2 >= number)
                fail("inline frame {} is in {}", number, word >> 2);
            table.inline_frames.push_back({ static_cast<uint32_t>(word >> 2), none, (word & 1) != 0, (word & 2) != 0 });
        }
    });
    read_part([&](PrefixReader& part) {
        for (InlineFrame& frame : table.inline_frames)
            frame.function = part.number32(InlineFunction, InlineFunctionContinuation);
    });
}

// Of the next `count` sites: what is written of those that are no plain calls in the same inline frame as the last one.
std::array<SideTableReader::Stream::Details, sites_in_block> SideTableReader::Stream::read_details(unsigned count)
{
    std::array<Details, sites_in_block> details {};
    bool follows_inlined = false;
    unsigned site = 0;
    for (uint32_t left = reader.number32(SitesWithDetails, Continuation); left; --left) {
        site += std::min<uint32_t>(reader.number32(SitesSkipped, Continuation), sites_in_block);
        if (site >= count)
            fail("details of site {} of {}", site, count);
        uint64_t word = follows_inlined ? reader.number(SiteDetailsAfterInlined, SiteDetailsAfterInlinedContinuation)
                                        : reader.number(SiteDetails, SiteDetailsContinuation);
        follows_inlined = word > 15;
        if ((word & 15) > static_cast<unsigned>(CallSiteKind::AwaitedCall) || word >> 36)
            fail("a call site of kind {}", word & 15);
        Details& next = details[site++];
        next = { true, static_cast<CallSiteKind>(word & 15), 0xffff, static_cast<uint32_t>(word >> 4) };
        if (names_builtin(next.kind)) {
            uint32_t builtin = reader.number32(CalledBuiltin, CalledBuiltinContinuation);
            if (builtin >= 0xffff)
                fail("a call site in built-in {}", builtin);
            next.builtin = static_cast<uint16_t>(builtin);
        }
    }
    return details;
}

void SideTableReader::Stream::read_sites()
{
    // The checkpoints are there for random access. Here they tell whether all of this is understood.
    const uint64_t checkpoints = reader.place();
    const uint64_t first_block = checkpoints + (site_count - 1) / sites_in_block * size_of_checkpoint;
    if (first_block > limit)
        fail("the call sites are out of bounds");
    reader = PrefixReader(tables.m_codes, tables.m_section, first_block, limit);
    table.sites.reserve(site_count);
    uint64_t offset = 0;
    uint32_t inline_frame = 0;
    uint32_t number = table.sites_without_code;
    for (uint64_t first = 0; first < site_count; first += sites_in_block) {
        reader.align();
        if (first) {
            uint64_t checkpoint = checkpoints + (first / sites_in_block - 1) * size_of_checkpoint;
            if (load_from<uint32_t>(tables.m_section, checkpoint) != offset
                || load_from<uint32_t>(tables.m_section, checkpoint + 4) != reader.place() - first_block
                || load_from<uint32_t>(tables.m_section, checkpoint + 8) != inline_frame)
                fail("the call sites from {} on do not begin where they should", first);
        }
        const auto count = static_cast<unsigned>(std::min<uint64_t>(site_count - first, sites_in_block));
        const std::array<Details, sites_in_block> details = read_details(count);
        bool follows_details = false;
        for (unsigned site = 0; site < count; ++site) {
            const Details& next = details[site];
            offset += follows_details ? reader.number(DistanceAfterDetails, DistanceAfterDetailsContinuation)
                                      : reader.number(Distance, DistanceContinuation);
            follows_details = next.are_there;
            CallSiteKind kind = next.kind;
            if (kind == CallSiteKind::FirstRead) {
                // An odd one says how far the read of the callee is in front of the call, and is the call itself.
                if (next.frame & 1)
                    kind = CallSiteKind::Plain;
                else
                    inline_frame = next.frame >> 1;
            } else if (next.are_there)
                inline_frame = next.frame;
            if (inline_frame > inline_count)
                fail("inline frame {} of {}", inline_frame, inline_count);
            table.sites.push_back({ offset_in_unit(offset), ++number, inline_frame, kind, next.builtin });
        }
    }
    reader.align();
}

} // namespace bunaot

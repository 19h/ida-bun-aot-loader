#include "shared_reader.hpp"

#include <map>
#include <unordered_set>

namespace bunaot {

namespace {

constexpr uint8_t first_operand = 0; // of most stubs: rax, x0

// Behind a jump it aligns what follows.
bool is_arm64_nop(const CodeReader& reader, uint32_t at)
{
    return load_from<uint32_t>(reader.bytes(), at) == 0xd503201f;
}

// An ARM64 instruction with zeros where it holds the distance to another place.
constexpr uint32_t without_distance(uint32_t word)
{
    if ((word & 0x7c000000) == 0x14000000) // b, bl
        return word & 0xfc000000;
    if ((word & 0xff000010) == 0x54000000 || (word & 0x7e000000) == 0x34000000 || (word & 0x3b000000) == 0x18000000)
        return word & 0xff00001f; // b.cond, cbz, ldr of a literal
    if ((word & 0x7e000000) == 0x36000000) // tbz
        return word & 0xfff8001f;
    if ((word & 0x1f000000) == 0x10000000) // adr, adrp
        return word & 0x9f00001f;
    return word;
}

// The same for the constant of movz, movn and movk. Numbers to compare with come from there as well.
constexpr uint32_t without_number(uint32_t word)
{
    return (word & 0x1f800000) == 0x12800000 ? word & 0xffe0001f : word;
}

} // namespace

void SharedCodeReader::decode()
{
    m_flow.reserve(size() / 4);
    RegisterValues registers(m_reader, m_runtime_entries);
    bool is_behind = true;
    for (uint32_t at = 0; at < size();) {
        Step step;
        if (!m_reader.read(at, step)) {
            is_behind = false;
            registers.clear();
            at += m_reader.is_x86() ? 1 : 4;
            continue;
        }
        m_marks[at] |= is_instruction | (is_behind ? is_behind_end : 0);
        const bool has_target =
            step.kind == Step::Kind::Jump || step.kind == Step::Kind::Branch || step.kind == Step::Kind::Call;
        const uint32_t target =
            has_target && step.value >= 0 && step.value < size() ? static_cast<uint32_t>(step.value) : none;
        const bool is_padding = step.is_padding || (is_behind && !m_reader.is_x86() && is_arm64_nop(m_reader, at));
        m_flow.push_back({ at, target, step.kind, step.length, is_padding, step.is_return });
        if (step.kind == Step::Kind::CallIndirect || step.kind == Step::Kind::JumpIndirect) {
            if (std::optional<uint32_t> entry = registers.entry_called_by(step))
                m_runtime_calls.push_back({ at, *entry });
        }
        is_behind = step.ends_flow() || is_padding;
        if (is_behind || step.kind == Step::Kind::Call || step.kind == Step::Kind::CallIndirect)
            registers.clear();
        else
            registers.apply(step);
        at += step.length;
    }
    for (const Flow& flow : m_flow) {
        if (flow.target != none && flow.kind != Step::Kind::Call)
            m_marks[flow.target] |= is_branch_target;
    }
}

namespace {

// What a piece of code in front of a stub loads from the frame of its caller.
class PlacesOfCaller {
public:
    explicit PlacesOfCaller(const CodeReader& reader)
        : m_reader(reader)
    {
    }

    // Whether this only makes an address for what follows: ARM64 has no load from far down in a large frame.
    bool is_address(const Step& step)
    {
        const bool is_far = !m_reader.is_x86() && step.kind == Step::Kind::Address && step.to == register_for_address
            && step.base == m_reader.frame() && step.index == Step::no;
        if (is_far)
            m_far = step.displacement;
        else if (step.written >> register_for_address & 1)
            m_far.reset();
        return is_far;
    }
    std::optional<OperandSource> source(uint8_t base, int32_t displacement) const
    {
        using Kind = OperandSource::Kind;
        if (base == m_reader.frame() || base == m_reader.stack())
            return OperandSource { base == m_reader.frame() ? Kind::Frame : Kind::Stack, 0, displacement, 0 };
        const int64_t sum = int64_t { m_far.value_or(0) } + displacement;
        if (!m_far || base != register_for_address || !std::in_range<int32_t>(sum))
            return std::nullopt;
        return OperandSource { .kind = Kind::Frame, .displacement = static_cast<int32_t>(sum) };
    }
    // ARM64 loads two registers at once.
    bool load_pair(uint32_t at, std::span<OperandSource> sources) const
    {
        if (m_reader.is_x86())
            return false;
        uint32_t word;
        std::memcpy(&word, m_reader.bytes().data() + at, sizeof(word));
        const arm64::Instruction pair = arm64::decode(word);
        if (pair.operation != arm64::Operation::Load || !pair.is_pair || pair.is_vector || pair.destination >= 31
            || pair.second >= 31)
            return false;
        const std::optional<OperandSource> first = source(pair.first, static_cast<int32_t>(pair.immediate));
        const std::optional<OperandSource> second = source(pair.first, static_cast<int32_t>(pair.immediate + pair.size));
        if (!first || !second)
            return false;
        sources[pair.destination] = *first;
        sources[pair.second] = *second;
        return true;
    }

private:
    static constexpr uint8_t register_for_address = 17;

    const CodeReader& m_reader;
    std::optional<int32_t> m_far; // from the frame pointer, in that register
};

} // namespace

// What registers hold where paths meet: only what is the same on all of them.
class SharedCodeReader::MeetingPaths {
public:
    void leave_to(uint32_t target, uint32_t from, const Sources& sources)
    {
        const auto [place, is_new] = m_paths.try_emplace(target, sources);
        const bool is_changed = is_new || meet(place->second, sources);
        m_has_to_repeat |= is_changed && target <= from;
    }
    // Whether a way back changed what the code behind it, which was read before, starts with.
    bool has_to_repeat() { return std::exchange(m_has_to_repeat, false); }
    // `is_reached`: whether the code in front of it goes on here. Returns whether any path comes here.
    bool arrive(uint32_t at, bool is_reached, Sources& sources) const
    {
        const auto found = m_paths.find(at);
        if (found == m_paths.end())
            return is_reached;
        if (is_reached)
            meet(sources, found->second);
        else
            sources = found->second;
        return true;
    }

private:
    // Returns whether that changes the first.
    static bool meet(Sources& sources, const Sources& others)
    {
        bool is_changed = false;
        for (size_t reg = 0; reg < sources.size(); ++reg) {
            if (sources[reg] != others[reg] && sources[reg] != OperandSource {}) {
                sources[reg] = {};
                is_changed = true;
            }
        }
        return is_changed;
    }

    std::map<uint32_t, Sources> m_paths;
    bool m_has_to_repeat { false };
};

// Reads the code from `at` to the jump that ends it. Paths only become more alike, so that the loop ends.
bool SharedCodeReader::parse_piece(
    uint32_t at, Sources& sources, uint32_t& end, uint32_t& target, bool& has_fast_path) const
{
    constexpr unsigned most_rounds = 8;
    const Sources given = sources;
    const bool had_fast_path = has_fast_path;
    MeetingPaths paths;
    for (unsigned round = 0; round < most_rounds; ++round) {
        sources = given;
        has_fast_path = had_fast_path;
        if (!parse_piece(at, sources, end, target, has_fast_path, paths))
            return false;
        if (!paths.has_to_repeat())
            return true;
    }
    return false;
}

bool SharedCodeReader::parse_piece(uint32_t at, Sources& sources, uint32_t& end, uint32_t& target, bool& has_fast_path,
    MeetingPaths& paths) const
{
    using Kind = Step::Kind;
    using SourceKind = OperandSource::Kind;
    constexpr unsigned longest = 80;
    uint32_t reached = 0; // by jumps over a part of it
    const uint32_t start = at;
    bool is_reached = true;
    PlacesOfCaller places(m_reader);
    for (unsigned count = 0; count < longest; ++count) {
        Step step;
        if (!m_reader.read(at, step))
            return false;
        is_reached = paths.arrive(at, is_reached, sources);
        const bool is_address = places.is_address(step);
        if (is_address)
            sources[step.to] = {}; // the caller loses what it had there
        if (is_address || (!has_fast_path && places.load_pair(at, sources))) {
            at += step.length;
            continue;
        }
        OperandSource source;
        bool is_move = true;
        switch (step.kind) {
        case Kind::Jump:
            if (at >= reached) {
                if (step.value < 0 || step.value >= size())
                    return false;
                end = at + step.length;
                target = static_cast<uint32_t>(step.value);
                return true;
            }
            if (step.value >= start)
                paths.leave_to(static_cast<uint32_t>(step.value), at, sources);
            is_reached = false;
            is_move = false;
            break;
        case Kind::Move:
            is_move = step.to != Step::no && step.from != Step::no && step.size != 1 && step.size != 2;
            if (is_move)
                source = sources[step.from % sources.size()];
            break;
        case Kind::Constant:
            source = { .kind = SourceKind::Constant, .constant = static_cast<uint64_t>(step.value) };
            break;
        case Kind::Insert:
            source = sources[step.to % sources.size()];
            if (source.kind == SourceKind::Constant)
                source.constant =
                    (source.constant & ~(uint64_t { 0xffff } << step.scale)) | static_cast<uint64_t>(step.value);
            else
                source = {};
            break;
        case Kind::Load: {
            const std::optional<OperandSource> place =
                step.index == Step::no ? places.source(step.base, step.displacement) : std::nullopt;
            is_move = place.has_value();
            source = place.value_or(OperandSource {});
            break;
        }
        case Kind::Swap:
            std::swap(sources[step.to % sources.size()], sources[step.from % sources.size()]);
            at += step.length;
            continue;
        case Kind::Branch:
            is_move = false;
            if (step.value < start || step.value >= size())
                return false;
            paths.leave_to(static_cast<uint32_t>(step.value), at, sources);
            reached = std::max(reached, static_cast<uint32_t>(step.value));
            break;
        case Kind::End:
            if (step.is_padding || at + step.length > reached)
                return false;
            is_reached = false;
            is_move = false;
            break;
        case Kind::Call:
        case Kind::CallIndirect:
        case Kind::JumpIndirect:
            return false;
        default:
            is_move = false;
            break;
        }
        if (!is_move && !has_fast_path) {
            // A jump table or a store is none of what these pieces do.
            if (count
                || (step.kind != Kind::Load && step.kind != Kind::Compare && step.kind != Kind::Other
                    && step.kind != Kind::Combine))
                return false;
            has_fast_path = true;
        }
        for (unsigned written = step.written; written; written &= written - 1)
            sources[static_cast<unsigned>(std::countr_zero(written))] = {};
        if (is_move && step.to < sources.size())
            sources[step.to] = source;
        at += step.length;
    }
    return false;
}

bool SharedCodeReader::add_thunk(uint32_t at)
{
    using SourceKind = OperandSource::Kind;
    constexpr unsigned most_jumps = 4;
    Sources sources = untouched();
    Thunk thunk { .start = at,
        .end = 0,
        .next = 0,
        .body = 0,
        .first_operand = static_cast<uint32_t>(m_operands.size()),
        .operand_count = 0,
        .has_fast_path = false,
        .moves_nothing = true };
    if (!parse_piece(at, sources, thunk.end, thunk.next, thunk.has_fast_path))
        return false;
    uint32_t body = thunk.next;
    for (unsigned jumps = 0; body >= m_start_of_thunks; ++jumps) {
        uint32_t end;
        bool has_fast_path = true; // which is not allowed here
        if (jumps == most_jumps || !has(body, is_instruction) || !parse_piece(body, sources, end, body, has_fast_path))
            return false;
    }
    if (!has(body, is_instruction))
        return false;
    thunk.body = body;
    for (uint8_t reg = 0; reg < sources.size(); ++reg) {
        const OperandSource& source = sources[reg];
        if (source.kind == SourceKind::Register && source.reg == reg)
            continue;
        m_operands.push_back({ reg, source });
        ++thunk.operand_count;
    }
    thunk.moves_nothing = !thunk.operand_count && !thunk.has_fast_path;
    m_marks[at] |= is_thunk | is_entry;
    m_thunks.push_back(thunk);
    return true;
}

void SharedCodeReader::read_thunks(uint32_t last_stub)
{
    // x86-64 fills the end of the stubs up to a multiple of 16 with hlt. Without that, thunks start behind the last code
    // that they cannot consist of, wherever there is something that looks like one.
    size_t last_call = 0;
    for (size_t index = 0; index < m_flow.size(); ++index) {
        if (m_flow[index].kind == Step::Kind::Call || m_flow[index].kind == Step::Kind::CallIndirect)
            last_call = index;
    }
    m_start_of_thunks = size();
    uint32_t behind_end = none;
    for (size_t index = last_call; index < m_flow.size(); ++index) {
        const Flow& flow = m_flow[index];
        const uint32_t end = flow.at + flow.length;
        const bool ends = index + 1 == m_flow.size() || !m_flow[index + 1].is_padding;
        if (m_reader.is_x86() && flow.is_padding && ends && end % 16 == 0 && flow.at >= last_stub) {
            m_start_of_thunks = end;
            break;
        }
        if (behind_end == none && flow.at > last_stub && ends_flow(flow.kind) && ends)
            behind_end = end;
    }
    if (m_start_of_thunks == size() && behind_end != none)
        m_start_of_thunks = behind_end;

    constexpr unsigned most_failures = 1000;
    unsigned failures = 0;
    for (size_t index = flow_at(m_start_of_thunks); index < m_flow.size() && failures < most_failures;) {
        const uint32_t at = m_flow[index].at;
        if (m_flow[index].is_padding) {
            ++index;
            continue;
        }
        if (add_thunk(at)) {
            failures = 0;
            const uint32_t end = m_thunks.back().end;
            while (index < m_flow.size() && m_flow[index].at < end)
                ++index;
            continue;
        }
        ++failures;
        while (index < m_flow.size() && !ends_flow(m_flow[index].kind))
            ++index;
        ++index;
    }
    if (!m_reader.is_x86())
        drop_stubs_among_thunks();
}

// The last stubs are those that hold a number of the program, and some look like thunks. Thunks are in the order of the
// stubs that they go to, except for entries of the same one, so that their targets go up once from the lowest.
void SharedCodeReader::drop_stubs_among_thunks()
{
    uint64_t way_down = 0;
    size_t first = m_thunks.size();
    while (first-- > 1) {
        const uint32_t before = m_thunks[first - 1].body;
        way_down += before - std::min(before, m_thunks[first].body);
        if (way_down > m_start_of_thunks / 2)
            break;
    }
    if (way_down <= m_start_of_thunks / 2)
        return;
    m_start_of_thunks = m_thunks[first].start;
    for (const Thunk& stub : std::span(m_thunks).first(first))
        m_marks[stub.start] &= static_cast<uint8_t>(~is_thunk);
    m_thunks.erase(m_thunks.begin(), m_thunks.begin() + static_cast<ptrdiff_t>(first));
}

// What one thread finds in its part of the functions.
class SharedCodeReader::FunctionScan {
public:
    FunctionScan(const SharedCodeReader& shared, const CodeReader& functions)
        : m_shared(shared)
        , m_functions(functions)
        , m_index(shared.size())
    {
    }

    void scan(uint32_t start, uint32_t end);

    std::vector<TargetUse> uses;
    std::vector<GivenNumbers> numbers;

private:
    struct Call {
        uint32_t next; // what is behind it
        size_t use;
    };

    // Returns the index in `uses`, or nothing if this is no place of the shared code.
    std::optional<size_t> note(int64_t target, bool is_call);
    void follow(const Step& step);

    const SharedCodeReader& m_shared;
    const CodeReader& m_functions;
    std::vector<uint32_t> m_index;                            // by offset: 1 + that in `uses`
    std::vector<std::array<uint32_t, 32>> m_index_of_numbers; // 1 + that in `numbers`
    // Of the present function:
    std::vector<Call> m_calls;
    std::vector<uint32_t> m_labels;
    uint32_t m_known { 0 }; // registers that hold a constant
    std::array<uint64_t, 32> m_values {};
};

std::optional<size_t> SharedCodeReader::FunctionScan::note(int64_t target, bool is_call)
{
    uint32_t at = none;
    if (const auto next = std::ranges::upper_bound(m_shared.m_copies, target); next != m_shared.m_copies.begin()) {
        const uint32_t copy = *std::prev(next);
        if (target - copy < m_shared.size())
            at = static_cast<uint32_t>(target - copy);
    }
    if (at == none || !m_shared.has(at, is_instruction))
        return std::nullopt;
    if (!m_index[at]) {
        uses.push_back({ .at = at });
        m_index_of_numbers.emplace_back();
        m_index[at] = static_cast<uint32_t>(uses.size());
    }
    const size_t index = m_index[at] - 1;
    ++(is_call ? uses[index].calls : uses[index].jumps);
    uses[index].constants |= m_known;
    if (m_shared.has(at, is_thunk))
        return index;
    std::array<uint32_t, 32>& indices = m_index_of_numbers[index];
    for (unsigned rest = m_known; rest; rest &= rest - 1) {
        const unsigned reg = static_cast<unsigned>(std::countr_zero(rest));
        if (!indices[reg]) {
            numbers.push_back({ .at = at, .reg = static_cast<uint8_t>(reg) });
            indices[reg] = static_cast<uint32_t>(numbers.size());
        }
        numbers[indices[reg] - 1].add(m_values[reg]);
    }
    return index;
}

// Keeps the constants in the registers.
void SharedCodeReader::FunctionScan::follow(const Step& step)
{
    using Kind = Step::Kind;
    const bool has_target = step.to < m_values.size();
    switch (step.kind) {
    case Kind::Branch:
        return;
    case Kind::Call: case Kind::CallIndirect: case Kind::Jump: case Kind::JumpIndirect: case Kind::End:
        m_known = 0;
        return;
    case Kind::Constant:
        if (has_target) {
            m_values[step.to] = static_cast<uint64_t>(step.value);
            m_known |= 1u << step.to;
        }
        return;
    case Kind::Insert:
        if (has_target)
            m_values[step.to] =
                (m_values[step.to] & ~(uint64_t { 0xffff } << step.scale)) | static_cast<uint64_t>(step.value);
        return;
    case Kind::Move:
        if (has_target && step.from < m_values.size() && m_known >> step.from & 1) {
            m_values[step.to] = m_values[step.from];
            m_known |= 1u << step.to;
            return;
        }
        break;
    case Kind::Swap: {
        std::swap(m_values[step.to % m_values.size()], m_values[step.from % m_values.size()]);
        const uint32_t both = 1u << step.to | 1u << step.from;
        if (std::popcount(m_known & both) == 1)
            m_known ^= both;
        return;
    }
    default:
        break;
    }
    m_known &= ~step.written;
}

void SharedCodeReader::FunctionScan::scan(uint32_t start, uint32_t end)
{
    constexpr uint8_t test_eax = 0xa9;
    m_calls.clear();
    m_labels.clear();
    m_known = 0;
    m_values = {};
    Step step;
    for (uint32_t at = start; at < end && m_functions.read(at, step); at += step.length) {
        const uint32_t next = at + step.length;
        if (step.kind == Step::Kind::Call) {
            if (const std::optional<size_t> use = note(step.value, true)) {
                m_calls.push_back({ next, *use });
                // On ARM64 there always is a word behind a call, which says nothing.
                uses[*use].words += !m_functions.is_x86() || (next < end && m_functions.bytes()[next] == test_eax);
            }
        } else if (step.kind == Step::Kind::Jump || step.kind == Step::Kind::Branch) {
            if (step.value < m_shared.size() || m_shared.m_copies.size() > 1)
                note(step.value, false);
            if (step.value >= start && step.value < end)
                m_labels.push_back(static_cast<uint32_t>(step.value));
        }
        follow(step);
    }
    std::ranges::sort(m_labels);
    for (const Call& call : m_calls) {
        uses[call.use].dead_ends += call.next >= end || std::ranges::binary_search(m_labels, call.next)
            || (m_functions.read(call.next, step) && step.kind == Step::Kind::End && !step.is_return);
    }
}

namespace {

// Sorts by place and adds up what is of the same one.
template<typename Entry, typename Place> void unite(std::vector<Entry>& entries, Place place)
{
    std::ranges::sort(entries, {}, place);
    size_t kept = 0;
    for (const Entry& entry : entries) {
        if (kept && place(entries[kept - 1]) == place(entry))
            entries[kept - 1].add(entry);
        else
            entries[kept++] = entry;
    }
    entries.erase(entries.begin() + static_cast<ptrdiff_t>(kept), entries.end());
}

}

void SharedCodeReader::scan_functions()
{
    const std::span<const uint32_t> starts = m_image.function_starts();
    if (starts.size() < 2 || !size())
        return;
    const uint64_t end_of_functions = std::min<uint64_t>(m_image.header().functions_end, m_image.code().size());
    const CodeReader functions(m_image.code().first(end_of_functions), m_image.is_x86());

    std::vector<std::optional<FunctionScan>> parts(max_workers);
    // In parts of the same size: some functions are thousands of times larger than others.
    parallel_for(starts.back() - starts.front(), [&](size_t first_byte, size_t last_byte, unsigned number) {
        auto unit_at = [&](size_t place) {
            return static_cast<size_t>(std::ranges::lower_bound(starts, starts.front() + place) - starts.begin());
        };
        FunctionScan part(*this, functions);
        const size_t last = unit_at(last_byte);
        for (size_t unit = unit_at(first_byte); unit < last; ++unit)
            part.scan(starts[unit], static_cast<uint32_t>(std::min<uint64_t>(starts[unit + 1], end_of_functions)));
        parts[number].emplace(std::move(part));
    });
    for (std::optional<FunctionScan>& part : parts) {
        if (!part)
            continue;
        m_uses.insert(m_uses.end(), part->uses.begin(), part->uses.end());
        m_numbers.insert(m_numbers.end(), part->numbers.begin(), part->numbers.end());
        part.reset();
    }
    unite(m_uses, [](const TargetUse& use) { return use.at; });
    unite(m_numbers, [](const GivenNumbers& one) { return std::pair(one.at, one.reg); });
}

std::optional<Step> SharedCodeReader::move_at(size_t index) const
{
    const Flow& flow = m_flow[index];
    Step step;
    if (flow.kind != Step::Kind::Move || index + 1 >= m_flow.size() || flow.at + flow.length != m_flow[index + 1].at
        || !m_reader.read(flow.at, step) || !step.is_wide || step.to == Step::no || step.from == Step::no)
        return std::nullopt;
    return step;
}

std::vector<size_t> SharedCodeReader::fronts_of(size_t index) const
{
    std::vector<size_t> result;
    if (!index)
        return result;
    std::optional<Step> move = move_at(index - 1);
    if (!move)
        return result;
    if (move->to == first_operand && move->from != first_operand && index > 1) {
        result.push_back(--index);
        move = move_at(index - 1);
    }
    if (!move || move->from != first_operand || move->to == first_operand || !has(m_flow[index - 1].at, is_behind_end))
        return {};
    result.push_back(index - 1);
    return result;
}

void SharedCodeReader::find_entries(std::span<const uint32_t> known)
{
    auto add = [&](uint32_t at, uint8_t marks = 0) {
        if (has(at, is_instruction))
            m_marks[at] |= is_entry | marks;
    };
    // Functions also go into the middle of a thunk, behind its first moves, and to the end that several share.
    for (const TargetUse& use : m_uses) {
        if (use.at >= m_start_of_thunks && !has(use.at, is_thunk))
            add_thunk(use.at);
    }
    std::ranges::sort(m_thunks, {}, &Thunk::start);
    for (uint32_t at : known)
        add(at);
    for (const Thunk& thunk : m_thunks)
        add(thunk.body);
    for (const Flow& flow : m_flow) {
        if (flow.kind == Step::Kind::Call && flow.target != none)
            add(flow.target);
    }
    for (const TargetUse& use : m_uses)
        add(use.at);
    // Stubs that put a number in a register for another one. That is not called by itself.
    std::vector<uint32_t> work = entries_of_stubs();
    while (!work.empty()) {
        const std::optional<Tail> found = tail(work.back());
        work.pop_back();
        if (found && found->target < m_start_of_thunks && has(found->target, is_behind_end)
            && !has(found->target, is_entry)) {
            add(found->target);
            work.push_back(found->target);
        }
    }
    for (const Flow& flow : m_flow) {
        if (flow.at < m_start_of_thunks && !flow.is_padding && has(flow.at, is_behind_end))
            m_marks[flow.at] |= is_possible;
    }
    for (size_t index = m_flow.size(); index-- > 0;) {
        if (m_marks[m_flow[index].at] & (is_entry | is_possible) && m_flow[index].at < m_start_of_thunks
            && !has(m_flow[index].at, is_front))
            mark_fronts(index);
    }
}

void SharedCodeReader::mark_fronts(size_t index)
{
    const uint8_t marks = m_marks[m_flow[index].at] & (is_entry | is_possible);
    for (size_t front : fronts_of(index)) {
        uint8_t& mark = m_marks[m_flow[front].at];
        mark = static_cast<uint8_t>((mark & ~is_possible) | (mark & is_entry ? 0 : marks) | is_front);
    }
}

void SharedCodeReader::add_possible_entries_behind(uint32_t at)
{
    const size_t index = flow_at(at);
    const std::optional<Step> move = has(at, is_behind_end) ? move_at(index) : std::nullopt;
    if (!move || move->from != first_operand || move->to == first_operand)
        return;
    add_possible_entry(m_flow[index + 1].at);
    if (const std::optional<Step> second = move_at(index + 1);
        second && second->to == first_operand && second->from != first_operand)
        add_possible_entry(m_flow[index + 2].at);
}

void SharedCodeReader::add_entry(uint32_t at)
{
    m_marks[at] |= is_entry;
    mark_fronts(flow_at(at));
}

std::vector<uint32_t> SharedCodeReader::entries_of_stubs() const
{
    std::vector<uint32_t> result;
    for (const Flow& flow : m_flow) {
        if (m_marks[flow.at] & (is_entry | is_possible) && !(m_marks[flow.at] & is_thunk))
            result.push_back(flow.at);
    }
    return result;
}

std::optional<SharedCodeReader::Head> SharedCodeReader::head(uint32_t at, uint8_t reg, uint32_t number) const
{
    constexpr unsigned longest = 100;
    RegisterValues registers(m_reader, m_runtime_entries);
    if (reg != Step::no)
        registers.set(reg, { .kind = Value::Kind::Constant, .constant = number });
    bool has_number = reg != Step::no;
    bool has_frame = false;
    const uint8_t first_argument = m_reader.is_x86() ? static_cast<uint8_t>(x86::rdi) : static_cast<uint8_t>(arm64::x0);
    std::array<uint8_t, 32> sources = Head::registers_themselves();
    Step step;
    for (unsigned count = 0; count < longest && m_reader.read(at, step); ++count) {
        switch (step.kind) {
        case Step::Kind::Jump:
            has_number |= count <= 3 && !has_frame;
            at = static_cast<uint32_t>(step.value);
            continue;
        case Step::Kind::JumpIndirect:
        case Step::Kind::CallIndirect: {
            std::optional<uint32_t> entry = registers.entry_called_by(step);
            const bool is_jump = step.kind == Step::Kind::JumpIndirect;
            if (!entry || (!is_jump && !has_number))
                return std::nullopt;
            return Head { *entry, registers.get(first_argument).kind == Value::Kind::Instance, is_jump, sources };
        }
        case Step::Kind::Branch:
        case Step::Kind::Call:
        case Step::Kind::End:
            return std::nullopt;
        case Step::Kind::Push:
        case Step::Kind::Store:
            has_frame = true;
            break;
        default:
            break;
        }
        registers.apply(step);
        const uint8_t source = step.kind == Step::Kind::Move && step.from < sources.size() ? sources[step.from] : Step::no;
        for (uint32_t written = step.written; written; written &= written - 1)
            sources[static_cast<size_t>(std::countr_zero(written))] = source;
        at += step.length;
    }
    return std::nullopt;
}

std::optional<SharedCodeReader::Tail> SharedCodeReader::tail(uint32_t at) const
{
    constexpr size_t longest = 1000;
    constexpr size_t longest_of_short = 24;
    const size_t first = flow_at(at);
    std::optional<Tail> found;
    uint32_t reached = at;
    bool is_all = true;
    bool has_call = false;
    for (size_t index = first; index < m_flow.size() && index - first < longest; ++index) {
        const Flow& flow = m_flow[index];
        if (index != first && has(flow.at, is_entry))
            return std::nullopt;
        if (flow.kind == Step::Kind::Branch && flow.target != none)
            reached = std::max(reached, flow.target);
        Step step;
        if (flow.kind == Step::Kind::Constant && m_reader.read(flow.at, step) && step.to != Step::no && step.value >= 0
            && step.value <= none)
            found = Tail { step.to, static_cast<uint32_t>(step.value), none, is_all,
                !has_call && index - first <= longest_of_short, false };
        else if (flow.kind == Step::Kind::Insert && found && m_reader.read(flow.at, step) && step.to == found->reg
            && step.scale == 16)
            found->number = (found->number & 0xffff) | static_cast<uint32_t>(step.value);
        else if (flow.kind == Step::Kind::Jump) {
            if (found && flow.target != none) {
                found->target = flow.target;
                if (reached <= flow.at)
                    return found;
            }
            found.reset();
        } else if (flow.kind == Step::Kind::Move && found && m_reader.read(flow.at, step) && step.to != found->reg)
            found->has_moves_behind = true;
        else
            found.reset();
        has_call |= flow.kind == Step::Kind::Call || flow.kind == Step::Kind::CallIndirect;
        is_all &= flow.kind == Step::Kind::Constant || flow.kind == Step::Kind::Insert || flow.kind == Step::Kind::Move;
        if (ends_flow(flow.kind) && reached <= flow.at)
            return std::nullopt;
    }
    return std::nullopt;
}

std::optional<std::pair<uint32_t, uint8_t>> SharedCodeReader::word_of_call(uint32_t at) const
{
    // mov rax, [rbp + 8]; mov eax, [rax + 1], which is behind the opcode of the word
    constexpr unsigned longest = 14;
    constexpr int32_t place_of_return_address = 8;
    const int32_t place_of_word = m_reader.is_x86() ? 1 : 0;
    uint8_t return_address = Step::no;
    Step step;
    for (unsigned count = 0; count < longest && m_reader.read(at, step); ++count, at += step.length) {
        if (step.ends_flow() || step.kind == Step::Kind::Call || step.kind == Step::Kind::CallIndirect)
            return std::nullopt;
        if (step.kind == Step::Kind::Load && step.index == Step::no) {
            if (step.base == return_address && return_address != Step::no && step.to != Step::no && step.size == 4
                && step.displacement == place_of_word)
                return std::pair(at + step.length, step.to);
            if (step.base == m_reader.frame() && step.displacement == place_of_return_address && step.size == 8) {
                return_address = step.to;
                continue;
            }
        }
        if (return_address != Step::no && step.written >> return_address & 1)
            return_address = Step::no;
    }
    return std::nullopt;
}

uint32_t SharedCodeReader::compared_length(uint32_t at) const
{
    constexpr size_t longest = 60;
    constexpr int32_t place_of_length = 4;
    std::vector<uint32_t> seen;
    std::deque<uint32_t> places { at };
    uint32_t length = 0;
    const uint8_t no_register = Step::no;
    uint8_t holder = no_register; // of the length, where it is loaded first
    while (!places.empty() && seen.size() < longest) {
        at = places.front();
        places.pop_front();
        Step step;
        while (seen.size() < longest && std::ranges::find(seen, at) == seen.end() && m_reader.read(at, step)) {
            seen.push_back(at);
            const bool is_length =
                step.has_memory && step.displacement == place_of_length && step.index == Step::no && step.size == 4;
            if (step.kind == Step::Kind::Compare && step.has_value
                && (is_length || (!step.has_memory && step.from == holder && holder != no_register))) {
                if (length && length != static_cast<uint32_t>(step.value))
                    return 0;
                length = static_cast<uint32_t>(step.value);
            }
            if (step.kind == Step::Kind::Load && is_length)
                holder = step.to;
            else if (holder != no_register && step.written >> holder & 1)
                holder = no_register;
            if (step.kind == Step::Kind::Jump) {
                at = static_cast<uint32_t>(step.value);
                continue;
            }
            if (step.ends_flow())
                break;
            if (step.kind == Step::Kind::Branch)
                places.push_back(static_cast<uint32_t>(step.value));
            at += step.length;
        }
    }
    return length;
}

SharedCodeReader::CodeHash SharedCodeReader::hash_of(uint32_t at) const
{
    auto hash = [](std::span<const uint8_t> bytes) {
        uint64_t result = fnv_start;
        for (uint8_t byte : bytes)
            result = (result ^ byte) * fnv_prime;
        return result;
    };
    std::array<uint8_t, 16> code {};
    if (!m_reader.is_x86()) {
        const uint32_t word = without_distance(load_from<uint32_t>(m_reader.bytes(), at));
        const uint32_t word_without_number = without_number(word);
        std::memcpy(code.data(), &word, 4);
        const uint64_t hash_of_word = hash(std::span(code).first(4));
        std::memcpy(code.data(), &word_without_number, 4);
        return { hash_of_word, hash(std::span(code).first(4)) };
    }
    x86::Instruction instruction;
    if (!x86::decode(m_reader.bytes().subspan(at), instruction))
        return {};
    // Jumps can be short or not, which depends on where they go.
    if (instruction.is_conditional_jump()) {
        code = { 0x0f, static_cast<uint8_t>(0x80 | (instruction.opcode & 15)) };
        return { hash(std::span(code).first(2)), hash(std::span(code).first(2)) };
    }
    if (instruction.is_jump() || instruction.is_call()) {
        code[0] = instruction.is_call() ? 0xe8 : 0xe9;
        return { hash(std::span(code).first(1)), hash(std::span(code).first(1)) };
    }
    const std::span bytes = std::span(code).first(instruction.length);
    std::ranges::copy(m_reader.bytes().subspan(at, instruction.length), bytes.begin());
    if (instruction.is_rip_relative)
        std::ranges::fill(bytes.last(instruction.immediate_size + 4).first(4), uint8_t { 0 });
    const uint64_t hash_of_code = hash(bytes);
    // mov and cmp with a register
    const bool has_number = instruction.map == x86::Map::OneByte && instruction.immediate_size == 4
        && ((instruction.opcode & 0xf8) == 0xb8
            || (instruction.opcode == 0x81 && instruction.mod == 3 && instruction.extension() == 7));
    if (!has_number)
        return { hash_of_code, hash_of_code };
    std::ranges::fill(bytes.last(4), uint8_t { 0 });
    return { hash_of_code, hash(bytes) };
}

void SharedCodeReader::hash_code()
{
    m_hashes.resize(static_cast<size_t>(
        std::ranges::lower_bound(m_flow, m_start_of_thunks, {}, &Flow::at) - m_flow.begin()));
    parallel_for(m_hashes.size(), [&](size_t first, size_t last, unsigned) {
        for (size_t index = first; index < last; ++index)
            m_hashes[index] = hash_of(m_flow[index].at);
    });
}

std::vector<SharedCodeReader::Operation> SharedCodeReader::operations_called_by(uint32_t at) const
{
    constexpr size_t longest = 4000;
    std::vector<Operation> result;
    std::vector<size_t> work { flow_at(at) };
    std::unordered_set<size_t> seen(work.begin(), work.end());
    auto go_to = [&](size_t index) {
        if (index < m_flow.size() && !has(m_flow[index].at, is_entry) && seen.size() < longest && seen.insert(index).second)
            work.push_back(index);
    };
    // What follows an instruction is on top, so that the first way through is the one without jumps.
    bool is_in_line = true;
    while (!work.empty()) {
        const size_t index = work.back();
        const Flow& flow = m_flow[index];
        work.pop_back();
        const auto call = std::ranges::lower_bound(m_runtime_calls, flow.at, {}, &RuntimeCall::at);
        if (call != m_runtime_calls.end() && call->at == flow.at
            && std::ranges::find(result, call->entry, &Operation::entry) == result.end())
            result.push_back({ call->entry, is_in_line });
        if ((flow.kind == Step::Kind::Jump || flow.kind == Step::Kind::Branch) && flow.target != none) {
            if (const size_t target = flow_at(flow.target); target < m_flow.size() && m_flow[target].at == flow.target)
                go_to(target);
        }
        if (ends_flow(flow.kind))
            is_in_line = false;
        else
            go_to(index + 1);
    }
    return result;
}

std::vector<bool> SharedCodeReader::returning(std::span<const uint32_t> never) const
{
    using Kind = Step::Kind;
    std::vector<bool> result(size());
    std::vector<bool> is_blocked(size());
    for (uint32_t at : never) {
        if (at < size())
            is_blocked[at] = true;
    }
    // Branches and calls by where they go.
    std::vector<std::pair<uint32_t, uint32_t>> sources; // target, index in m_flow
    for (size_t index = 0; index < m_flow.size(); ++index) {
        if (m_flow[index].target != none)
            sources.emplace_back(m_flow[index].target, static_cast<uint32_t>(index));
    }
    std::ranges::sort(sources);
    auto continues_at = [&](size_t index) { return index + 1 < m_flow.size() && result[m_flow[index + 1].at]; };

    std::vector<uint32_t> work;
    auto reach = [&](size_t index) {
        const uint32_t at = m_flow[index].at;
        if (!result[at] && !is_blocked[at]) {
            result[at] = true;
            work.push_back(static_cast<uint32_t>(index));
        }
    };
    for (size_t index = 0; index < m_flow.size(); ++index) {
        const Flow& flow = m_flow[index];
        if (flow.is_return || flow.kind == Kind::JumpIndirect
            || ((flow.kind == Kind::Jump || flow.kind == Kind::Branch) && flow.target == none))
            reach(index);
    }
    while (!work.empty()) {
        const uint32_t index = work.back();
        work.pop_back();
        if (index) {
            const Flow& before = m_flow[index - 1];
            const bool falls_through = !ends_flow(before.kind)
                && (before.kind != Kind::Call || before.target == none || result[before.target]);
            if (falls_through)
                reach(index - 1);
        }
        const uint32_t at = m_flow[index].at;
        for (auto source = std::ranges::lower_bound(sources, std::pair(at, 0u));
            source != sources.end() && source->first == at; ++source) {
            if (m_flow[source->second].kind != Kind::Call || continues_at(source->second))
                reach(source->second);
        }
    }
    return result;
}

} // namespace bunaot

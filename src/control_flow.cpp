#include "control_flow.hpp"

#include "code_steps.hpp"

#include <algorithm>
#include <unordered_map>
#include <unordered_set>

namespace bunaot {

using walk::Action;
using walk::Step;

namespace {

// Whether the instruction behind it is reached from elsewhere only.
bool ends_way(Action action)
{
    return action == Action::Jump || action == Action::JumpAway || action == Action::Return || action == Action::Trap;
}

bool is_jump(Action action) { return action == Action::Jump || action == Action::ConditionalJump; }

// Straight pieces of code and the ways between them.
struct Blocks {
    std::vector<uint32_t> starts;      // code offsets, ascending
    std::vector<uint32_t> first_edges; // by block, and the number of all
    std::vector<uint32_t> targets;     // blocks

    uint32_t at(uint32_t offset) const
    {
        return static_cast<uint32_t>(std::ranges::upper_bound(starts, offset) - starts.begin()) - 1;
    }
};

Blocks read_blocks(const Image& image, CodeRange range, std::span<const FlowEdge> more)
{
    Blocks blocks { { range.start }, {}, {} };
    std::vector<FlowEdge> edges(more.begin(), more.end());
    std::vector<uint32_t> jumps_away;
    std::vector<uint32_t> falls; // starts that the code in front of them does not run on to
    CodeSteps(image).for_each(range.start, range.end, [&](const Step& step) {
        const bool goes_inside = is_jump(step.action) && range.contains(static_cast<uint64_t>(step.value));
        // What takes the address of a place here has it jumped to later: where a generator goes on.
        const bool takes_address = step.action == Action::Address && step.memory.is_place
            && range.contains(static_cast<uint64_t>(step.memory.displacement));
        if (goes_inside)
            edges.push_back({ step.at, static_cast<uint32_t>(step.value) });
        else if (takes_address)
            edges.push_back({ step.at, static_cast<uint32_t>(step.memory.displacement) });
        if (step.action == Action::JumpAway)
            jumps_away.push_back(step.at);
        if (is_jump(step.action) || ends_way(step.action))
            blocks.starts.push_back(step.next);
        if (ends_way(step.action))
            falls.push_back(step.next);
    });
    for (const FlowEdge& edge : edges)
        blocks.starts.push_back(edge.to);
    // A way that leaves from the middle does not lead through the rest.
    for (const FlowEdge& edge : more) {
        CodeSteps steps(image);
        if (const std::span<const Step> found = steps.decode(edge.from, range.end); !found.empty())
            blocks.starts.push_back(found.front().next);
    }
    std::erase_if(blocks.starts, [&](uint32_t start) { return !range.contains(start); });
    std::ranges::sort(blocks.starts);
    blocks.starts.erase(std::ranges::unique(blocks.starts).begin(), blocks.starts.end());

    std::ranges::sort(falls);
    std::vector<std::pair<uint32_t, uint32_t>> pairs;
    std::vector<bool> is_reached(blocks.starts.size());
    auto add = [&](uint32_t from, uint32_t to) {
        pairs.emplace_back(from, to);
        is_reached[to] = true;
    };
    for (uint32_t block = 1; block < blocks.starts.size(); ++block) {
        if (!std::ranges::binary_search(falls, blocks.starts[block]))
            add(block - 1, block);
    }
    for (const FlowEdge& edge : edges)
        add(blocks.at(edge.from), blocks.at(edge.to));
    // A jump through a table can lead wherever nothing else does. The first of them stands for all.
    if (!jumps_away.empty()) {
        const uint32_t from = blocks.at(jumps_away.front());
        for (uint32_t offset : jumps_away) {
            if (const uint32_t block = blocks.at(offset); block != from)
                pairs.emplace_back(block, from);
        }
        for (uint32_t block = 1; block < blocks.starts.size(); ++block) {
            if (!is_reached[block])
                pairs.emplace_back(from, block);
        }
    }
    std::ranges::sort(pairs);
    blocks.first_edges.assign(blocks.starts.size() + 1, 0);
    for (auto [from, to] : pairs) {
        ++blocks.first_edges[from + 1];
        blocks.targets.push_back(to);
    }
    for (size_t block = 0; block < blocks.starts.size(); ++block)
        blocks.first_edges[block + 1] += blocks.first_edges[block];
    return blocks;
}

// Whether a block is on a way that leads back to it: Tarjan's algorithm for strongly connected components.
std::vector<bool> blocks_in_loops(const Blocks& blocks)
{
    struct Visit {
        uint32_t block;
        uint32_t next_edge;
    };
    const auto count = static_cast<uint32_t>(blocks.starts.size());
    std::vector<uint32_t> number(count); // in the order of the visits, from 1 on
    std::vector<uint32_t> lowest(count); // that the block leads back to
    std::vector<bool> is_open(count);
    std::vector<bool> result(count);
    std::vector<uint32_t> open;
    std::vector<Visit> visits;
    uint32_t last = 0;
    for (uint32_t root = 0; root < count; ++root) {
        if (number[root])
            continue;
        auto enter = [&](uint32_t block) {
            number[block] = lowest[block] = ++last;
            is_open[block] = true;
            open.push_back(block);
            visits.push_back({ block, blocks.first_edges[block] });
        };
        enter(root);
        while (!visits.empty()) {
            Visit& visit = visits.back();
            const uint32_t block = visit.block;
            if (visit.next_edge < blocks.first_edges[block + 1]) {
                const uint32_t target = blocks.targets[visit.next_edge++];
                if (target == block)
                    result[block] = true;
                if (!number[target])
                    enter(target);
                else if (is_open[target])
                    lowest[block] = std::min(lowest[block], number[target]);
                continue;
            }
            visits.pop_back();
            if (!visits.empty())
                lowest[visits.back().block] = std::min(lowest[visits.back().block], lowest[block]);
            if (lowest[block] != number[block])
                continue;
            const bool is_alone = open.back() == block;
            for (uint32_t member = none; member != block;) {
                member = open.back();
                open.pop_back();
                is_open[member] = false;
                if (!is_alone)
                    result[member] = true;
            }
        }
    }
    return result;
}

} // namespace

std::vector<bool> find_loops(
    const Image& image, CodeRange range, std::span<const FlowEdge> more, std::span<const uint32_t> places)
{
    const Blocks blocks = read_blocks(image, range, more);
    const std::vector<bool> loops = blocks_in_loops(blocks);
    std::vector<bool> result;
    result.reserve(places.size());
    for (uint32_t place : places)
        result.push_back(range.contains(place) && loops[blocks.at(place)]);
    return result;
}

uint32_t find_tail_call(const Image& image, CodeRange range, uint32_t from)
{
    constexpr unsigned longest_way = 32; // instructions that put arguments into their places
    CodeSteps steps(image);
    for (unsigned count = 0; count < longest_way && range.contains(from); ++count) {
        const std::span<const Step> found = steps.decode(from, range.end);
        if (found.empty())
            return none;
        const Step& step = found.back();
        if (step.action == Action::JumpAway
            || (step.action == Action::Jump && !range.contains(static_cast<uint64_t>(step.value))))
            return step.at;
        if (step.action == Action::Jump) {
            from = static_cast<uint32_t>(step.value);
            continue;
        }
        if (step.action == Action::ConditionalJump || step.action == Action::Call || step.action == Action::CallAway
            || ends_way(step.action))
            return none;
        from = step.next;
    }
    return none;
}

// ---- Caught exceptions -----------------------------------------------------------

namespace {

using walk::Condition;

// Constants in registers and in the frame. A `finally` that several ways lead to gets one that says what to do behind it.
class Numbers {
public:
    Numbers(bool is_x86, uint32_t frame_size)
        : m_frame(is_x86 ? static_cast<uint8_t>(x86::rbp) : static_cast<uint8_t>(arm64::fp))
        , m_stack(is_x86 ? walk::no_register : walk::arm64_sp)
        , m_cage(is_x86 ? static_cast<uint8_t>(x86::r14) : static_cast<uint8_t>(arm64::x25))
        , m_kept_by_calls(is_x86 ? 1u << x86::rbx | 1u << x86::r15 : 0xbff80000u)
        , m_frame_size(frame_size)
    {
    }

    void apply(const Step& step)
    {
        std::optional<uint64_t> number;
        switch (step.action) {
        case Action::Constant: number = static_cast<uint64_t>(step.value); break;
        case Action::Move: number = in_register(step.from); break;
        case Action::Load: number = in_memory(step.memory); break;
        // The lower half of the base of the cells is 0, so that code adds to it instead of loading a constant.
        case Action::Address:
            if (step.memory.base == m_cage && step.memory.index == walk::no_register)
                number = static_cast<uint64_t>(step.memory.displacement);
            break;
        case Action::Store: store(step.memory, in_register(step.from)); break;
        case Action::StoreConstant: store(step.memory, static_cast<uint64_t>(step.value)); break;
        case Action::Call: case Action::CallAway: forget_registers(~m_kept_by_calls); return;
        case Action::Exchange: forget_registers(walk::detail::bit_of(step.to) | walk::detail::bit_of(step.from)); return;
        default: break;
        }
        forget_registers(step.written);
        if (number && step.to != walk::no_register)
            set(first_register + step.to, number);
    }

    std::optional<uint64_t> in_register(uint8_t reg) const
    {
        return reg != walk::no_register ? get(first_register + reg) : std::nullopt;
    }
    std::optional<uint64_t> in_memory(const walk::Memory& memory) const
    {
        const std::optional<int64_t> slot = slot_of(memory);
        return slot ? get(*slot) : std::nullopt;
    }

    // Slots that are written once say nothing about the way that the code came: they are left out from here on. The set
    // must live as long as this and its copies.
    void leave_out(const std::unordered_set<int64_t>& slots) { m_left_out = &slots; }
    std::optional<int64_t> slot_of(const walk::Memory& memory) const
    {
        if (memory.is_place || memory.index != walk::no_register || memory.base == walk::no_register)
            return std::nullopt;
        return memory.base == m_frame ? std::optional(memory.displacement)
            : memory.base == m_stack  ? std::optional(memory.displacement - m_frame_size)
                                      : std::nullopt;
    }

    size_t size() const { return m_numbers.size(); }
    // Whether all that is known here is known there as well.
    bool is_part_of(const Numbers& other) const { return std::ranges::includes(other.m_numbers, m_numbers); }
    void keep_common(const Numbers& other)
    {
        std::erase_if(m_numbers, [&](const Fact& fact) { return !std::ranges::binary_search(other.m_numbers, fact); });
    }
    bool contradicts(const Numbers& other) const
    {
        return std::ranges::any_of(m_numbers, [&](const Fact& fact) {
            const std::optional<uint64_t> number = other.get(fact.first);
            return number && *number != fact.second;
        });
    }

private:
    using Fact = std::pair<int64_t, uint64_t>; // offset from the frame pointer or `first_register` and more, and the number
    static constexpr int64_t first_register = int64_t { 1 } << 40;

    std::optional<uint64_t> get(int64_t place) const
    {
        const auto known = std::ranges::lower_bound(m_numbers, place, {}, &Fact::first);
        return known != m_numbers.end() && known->first == place ? std::optional(known->second) : std::nullopt;
    }
    void set(int64_t place, std::optional<uint64_t> number)
    {
        const auto known = std::ranges::lower_bound(m_numbers, place, {}, &Fact::first);
        const bool is_there = known != m_numbers.end() && known->first == place;
        if (number && is_there)
            known->second = *number;
        else if (number)
            m_numbers.insert(known, { place, *number });
        else if (is_there)
            m_numbers.erase(known);
    }
    void store(const walk::Memory& memory, std::optional<uint64_t> number)
    {
        const std::optional<int64_t> slot = slot_of(memory);
        if (!slot || (m_left_out && m_left_out->contains(*slot)))
            return;
        const int64_t width = memory.width ? memory.width : 64;
        std::erase_if(m_numbers, [&](const Fact& fact) { return fact.first > *slot - 8 && fact.first < *slot + width; });
        if (width == 4 || width == 8)
            set(*slot, number);
    }
    void forget_registers(uint32_t registers)
    {
        std::erase_if(m_numbers, [&](const Fact& fact) {
            return fact.first >= first_register && registers >> (fact.first - first_register) & 1;
        });
    }

    uint8_t m_frame;
    uint8_t m_stack; // that code addresses the frame with as well
    uint8_t m_cage;
    uint32_t m_kept_by_calls;
    uint32_t m_frame_size;
    const std::unordered_set<int64_t>* m_left_out { nullptr };
    std::vector<Fact> m_numbers {}; // ascending
};

// Code that an exception for a handler comes through first, and what is known there then.
struct Entrance {
    uint32_t at;
    uint32_t handler;
    Numbers numbers;
};

// Follows exceptions from their handlers on.
class ExceptionWalk {
public:
    ExceptionWalk(const Image& image, const SharedCode& shared, CodeRange range, uint32_t frame_size)
        : m_shared(shared)
        , m_code(image)
        , m_range(range)
        , m_nothing(image.is_x86(), frame_size)
        , m_work_left((uint64_t { 1 } << 20) + uint64_t { work_for_byte } * (range.end - range.start))
    {
        std::unordered_set<int64_t> written_again;
        m_first_steps.assign(range.end - range.start, none);
        m_code.for_each(range.start, range.end, [&](const Step& step) {
            uint32_t& first = m_first_steps[step.at - range.start];
            first = std::min(first, static_cast<uint32_t>(m_steps.size()));
            m_steps.push_back(step);
            if (step.action != Action::Store && step.action != Action::StoreConstant)
                return;
            if (const std::optional<int64_t> slot = m_nothing.slot_of(step.memory);
                slot && !m_written_once.insert(*slot).second)
                written_again.insert(*slot);
        });
        std::erase_if(m_written_once, [&](int64_t slot) { return written_again.contains(slot); });
        m_nothing.leave_out(m_written_once);
    }

    struct Result {
        bool returns { false };
        bool is_thrown_on { false }; // by ThrowAfterCleanup
        bool is_cut_off { false };
        uint64_t steps { 0 };
        std::vector<uint32_t> others {}; // handlers that may get it next
    };

    void add_entrances(uint32_t handler, uint32_t at, std::vector<Entrance>& entrances)
    {
        constexpr unsigned longest = 32;
        Numbers numbers = m_nothing;
        for (unsigned count = 0; count < longest && m_range.contains(at); ++count) {
            const std::span<const Step> steps = steps_at(at);
            if (steps.empty())
                return;
            // The call that asks the runtime for the exception belongs to the handler alone.
            if (count)
                entrances.push_back({ at, handler, numbers });
            const Step& last = steps.back();
            if (last.action == Action::Jump && m_range.contains(static_cast<uint64_t>(last.value)))
                entrances.push_back({ static_cast<uint32_t>(last.value), handler, numbers });
            if (is_jump(last.action) || ends_way(last.action))
                return;
            for (const Step& step : steps)
                numbers.apply(step);
            at = last.next;
        }
    }

    // Where the function goes without an exception. To be called first.
    void follow_normal_ways(uint64_t most_steps)
    {
        follow(none, m_range.start, {}, most_steps);
        m_normal = std::exchange(m_seen, {});
    }

    // `entrances` ascend by address.
    Result follow(uint32_t handler, uint32_t at, std::span<const Entrance> entrances, uint64_t most_steps)
    {
        Result result;
        m_seen.clear();
        m_ways.assign(1, { at, m_nothing });
        while (!m_ways.empty()) {
            Way way = std::move(m_ways.back());
            m_ways.pop_back();
            m_compared.reset();
            while (true) {
                m_work_left -= std::min<uint64_t>(m_work_left, 1 + way.numbers.size());
                if (!m_range.contains(way.at) || result.steps == most_steps || !m_work_left) {
                    result.is_cut_off = true;
                    return result;
                }
                ++result.steps;
                for (const Entrance& entrance : std::ranges::equal_range(entrances, way.at, {}, &Entrance::at)) {
                    m_work_left -= std::min<uint64_t>(m_work_left, 1 + entrance.numbers.size() + result.others.size());
                    if (entrance.handler != handler && !entrance.numbers.contradicts(way.numbers)
                        && !std::ranges::contains(result.others, entrance.handler))
                        result.others.push_back(entrance.handler);
                }
                if (!go_on(way, result))
                    break;
            }
        }
        return result;
    }

private:
    struct Way {
        uint32_t at;
        Numbers numbers;
    };

    // Of the instruction at `at`.
    std::span<const Step> steps_at(uint32_t at)
    {
        const uint32_t first = m_first_steps[at - m_range.start];
        if (first == none)
            return m_code.decode(at, m_range.end);
        uint32_t end = first + 1;
        while (end < m_steps.size() && m_steps[end].at == at)
            ++end;
        return std::span(m_steps).subspan(first, end - first);
    }

    // Whether a jump on what was compared last is taken; nothing if that is not known.
    std::optional<bool> is_taken(Condition condition) const
    {
        if (!m_compared)
            return std::nullopt;
        const auto [number, constant] = *m_compared;
        switch (condition) {
        case Condition::Equal: return number == constant;
        case Condition::NotEqual: return number != constant;
        case Condition::Above: return number > constant;
        case Condition::NotAbove: return number <= constant;
        case Condition::Below: return number < constant;
        case Condition::NotBelow: return number >= constant;
        case Condition::Other: break;
        }
        return std::nullopt;
    }

    // One instruction. False at the end of the way.
    bool go_on(Way& way, Result& result)
    {
        const std::span<const Step> steps = steps_at(way.at);
        result.is_cut_off |= steps.empty();
        for (const Step& step : steps) {
            const auto target = static_cast<uint64_t>(step.value);
            switch (step.action) {
            case Action::Jump:
                if (!m_range.contains(target)) {
                    result.returns |= !ends_at(target, result);
                    return false;
                }
                way.at = static_cast<uint32_t>(target);
                return is_new(way, result);
            case Action::Call:
                if (ends_at(target, result))
                    return false;
                m_compared.reset();
                break;
            case Action::ConditionalJump: {
                const std::optional<bool> taken = is_taken(step.condition);
                if (taken != false) {
                    Way other { static_cast<uint32_t>(target), way.numbers };
                    if (!m_range.contains(target))
                        result.is_cut_off = true;
                    else if (is_new(other, result))
                        m_ways.push_back(std::move(other));
                }
                if (taken == true)
                    return false;
                break;
            }
            case Action::Return:
                result.returns = true;
                return false;
            case Action::JumpAway:
                result.is_cut_off = true;
                return false;
            case Action::Trap:
                return false;
            case Action::CompareConstant: {
                const std::optional<uint64_t> number
                    = step.to != walk::no_register ? way.numbers.in_register(step.to) : way.numbers.in_memory(step.memory);
                const uint64_t bits = step.width >= 8 ? ~uint64_t { 0 } : (uint64_t { 1 } << 8 * step.width) - 1;
                m_compared.reset();
                if (number)
                    m_compared.emplace(*number & bits, target & bits);
                break;
            }
            case Action::Move: case Action::Load: case Action::Store: case Action::StoreConstant:
                break; // the ones that leave the result of a comparison alone
            default:
                m_compared.reset();
                break;
            }
            way.numbers.apply(step);
        }
        if (!steps.empty())
            way.at = steps.back().next;
        return !steps.empty();
    }

    // Whether nothing comes back from code outside of the function.
    bool ends_at(uint64_t target, Result& result) const
    {
        const SharedEntry* entry = target < none ? m_shared.entry(static_cast<uint32_t>(target)) : nullptr;
        const bool is_thrown_on = entry && entry->name.contains("ThrowAfterCleanup");
        result.is_thrown_on |= is_thrown_on;
        return is_thrown_on || (entry && entry->noreturn);
    }

    // Whether it is worth while to go on. If too many ways come to one place, only what they have in common counts.
    bool is_new(Way& way, Result& result)
    {
        constexpr size_t most = 8;
        auto is_known = [&](const Numbers& known) { return known.is_part_of(way.numbers); };
        // From here on it is as if there had been no exception.
        if (const auto normal = m_normal.find(way.at);
            normal != m_normal.end() && !normal->second.is_reduced && std::ranges::any_of(normal->second.numbers, is_known)) {
            result.returns = true;
            return false;
        }
        Seen& seen = m_seen[way.at];
        for (const Numbers& known : seen.numbers)
            m_work_left -= std::min<uint64_t>(m_work_left, 1 + known.size());
        if (std::ranges::any_of(seen.numbers, is_known))
            return false;
        if (seen.numbers.size() == most) {
            seen.is_reduced = true;
            way.numbers.keep_common(seen.numbers.back());
            seen.numbers.pop_back();
        }
        m_work_left -= std::min<uint64_t>(m_work_left, uint64_t { work_to_keep } * way.numbers.size());
        seen.numbers.push_back(way.numbers);
        return true;
    }

    // By targets of jumps.
    struct Seen {
        std::vector<Numbers> numbers {};
        bool is_reduced { false };
    };

    // Steps, entrances, and numbers that are compared or kept, for all handlers together. The largest programs need 1900.
    static constexpr unsigned work_for_byte = 4096;
    static constexpr unsigned work_to_keep = 64;

    const SharedCode& m_shared;
    CodeSteps m_code;
    CodeRange m_range;
    Numbers m_nothing;
    uint64_t m_work_left;
    std::unordered_set<int64_t> m_written_once {};
    std::vector<Step> m_steps {};              // of all instructions, one after the other
    std::vector<uint32_t> m_first_steps {};    // by offset in the function
    std::vector<Way> m_ways {};
    std::optional<std::pair<uint64_t, uint64_t>> m_compared {}; // the number and the constant
    std::unordered_map<uint32_t, Seen> m_seen {};
    std::unordered_map<uint32_t, Seen> m_normal {};
};

} // namespace

std::vector<CaughtExceptions::Kind> CaughtExceptions::classify(
    CodeRange range, uint32_t frame_size, std::span<const uint32_t> handlers) const
{
    // What an exception leads to shows within a few steps or not at all.
    constexpr uint64_t most_steps = 4096;
    ExceptionWalk walk(m_image, m_shared, range, frame_size);
    walk.follow_normal_ways(most_steps + uint64_t { 4 } * (range.end - range.start));
    uint64_t steps_left = most_steps + uint64_t { 16 } * (range.end - range.start);
    std::vector<Entrance> entrances;
    for (uint32_t index = 0; index < handlers.size(); ++index)
        walk.add_entrances(index, handlers[index], entrances);
    std::ranges::sort(entrances, {}, &Entrance::at);

    std::vector<ExceptionWalk::Result> results;
    std::vector<Kind> kinds;
    for (uint32_t index = 0; index < handlers.size(); ++index) {
        const ExceptionWalk::Result& result
            = results.emplace_back(walk.follow(index, handlers[index], entrances, std::min(steps_left, most_steps)));
        steps_left -= result.steps;
        const bool is_clear = !result.is_cut_off && result.others.empty() && !(result.is_thrown_on && result.returns);
        kinds.push_back(!is_clear ? Kind::Unclear : result.is_thrown_on ? Kind::Finally : Kind::Catch);
    }
    // What gets into a `finally` that throws everything on, but does not end there, was not thrown on by the first handler.
    for (uint32_t index = 0; index < handlers.size(); ++index) {
        const ExceptionWalk::Result& result = results[index];
        if (!result.is_cut_off && !result.is_thrown_on && !result.others.empty()
            && std::ranges::all_of(result.others, [&](uint32_t other) { return kinds[other] == Kind::Finally; }))
            kinds[index] = Kind::Catch;
    }
    return kinds;
}

} // namespace bunaot

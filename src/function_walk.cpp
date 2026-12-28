#include "function_walk.hpp"

#include "side_tables.hpp"

#include <algorithm>
#include <bit>
#include <limits>

namespace bunaot {

using walk::Action;
using walk::Condition;
using walk::Memory;
using walk::State;
using walk::Step;
using walk::Tracker;
using walk::Value;
using Kind = walk::Value::Kind;

std::optional<uint32_t> shape_tested_by(const Comparison& comparison, const Objects& objects)
{
    if (!comparison.object || comparison.index || comparison.width != 4 || comparison.displacement != offset_of_shape_word
        || !comparison.constant || !(*comparison.constant & is_shape_with_known_keys))
        return std::nullopt;
    const uint32_t shape = 0u - (static_cast<uint32_t>(*comparison.constant) | is_not_marked);
    return objects.find_layout(shape) ? std::optional(shape) : std::nullopt;
}

std::optional<uint32_t> small_value_tested_by(
    const Step& step, const Comparison& comparison, const Step* jump, const Tracker& tracker)
{
    if (step.width != 8 || !comparison.constant || comparison.place || *comparison.constant < 2 || *comparison.constant >= 64
        || !jump)
        return std::nullopt;
    if (!step.memory.is_used) {
        const Value& value = tracker.in(step.to);
        const Kind kind = value.kind;
        if (Tracker::is_computed(value)
            || (kind != Kind::Unknown && kind != Kind::Loaded && kind != Kind::InstanceField && kind != Kind::Entry))
            return std::nullopt;
    }
    // Everything above "undefined" is a cell or a number.
    const bool is_equality = jump->condition == Condition::Equal || jump->condition == Condition::NotEqual;
    const bool is_order = jump->condition == Condition::Above || jump->condition == Condition::NotAbove;
    return is_equality || (is_order && *comparison.constant == undefined_value)
        ? std::optional(static_cast<uint32_t>(*comparison.constant))
        : std::nullopt;
}

namespace {

// Of the variable in "cannot access x before initialization"; "" for everything else.
std::string name_in_error(std::string_view text)
{
    constexpr std::string_view start = "cannot access ";
    constexpr std::string_view end = " before initialization";
    text = text.substr(0, text.find('|'));
    if (!text.starts_with(start) || !text.ends_with(end) || text.size() <= start.size() + end.size())
        return {};
    const std::string_view name = text.substr(start.size(), text.size() - start.size() - end.size());
    return std::string(name.contains(' ') ? std::string_view() : name);
}

} // namespace

void CodeFacts::read_effects()
{
    const std::vector<SharedEntry>& entries = shared.entries();
    // Fewer if there are more stubs than any program has for the size of the code.
    const auto most_instructions = static_cast<unsigned>(
        std::min<uint64_t>(1500, uint64_t { 400 } * size_of_shared_code / std::max<size_t>(entries.size(), 1)));
    effects.resize(entries.size());
    // The thunks end in the others.
    std::vector<uint32_t> order;
    for (const bool is_thunk : { false, true }) {
        order.clear();
        for (uint32_t index = 0; index < entries.size(); ++index) {
            if (entries[index].is_thunk == is_thunk)
                order.push_back(index);
        }
        auto find_known = [&](uint32_t start) -> const Effect* {
            const SharedEntry* entry = is_thunk ? shared.entry(start) : nullptr;
            return entry && !entry->is_thunk ? &effects[static_cast<size_t>(entry - entries.data())] : nullptr;
        };
        parallel_for(order.size(), [&](size_t first, size_t last, unsigned) {
            EffectFinder finder(decoder, size_of_shared_code, closure_words, {}, most_instructions, find_known);
            for (size_t place = first; place < last; ++place)
                effects[order[place]] = finder.find(entries[order[place]].code_start);
        });
    }
    for (size_t index = 0; index < entries.size(); ++index) {
        Effect& effect = effects[index];
        effect.returns &= !entries[index].noreturn && !entries[index].is_poll_at_prologue;
        if (const std::string name = name_in_error(entries[index].comment); !name.empty() && !effect.returns)
            uninitialized.emplace(static_cast<uint32_t>(index), name);
        // They get the address in the frame of the caller and give it back, which looks like a register that they keep.
        if (entries[index].name.contains("ClosureInFrame")) {
            effect.cell = convention.result;
            effect.kept &= ~(1u << convention.result);
        }
        effect.has_word = shared.word_behind_call(entries[index].code_start).space != Space::Unknown;
        const std::string& name = entries[index].name;
        reads_property.push_back((name.starts_with("stub_ReadAtSite") || name.contains("GetById"))
            && !effect.arguments && !effect.properties);
    }
}

std::unordered_map<uint32_t, Effect> CodeFacts::find_uses(std::vector<uint32_t> entries) const
{
    std::ranges::sort(entries);
    entries.erase(std::ranges::unique(entries).begin(), entries.end());
    const auto most_instructions = static_cast<unsigned>(
        std::min<uint64_t>(20000, uint64_t { 1000 } * size_of_shared_code / std::max<size_t>(entries.size(), 1)));
    std::vector<Effect> uses(entries.size());
    const std::vector<uint32_t> values = values_of_properties(shared.engine());
    parallel_for(entries.size(), [&](size_t first, size_t last, unsigned) {
        EffectFinder finder(decoder, size_of_shared_code, closure_words, values, most_instructions,
            [](uint32_t) { return nullptr; });
        for (size_t index = first; index < last; ++index)
            uses[index] = finder.find(shared.entries()[entries[index]].code_start);
    });
    std::unordered_map<uint32_t, Effect> result;
    for (size_t index = 0; index < entries.size(); ++index)
        result.emplace(entries[index], uses[index]);
    return result;
}

void CodeFacts::read_closure_cells()
{
    const Table table = image.table("closureCells");
    const uint32_t closures = image.end_of_closures() - image.first_closure();
    // The cells are numbered without gaps, so there are not more of them than the table has bits.
    const uint64_t most_cells = std::min<uint64_t>(closures, uint64_t { table.count } / 2 * 32);
    auto word = [&](uint64_t index) { return image.load<uint32_t>(image.element(table, index, 4)); };
    for (uint32_t closure = 0; closure < closures; closure += 32) {
        const uint32_t bits = word(closure / 32 * 2);
        const uint32_t base = word(closure / 32 * 2 + 1);
        uint32_t rank = 0;
        for (uint32_t rest = bits; rest; rest &= rest - 1, ++rank) {
            const uint32_t cell = base >> 31 ? word(uint64_t { base & 0x7fffffff } + rank) : base + rank;
            if (cell > most_cells)
                fail("function object {} is out of range", cell);
            if (closure_of_cell.size() <= cell)
                closure_of_cell.resize(cell + 1, none);
            closure_of_cell[cell] = closure + static_cast<uint32_t>(std::countr_zero(rest));
        }
    }
}

void CodeFacts::read_other_labels()
{
    const Section section = Section::InnerEntries;
    const uint32_t rows = image.header().section(section).size / 8;
    for (uint32_t row = 0; row < rows; ++row)
        outside_entries.push_back(image.section_word(section, uint64_t { row } * 2));

    for (const Constants::Constant& constant : constants.constants()) {
        if (constant.kind != Constants::Kind::JumpTable)
            continue;
        for (uint32_t offset = 0; offset + 4 <= constant.size; offset += 4)
            table_targets.push_back(
                constant.start + load_from<uint32_t>(image.code(), uint64_t { constant.start } + offset));
    }

    const SideTableReader reader(image);
    const std::span<const uint32_t> starts = image.function_starts();
    const size_t count = std::min<size_t>(reader.count(), starts.empty() ? 0 : starts.size() - 1);
    std::array<std::vector<uint32_t>, max_workers> results;
    parallel_for(count, [&](size_t first, size_t last, unsigned worker) {
        SideTable table;
        for (size_t unit = first; unit < last; ++unit) {
            try {
                reader.read(static_cast<uint32_t>(unit), table);
            } catch (const FormatError&) {
                continue; // SideTables warns about it
            }
            for (const HandlerRow& handler : table.handlers)
                results[worker].push_back(starts[unit] + handler.target);
        }
    });
    for (const std::vector<uint32_t>& result : results)
        outside_entries.insert(outside_entries.end(), result.begin(), result.end());
    for (std::vector<uint32_t>* places : { &outside_entries, &table_targets }) {
        std::ranges::sort(*places);
        const auto repeated = std::ranges::unique(*places);
        places->erase(repeated.begin(), repeated.end());
    }
}

uint32_t CodeFacts::error_thrown_at(uint32_t at) const
{
    if (uninitialized.empty() || at >= code.size())
        return none;
    std::array<Step, 3> steps;
    decoder.decode(at, static_cast<uint32_t>(code.size()), steps);
    const uint32_t entry = steps[0].action == Action::Call ? entry_at(steps[0].value) : none;
    return uninitialized.contains(entry) ? entry : none;
}

uint32_t CodeFacts::entry_at(int64_t target) const
{
    if (target < 0 || target > std::numeric_limits<uint32_t>::max())
        return none;
    const uint32_t offset = shared.offset_in_first_copy(static_cast<uint32_t>(target));
    const SharedEntry* entry = offset != none ? shared.entry(offset) : nullptr;
    return entry ? static_cast<uint32_t>(entry - shared.entries().data()) : none;
}

std::optional<uint64_t> CodeFacts::element_loaded_by(
    const Step& step, const Tracker& tracker, std::optional<int32_t> field, unsigned size)
{
    const Memory& memory = step.memory;
    if (!field || step.action != Action::Load || memory.width != size || memory.is_place
        || memory.base == walk::no_register)
        return std::nullopt;
    const Value& base = tracker.in(memory.base);
    if (!base.is(Kind::InstanceField) || base.number != *field)
        return std::nullopt;
    int64_t offset = memory.displacement;
    if (memory.index != walk::no_register) {
        const std::optional<uint64_t> index = tracker.number_in(memory.index);
        if (!index || *index > none)
            return std::nullopt;
        offset += static_cast<int64_t>(*index) * memory.scale;
    }
    return offset >= 0 && offset % size == 0 ? std::optional(static_cast<uint64_t>(offset) / size) : std::nullopt;
}

std::optional<uint32_t> CodeFacts::closure_cell_loaded_by(const Step& step, const Tracker& tracker) const
{
    const std::optional<uint64_t> cell = element_loaded_by(step, tracker, closure_cells, 4);
    if (!cell || *cell >= closure_of_cell.size() || closure_of_cell[*cell] == none)
        return std::nullopt;
    return closure_of_cell[*cell];
}

void FunctionWalk::walk(uint32_t start, uint32_t end)
{
    if (end < start || end - start > largest_function)
        return;
    decode(start, end);
    if (m_steps.empty())
        return;
    find_blocks(start, end);
    order_blocks();
    find_single_slots();
    m_tracker.enter();
    m_states.clear();
    m_free_states.clear();
    for (uint32_t index = 0; index < m_order.size(); ++index) {
        Block& block = m_blocks[m_order[index]];
        const uint32_t state = std::exchange(block.state, none);
        block.is_done = true;
        if (state != none) {
            m_tracker.state = m_states[state];
            m_free_states.push_back(state);
        }
        if (block.is_from_outside || (state == none && block.first))
            m_tracker.restart();
        if (block.end_of_loop > index)
            forget_what_changes(index, block.end_of_loop);
        walk_block(block, start, end);
    }
    m_visitor.finish();
}

bool FunctionWalk::is_inside(const Step& step, uint32_t start, uint32_t end) const
{
    return (step.action == Action::Jump || step.action == Action::ConditionalJump) && step.value >= start
        && step.value < end;
}

bool FunctionWalk::returns(const Step& call) const
{
    const uint32_t entry = m_code.entry_at(call.value);
    return entry == none || m_code.effects[entry].returns;
}

void FunctionWalk::decode(uint32_t start, uint32_t end)
{
    m_steps.clear();
    std::array<Step, 3> steps;
    for (uint32_t at = start; at < end;) {
        const unsigned count = m_code.decoder.decode(at, end, steps);
        at = steps[0].next;
        for (unsigned index = 0; index < count; ++index) {
            Step& step = m_steps.emplace_back(steps[index]);
            if (step.action != Action::Call)
                continue;
            const uint32_t entry = m_code.entry_at(step.value);
            step.written = ~(entry != none ? m_code.effects[entry].kept : m_code.convention.functions);
            // On x86-64 the operand is part of an instruction that does nothing.
            if (entry != none && m_code.effects[entry].has_word && !m_code.decoder.is_x86())
                at += 4;
        }
    }
    skip_second_jumps(start, end);
}

void FunctionWalk::skip_second_jumps(uint32_t start, uint32_t end)
{
    auto tests_equality = [&](size_t index) { // of what was compared before
        const Step& step = m_steps[index];
        return step.action == Action::ConditionalJump
            && (step.condition == Condition::Equal || step.condition == Condition::NotEqual)
            && (!index || m_steps[index - 1].at != step.at);
    };
    for (size_t index = 0; index < m_steps.size(); ++index) {
        Step& step = m_steps[index];
        if (step.action != Action::ConditionalJump)
            continue;
        if (index + 1 < m_steps.size() && m_steps[index + 1].action == Action::Jump && m_steps[index + 1].value >= 0)
            step.next = static_cast<uint32_t>(m_steps[index + 1].value);
        if (!tests_equality(index) || !is_inside(step, start, end))
            continue;
        const auto target = std::ranges::lower_bound(m_steps, static_cast<uint32_t>(step.value), {}, &Step::at);
        if (target == m_steps.end() || target->at != step.value
            || !tests_equality(static_cast<size_t>(target - m_steps.begin())))
            continue;
        const int64_t next = target->condition == step.condition ? target->value : int64_t { target->next };
        if (next >= start && next < end)
            step.value = next;
    }
}

void FunctionWalk::find_blocks(uint32_t start, uint32_t end)
{
    enum : uint8_t { plain, outside, table };
    m_labels.clear();
    bool has_table_jump = false;
    for (const Step& step : m_steps) {
        has_table_jump |= step.action == Action::JumpAway;
        if (is_inside(step, start, end))
            m_labels.emplace_back(static_cast<uint32_t>(step.value), plain);
    }
    auto add = [&](const std::vector<uint32_t>& places, uint8_t kind) {
        for (auto place = std::ranges::lower_bound(places, start); place != places.end() && *place < end; ++place)
            m_labels.emplace_back(*place, kind);
    };
    add(m_code.outside_entries, outside);
    add(m_code.table_targets, table);
    std::ranges::sort(m_labels);

    m_blocks.clear();
    size_t label = 0;
    bool is_open = false;
    for (uint32_t index = 0; index < m_steps.size(); ++index) {
        const Step& step = m_steps[index];
        if (!index || m_steps[index - 1].at != step.at) {
            while (label < m_labels.size() && m_labels[label].first < step.at)
                ++label;
            const bool is_label = label < m_labels.size() && m_labels[label].first == step.at;
            if (is_label || !is_open) {
                if (is_open)
                    m_blocks.back().falls_through = true;
                m_blocks.push_back({ .at = step.at, .first = index });
                for (; label < m_labels.size() && m_labels[label].first == step.at; ++label) {
                    m_blocks.back().is_from_outside |= m_labels[label].second == outside;
                    m_blocks.back().is_table_target |= m_labels[label].second == table;
                }
            }
            is_open = true;
        }
        Block& block = m_blocks.back();
        block.last = index + 1;
        block.written |= step.written;
        block.stack_stores += step.action == Action::Store && is_in_frame(step.memory);
        if (step.action != Action::Call && step.action != Action::CallAway && step.action != Action::Load
            && step.action != Action::Move)
            block.computed |= step.written;
        if (step.action == Action::Jump || step.action == Action::JumpAway || step.action == Action::Return
            || step.action == Action::Trap || (step.action == Action::Call && !returns(step)))
            is_open = false;
    }

    m_edges.clear();
    const uint32_t count = static_cast<uint32_t>(m_blocks.size());
    for (uint32_t index = 0; index < count; ++index) {
        Block& block = m_blocks[index];
        block.first_edge = static_cast<uint32_t>(m_edges.size());
        for (uint32_t step = block.first; step < block.last; ++step) {
            if (m_steps[step].action == Action::JumpAway)
                m_edges.push_back(count);
            else if (is_inside(m_steps[step], start, end)) {
                if (const uint32_t target = block_at(static_cast<uint32_t>(m_steps[step].value)); target != none)
                    m_edges.push_back(target);
            }
        }
        if (block.falls_through)
            m_edges.push_back(index + 1);
        block.last_edge = static_cast<uint32_t>(m_edges.size());
    }
    if (has_table_jump) {
        m_blocks.push_back({ .at = none, .first_edge = static_cast<uint32_t>(m_edges.size()) });
        for (uint32_t index = 0; index < count; ++index) {
            if (m_blocks[index].is_table_target)
                m_edges.push_back(index);
        }
        m_blocks.back().last_edge = static_cast<uint32_t>(m_edges.size());
    }
}

uint32_t FunctionWalk::block_at(uint32_t at) const
{
    auto found = std::ranges::lower_bound(m_blocks, at, {}, &Block::at);
    return found != m_blocks.end() && found->at == at ? static_cast<uint32_t>(found - m_blocks.begin()) : none;
}

void FunctionWalk::order_blocks()
{
    const uint32_t count = static_cast<uint32_t>(m_blocks.size());
    m_order.resize(count);
    for (uint32_t index = 0; index < count; ++index)
        m_order[index] = index;
    const bool goes_back = std::ranges::any_of(m_blocks, [&, index = uint32_t { 0 }](const Block& block) mutable {
        const uint32_t own = index++;
        return std::any_of(m_edges.begin() + block.first_edge, m_edges.begin() + block.last_edge,
            [&](uint32_t to) { return to <= own; });
    });
    if (!goes_back)
        return;
    m_marks.assign(count, {});
    // Loops in loops cost more for each level. No program has as many as this allows.
    uint64_t work = uint64_t { 64 } * count + 4096;
    std::vector<std::pair<uint32_t, uint32_t>>& ranges = m_ranges;
    ranges.assign(1, { 0, count });
    uint32_t stamp = 0;
    while (!ranges.empty()) {
        auto [first, last] = ranges.back();
        ranges.pop_back();
        if (work < last - first) {
            // Nothing is known at the start of the rest.
            for (uint32_t index = first; index < last; ++index)
                m_blocks[m_order[index]].is_from_outside = true;
            continue;
        }
        work -= last - first;
        sort_parts(first, last, ++stamp);
    }
}

void FunctionWalk::sort_parts(uint32_t first, uint32_t last, uint32_t stamp)
{
    m_nodes.assign(m_order.begin() + first, m_order.begin() + last);
    std::ranges::sort(m_nodes);
    for (uint32_t node : m_nodes)
        m_marks[node] = { .stamp = stamp, .edge = m_blocks[node].first_edge };
    uint32_t end = last;
    uint32_t number = 0;
    m_open.clear();
    // From the last block on, so that those stay in the order of the code whose order does not matter.
    for (size_t start = m_nodes.size(); start--;) {
        if (m_marks[m_nodes[start]].number)
            continue;
        m_path.assign(1, m_nodes[start]);
        while (!m_path.empty()) {
            const uint32_t node = m_path.back();
            Mark& mark = m_marks[node];
            if (!mark.number) {
                mark.number = mark.low = ++number;
                mark.is_open = true;
                m_open.push_back(node);
            }
            if (mark.edge < m_blocks[node].last_edge) {
                const uint32_t next = m_edges[mark.edge++];
                const Mark& other = m_marks[next];
                if (other.stamp != stamp)
                    continue;
                if (!other.number)
                    m_path.push_back(next);
                else if (other.is_open)
                    mark.low = std::min(mark.low, other.number);
                continue;
            }
            m_path.pop_back();
            if (!m_path.empty())
                m_marks[m_path.back()].low = std::min(m_marks[m_path.back()].low, mark.low);
            if (mark.low != mark.number)
                continue;
            size_t size = 0;
            while (true) {
                const uint32_t member = m_open[m_open.size() - ++size];
                m_marks[member].is_open = false;
                if (member == node)
                    break;
            }
            std::copy(m_open.end() - static_cast<ptrdiff_t>(size), m_open.end(),
                m_order.begin() + (end - static_cast<uint32_t>(size)));
            m_open.resize(m_open.size() - size);
            end -= static_cast<uint32_t>(size);
            const bool is_loop = size > 1
                || std::any_of(m_edges.begin() + m_blocks[node].first_edge, m_edges.begin() + m_blocks[node].last_edge,
                    [&](uint32_t to) { return to == node; });
            if (!is_loop)
                continue;
            // The head is where the search came in, which is what m_open has first.
            m_blocks[node].end_of_loop = end + static_cast<uint32_t>(size);
            if (size > 1)
                m_ranges.emplace_back(end + 1, end + static_cast<uint32_t>(size));
        }
    }
}

void FunctionWalk::forget_what_changes(uint32_t first, uint32_t last)
{
    uint32_t written = 0;
    uint32_t computed = 0;
    for (uint32_t index = first; index < last; ++index) {
        const Block& block = m_blocks[m_order[index]];
        computed |= block.computed;
        written |= block.is_from_outside ? ~0u : block.written;
    }
    const uint32_t of_stack = 1u << m_tracker.stack_register() | 1u << m_tracker.frame_register();
    const Value stack = m_tracker.in(m_tracker.stack_register());
    const Value frame = m_tracker.in(m_tracker.frame_register());
    if (m_tracker.state.slot_count) {
        if (written & of_stack || !stack.is(Kind::Stack))
            m_tracker.forget_slots(std::numeric_limits<int64_t>::min(), std::numeric_limits<int64_t>::max());
        else {
            // What is pushed lies in front of the rest.
            m_tracker.forget_slots(std::numeric_limits<int64_t>::min(), stack.number);
            for (uint32_t index = first; index < last && m_tracker.state.slot_count; ++index) {
                const Block& block = m_blocks[m_order[index]];
                for (uint32_t step = block.first; step < block.last; ++step)
                    forget_slots_changed_by(m_steps[step], stack, frame);
            }
        }
    }
    for (uint32_t rest = written & ~(of_stack | m_tracker.fixed_registers()); rest; rest &= rest - 1)
        m_tracker.set(static_cast<uint8_t>(std::countr_zero(rest)),
            rest & -rest & computed ? Tracker::unknown_computed : Tracker::unknown);
}

void FunctionWalk::forget_slots_changed_by(const Step& step, const Value& stack, const Value& frame)
{
    const Memory& memory = step.memory;
    const bool takes_address = step.action == Action::Address && !memory.is_place;
    if (!takes_address && step.action != Action::Store && step.action != Action::StoreConstant)
        return;
    const Value* base = memory.base == m_tracker.stack_register() ? &stack
        : memory.base == m_tracker.frame_register()               ? &frame
                                                                  : nullptr;
    if (!base || !base->is(Kind::Stack))
        return;
    const int64_t offset = base->number + memory.displacement;
    if (memory.index != walk::no_register)
        m_tracker.forget_slots(std::numeric_limits<int64_t>::min(), std::numeric_limits<int64_t>::max());
    else
        m_tracker.forget_slots(
            offset, takes_address ? std::numeric_limits<int64_t>::max() : offset + (memory.width ? memory.width : 64));
}

void FunctionWalk::walk_block(const Block& block, uint32_t start, uint32_t end)
{
    if (block.at == none) {
        for (uint32_t edge = block.first_edge; edge < block.last_edge; ++edge)
            send(m_edges[edge]);
        return;
    }
    m_stored.clear();
    const bool has_many_slots = m_tracker.state.slot_count + block.stack_stores > State::most_slots;
    std::optional<State::Shape> fact; // holds if the comparison in front finds equality
    for (uint32_t index = block.first; index < block.last; ++index) {
        const Step& step = m_steps[index];
        const std::optional<State::Shape> fact_in_front = std::exchange(fact, std::nullopt);
        m_visitor.step(step, m_tracker);
        switch (step.action) {
        case Action::ConditionalJump:
            if (is_inside(step, start, end))
                send(block_at(static_cast<uint32_t>(step.value)),
                    step.condition == Condition::Equal ? fact_in_front : std::nullopt);
            else
                call(step, false);
            if (fact_in_front && step.condition == Condition::NotEqual)
                m_tracker.set_shape(m_tracker.state, fact_in_front->value, fact_in_front->shape);
            break;
        case Action::Jump:
            if (is_inside(step, start, end))
                send(block_at(static_cast<uint32_t>(step.value)));
            else
                call(step, false);
            break;
        case Action::Call:
            call(step, true);
            m_visitor.after_call(m_tracker);
            break;
        case Action::CallAway:
            m_tracker.forget_registers(m_code.convention.functions);
            break;
        case Action::JumpAway:
            send(static_cast<uint32_t>(m_blocks.size() - 1));
            break;
        case Action::Return:
        case Action::Trap:
            break;
        case Action::Compare:
        case Action::CompareConstant: {
            Comparison comparison = resolve(step);
            const Step* next = index + 1 < block.last ? &m_steps[index + 1] : nullptr;
            if (next)
                comparison.condition = next->condition;
            const Step* jump = next && next->action == Action::ConditionalJump ? next : nullptr;
            m_visitor.compare(step, comparison, jump, m_tracker);
            if (std::optional<uint32_t> shape = shape_tested_by(comparison, m_objects))
                fact = State::Shape { comparison.object, *shape };
            break;
        }
        default:
            compute(step, has_many_slots);
        }
    }
    if (block.falls_through)
        send(static_cast<uint32_t>(&block - m_blocks.data()) + 1);
}

void FunctionWalk::compute(const Step& step, bool has_many_slots)
{
    if (step.action == Action::Store && !step.memory.is_place) {
        if (uint32_t* slot = single_slot(step.memory); slot && step.from != walk::no_register)
            *slot = m_tracker.identity(step.from);
    }
    if (step.action != Action::Load) {
        if (has_many_slots)
            remember_slot(step);
        m_tracker.apply(step);
        return;
    }
    const uint32_t stored = m_stored.empty() ? 0 : stored_in_slot(step.memory);
    const uint32_t extension = extension_loaded_by(step);
    const std::optional<uint32_t> closure = m_code.closure_cell_loaded_by(step, m_tracker);
    m_tracker.apply(step);
    if (extension) {
        const uint32_t loaded = m_tracker.identity(step.to);
        m_tracker.set_shape_for_good(step.memory.width == 4 ? m_tracker.cell_of(loaded) : loaded, extension);
    } else if (closure) {
        m_tracker.set(step.to, m_tracker.add_closure_cell(*closure));
    } else if (m_tracker.in(step.to).is(Kind::Unknown)) {
        if (const uint32_t* slot = single_slot(step.memory); slot && *slot)
            m_tracker.set(step.to, *slot);
        else if (stored)
            m_tracker.set(step.to, stored);
    }
}

bool FunctionWalk::is_in_frame(const Memory& memory) const
{
    return !memory.is_place && (memory.base == m_tracker.stack_register() || memory.base == m_tracker.frame_register());
}

std::optional<int64_t> FunctionWalk::offset_in_frame(const Memory& memory) const
{
    if (!is_in_frame(memory))
        return std::nullopt;
    const Value& base = m_tracker.in(memory.base);
    return base.is(Kind::Stack) ? std::optional(base.number + memory.displacement) : std::nullopt;
}

void FunctionWalk::remember_slot(const Step& step)
{
    const bool is_store = step.action == Action::Store || step.action == Action::StoreConstant;
    const bool is_other = step.action == Action::Address || step.action == Action::Push || step.action == Action::Pop;
    if (!is_other && (!is_store || !is_in_frame(step.memory)))
        return;
    const std::optional<int64_t> offset = is_store ? offset_in_frame(step.memory) : std::nullopt;
    if (step.action == Action::Address && !is_in_frame(step.memory))
        return;
    if (!offset || !step.memory.width || step.memory.index != walk::no_register || *offset % 8) {
        m_stored.clear();
        return;
    }
    for (int64_t next = *offset; next < *offset + step.memory.width; next += 8)
        m_stored.erase(next);
    if (step.action == Action::Store && step.memory.width == 8 && step.from != walk::no_register)
        m_stored[*offset] = m_tracker.identity(step.from);
}

uint32_t FunctionWalk::stored_in_slot(const Memory& memory) const
{
    const std::optional<int64_t> offset
        = memory.width == 8 && memory.index == walk::no_register ? offset_in_frame(memory) : std::nullopt;
    const auto found = offset ? m_stored.find(*offset) : m_stored.end();
    return found != m_stored.end() ? found->second : 0;
}

uint32_t* FunctionWalk::single_slot(const Memory& memory)
{
    if (memory.width != 8 || memory.index != walk::no_register || memory.is_place)
        return nullptr;
    if (memory.base != m_tracker.stack_register() && memory.base != m_tracker.frame_register())
        return nullptr;
    auto found
        = std::ranges::lower_bound(m_single_slots, key_of_slot(memory), {}, &std::pair<uint64_t, uint32_t>::first);
    return found != m_single_slots.end() && found->first == key_of_slot(memory) ? &found->second : nullptr;
}

uint64_t FunctionWalk::key_of_slot(const Memory& memory)
{
    return uint64_t { memory.base } << 32 | static_cast<uint32_t>(memory.displacement + (int64_t { 1 } << 31));
}

void FunctionWalk::find_single_slots()
{
    constexpr uint64_t largest_object = 128; // that a function can have in its frame
    m_single_slots.clear();
    m_addresses.clear();
    for (const Step& step : m_steps) {
        const Memory& memory = step.memory;
        if (memory.is_place || (memory.base != m_tracker.stack_register() && memory.base != m_tracker.frame_register()))
            continue;
        if (step.action == Action::Store || step.action == Action::StoreConstant)
            m_single_slots.emplace_back(key_of_slot(memory), 0);
        else if (step.action == Action::Address && step.to != memory.base)
            m_addresses.push_back(key_of_slot(memory));
    }
    std::ranges::sort(m_single_slots);
    std::ranges::sort(m_addresses);
    size_t kept = 0;
    for (size_t index = 0; index < m_single_slots.size();) {
        const uint64_t key = m_single_slots[index].first;
        size_t end = index + 1;
        while (end < m_single_slots.size() && m_single_slots[end].first == key)
            ++end;
        auto address = std::ranges::upper_bound(m_addresses, key);
        const bool is_taken = address != m_addresses.begin() && key - *std::prev(address) < largest_object;
        if (end == index + 1 && !is_taken)
            m_single_slots[kept++] = m_single_slots[index];
        index = end;
    }
    m_single_slots.resize(kept);
}

void FunctionWalk::send(uint32_t target, std::optional<State::Shape> fact)
{
    if (target == none || m_blocks[target].is_done || m_blocks[target].is_from_outside)
        return;
    Block& block = m_blocks[target];
    if (block.state != none) {
        if (!fact) {
            m_tracker.unite(m_states[block.state], m_tracker.state);
            return;
        }
        State state = m_tracker.state;
        m_tracker.set_shape(state, fact->value, fact->shape);
        m_tracker.unite(m_states[block.state], state);
        return;
    }
    if (m_free_states.empty()) {
        // The largest program seen needs 946. Each state takes 200 times as much as a branch that can ask for one.
        constexpr size_t most_states = 1 << 14;
        if (m_states.size() == most_states) {
            block.is_from_outside = true;
            return;
        }
        m_free_states.push_back(static_cast<uint32_t>(m_states.size()));
        m_states.emplace_back();
    }
    block.state = m_free_states.back();
    m_free_states.pop_back();
    m_states[block.state] = m_tracker.state;
    if (fact)
        m_tracker.set_shape(m_states[block.state], fact->value, fact->shape);
}

void FunctionWalk::call(const Step& step, bool returns)
{
    const uint32_t index = m_code.entry_at(step.value);
    if (index == none) {
        m_visitor.call_function(step, m_tracker);
        if (returns)
            m_tracker.forget_registers(m_code.convention.functions);
        return;
    }
    const uint32_t key = m_visitor.call(step, index, m_tracker);
    if (!returns)
        return;

    const uint32_t entry = m_code.shared.entries()[index].code_start;
    Kind kind = Kind::Unknown;
    uint32_t number = 0;
    for (const auto& [reg, parameter] : m_code.shared.operands(entry)) {
        if (parameter.space != Space::Closure && parameter.space != Space::Allocation)
            continue;
        std::optional<uint64_t> operand = parameter.constant ? parameter.constant : m_tracker.number_in(reg);
        if (!operand && parameter.space == Space::Closure && m_tracker.in(reg).is(Kind::LowNumber))
            operand = static_cast<uint64_t>(m_tracker.in(reg).number);
        if (!operand)
            continue;
        kind = parameter.space == Space::Closure ? Kind::Closure : Kind::Object;
        number = static_cast<uint32_t>(*operand) & (kind == Kind::Closure ? mask_of_closure_number : none);
    }
    const Effect& effect = m_code.effects[index];
    if (kind == Kind::Unknown && effect.cell != walk::no_register) {
        if (const std::optional<uint32_t> closure = closure_made_by(effect, m_tracker)) {
            kind = Kind::Closure;
            number = *closure;
        }
    }
    if (kind == Kind::Unknown) {
        for (uint8_t reg = 0; reg < m_tracker.register_count(); ++reg) {
            const Value& value = m_tracker.in(reg);
            if (!value.is(Kind::Place) || value.number < 0 || value.number > std::numeric_limits<uint32_t>::max())
                continue;
            if (m_visitor.is_string_switch(static_cast<uint32_t>(value.number))) {
                kind = Kind::Case;
                number = static_cast<uint32_t>(value.number);
            }
        }
    }
    const uint8_t first = m_code.convention.result;
    if (kind == Kind::Unknown && key && m_code.reads_property[index] && !(effect.kept >> first & 1)) {
        m_tracker.forget_registers(effect.kept);
        m_tracker.set(first, m_tracker.add(Kind::Property, key));
        return;
    }
    // A function object that lives in the frame of the caller: the stub gets its address and gives it back.
    const bool is_in_frame = kind == Kind::Closure && effect.kept >> first & 1 && m_tracker.in(first).is(Kind::Stack);
    m_tracker.forget_registers(effect.kept);
    if (kind == Kind::Unknown)
        return;
    const uint8_t result = kind == Kind::Case || is_in_frame ? first : effect.cell;
    if (result == walk::no_register || (effect.kept >> result & 1 && !is_in_frame))
        return;
    const uint32_t identity = m_tracker.add(kind, number);
    m_tracker.set(result, identity);
    if (kind == Kind::Object) {
        if (uint32_t shape = m_objects.shape_of_allocation(number); shape != none && m_objects.find_layout(shape))
            m_tracker.set_shape_for_good(identity, shape);
    }
}

Comparison FunctionWalk::resolve(const Step& step)
{
    Comparison result;
    result.width = step.width;
    if (step.action == Action::CompareConstant)
        result.constant = static_cast<uint64_t>(step.value);
    uint8_t reg = step.to;
    if (step.memory.is_used) {
        if (step.memory.is_place) {
            result.place = static_cast<uint32_t>(step.memory.displacement);
            reg = step.from;
        } else {
            if (step.action == Action::Compare)
                result.constant = m_tracker.number_in(step.from);
            const Memory& memory = step.memory;
            result.object = m_tracker.object_of(memory);
            if (!result.object && memory.base != walk::no_register && memory.index != walk::no_register) {
                result.object = m_tracker.identity(memory.base);
                result.index = m_tracker.identity(memory.index);
                result.scale = memory.scale;
            }
            result.base = memory.base;
            result.displacement = memory.displacement;
            return result;
        }
    } else if (step.action == Action::Compare) {
        result.constant = m_tracker.number_in(step.from);
        if (!result.constant) {
            result.constant = m_tracker.number_in(step.to);
            reg = result.constant ? step.from : step.to;
        }
    }
    result.value = m_tracker.identity(reg);
    const Value& value = m_tracker.value(result.value);
    if (value.is(Kind::Loaded) && value.width) {
        result.object = value.of;
        result.index = value.index;
        result.base = value.base;
        result.scale = value.scale;
        result.displacement = value.number;
        result.width = std::min(step.width, value.width);
    }
    if (result.constant && result.width < 8)
        *result.constant &= (uint64_t { 1 } << 8 * result.width) - 1;
    return result;
}

uint32_t FunctionWalk::extension_loaded_by(const Step& step)
{
    if (step.action != Action::Load || step.memory.displacement < offset_of_first_field || !m_tracker.state.shape_count)
        return 0;
    const uint32_t object = m_tracker.object_of(step.memory);
    const std::optional<uint32_t> shape = object ? m_tracker.shape_of(object) : std::nullopt;
    if (!shape || *shape & is_extension)
        return 0;
    const Layout* layout = m_objects.find_layout(*shape);
    return layout && layout->extension && layout->extension == step.memory.displacement ? *shape | is_extension : 0;
}

void for_all_units(
    const std::vector<Unit>& units, const std::function<void(size_t first, size_t last, unsigned worker)>& step)
{
    if (units.empty())
        return;
    const uint32_t start = units.front().code_start;
    auto unit_at = [&](size_t offset) {
        return static_cast<size_t>(std::ranges::lower_bound(units, start + offset, {}, [](const Unit& unit) {
            return size_t { unit.code_start };
        }) - units.begin());
    };
    parallel_for(units.back().code_start - start + size_t { 1 }, [&](size_t first, size_t last, unsigned worker) {
        step(unit_at(first), unit_at(last), worker);
    });
}

} // namespace bunaot

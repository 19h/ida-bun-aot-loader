#include "register_effects.hpp"

#include <algorithm>
#include <bit>

namespace bunaot {

using walk::Action;
using walk::Memory;
using walk::Step;
using walk::Tracker;
using walk::Value;
using Kind = walk::Value::Kind;

Effect EffectFinder::find(uint32_t start, unsigned depth)
{
    if (const Effect* known = depth ? m_find_known(start) : nullptr)
        return *known;
    const Effect careful { m_convention.functions };
    if (depth == deepest) {
        m_is_complete = false;
        return careful;
    }
    for (unsigned other = depth; other < deepest; ++other) {
        const auto known = m_known[other].find(start);
        if (known != m_known[other].end() && (other == depth || known->second.is_complete)) {
            m_is_complete &= known->second.is_complete;
            return known->second.effect;
        }
    }
    while (m_levels.size() <= depth)
        m_levels.push_back(std::make_unique<Level>(m_decoder.is_x86()));
    const bool was_complete = std::exchange(m_is_complete, true);
    const Effect effect = follow(start, *m_levels[depth], depth);
    m_known[depth].emplace(start, Answer { effect, m_is_complete });
    m_is_complete &= was_complete;
    return effect;
}

bool EffectFinder::is_free_cell(const Value& value)
{
    return value.is(Kind::FreeCell)
        || (value.is(Kind::Loaded) && value.number == 0x18 && value.width == 8 && !value.index);
}

uint8_t EffectFinder::register_of_cell(const Tracker& tracker)
{
    uint8_t result = walk::no_register;
    for (uint8_t reg = 0; reg < tracker.register_count(); ++reg) {
        if (!is_free_cell(tracker.in(reg)))
            continue;
        if (result != walk::no_register)
            return walk::no_register;
        result = reg;
    }
    return result;
}

void EffectFinder::arrive(Level& level, uint32_t at)
{
    const uint8_t cell = register_of_cell(level.tracker);
    const auto known = std::ranges::find(level.known, at, &Place::at);
    if (known == level.known.end()) {
        level.known.push_back({ at, level.tracker.state, cell });
        level.pending.push_back(at);
        return;
    }
    const bool has_changed = level.tracker.unite(known->state, level.tracker.state);
    // Where the list is empty, the runtime makes the object and has it in the same register.
    const bool has_cell = known->cell == walk::no_register && cell != walk::no_register;
    if (has_cell)
        known->cell = cell;
    if ((has_changed || has_cell) && std::ranges::find(level.pending, at) == level.pending.end())
        level.pending.push_back(at);
}

Effect EffectFinder::follow(uint32_t start, Level& level, unsigned depth)
{
    Tracker& tracker = level.tracker;
    tracker.enter();
    level.pending.clear();
    level.known.clear();
    level.effect = { ~0u, walk::no_register, false };
    level.has_two_cells = false;
    arrive(level, start);
    unsigned count = 0;
    std::array<Step, 3> steps;
    while (!level.pending.empty()) {
        // In the order of the code, most ways to a place are known when it is looked at.
        const auto next = std::ranges::min_element(level.pending);
        uint32_t at = *next;
        *next = level.pending.back();
        level.pending.pop_back();
        const Place& place = *std::ranges::find(level.known, at, &Place::at);
        tracker.state = place.state;
        if (place.cell != walk::no_register && !is_free_cell(tracker.in(place.cell)))
            tracker.set(place.cell, tracker.add(Kind::FreeCell, 0));
        for (bool goes_on = true; goes_on;) {
            const unsigned size = m_decoder.decode(at, m_size, steps);
            constexpr size_t most_places = 500; // each is compared with every new one
            if (!size || ++count > m_most_instructions || level.known.size() > most_places) {
                // What it does with the registers is still true.
                Effect careful { m_convention.functions };
                careful.arguments = level.effect.arguments;
                careful.properties = level.effect.properties;
                return careful;
            }
            at = steps[0].next;
            for (unsigned index = 0; index < size && goes_on; ++index)
                goes_on = take(steps[index], level, start, depth);
        }
    }
    if (level.has_two_cells)
        level.effect.cell = walk::no_register;
    return level.effect;
}

bool EffectFinder::take(const Step& step, Level& level, uint32_t start, unsigned depth)
{
    Tracker& tracker = level.tracker;
    Effect& effect = level.effect;
    const uint32_t target = static_cast<uint32_t>(step.value);
    const bool is_inside = step.value >= 0 && step.value < m_size;
    switch (step.action) {
    case Action::ConditionalJump:
        if (is_inside)
            arrive(level, target);
        else
            leave(level, m_convention.functions);
        return true;
    case Action::Jump:
        if (const Effect* rest
            = is_inside && target != start && is_call_in_tail_position(tracker) ? m_find_known(target) : nullptr) {
            if (rest->returns) {
                leave(level, rest->kept);
                note_rest(tracker, *rest, effect);
            }
        } else if (is_inside)
            arrive(level, target);
        else
            leave(level, m_convention.functions);
        return false;
    case Action::Call: {
        if (!is_inside) {
            tracker.forget_registers(m_convention.functions);
            return true;
        }
        const Effect inner = find(target, depth + 1);
        note_uses(tracker, inner, effect);
        tracker.forget_registers(inner.kept);
        return inner.returns;
    }
    case Action::CallAway:
        note_call(tracker, step, effect);
        tracker.forget_registers(calls_operation(tracker, step) ? m_convention.operations : m_convention.functions);
        return true;
    case Action::JumpAway:
        if (tracker.in(step.from).is(Kind::ReturnAddress))
            leave(level, ~0u);
        else if (is_call_in_tail_position(tracker)) {
            note_call(tracker, step, effect);
            leave(level, m_convention.functions);
        }
        return false;
    case Action::Return:
        if (!m_decoder.is_x86() || is_call_in_tail_position(tracker))
            leave(level, ~0u);
        return false;
    case Action::Trap:
        return false;
    default:
        if (step.action == Action::Load && step.memory.scale == 8 && m_closure_words)
            note_closure(tracker, step.memory, effect);
        tracker.apply(step);
        return true;
    }
}

void EffectFinder::leave(Level& level, uint32_t mask)
{
    const Tracker& tracker = level.tracker;
    uint32_t kept = 0;
    for (uint8_t reg = 0; reg < tracker.register_count(); ++reg) {
        const Value& value = tracker.in(reg);
        const bool is_fixed = reg == tracker.instance_register() || reg == tracker.stack_register() || value.is(Kind::Cage);
        if (is_fixed || (value.is(Kind::Entry) && value.number == reg))
            kept |= 1u << reg;
    }
    Effect& effect = level.effect;
    effect.kept &= kept & mask;
    effect.returns = true;
    const uint8_t cell = register_of_cell(tracker);
    level.has_two_cells |= cell != walk::no_register && effect.cell != walk::no_register && effect.cell != cell;
    if (cell != walk::no_register)
        effect.cell = cell;
}

void EffectFinder::note_rest(const Tracker& tracker, const Effect& rest, Effect& effect)
{
    note_uses(tracker, rest, effect);
    effect.cell = rest.cell;
    effect.closure_number = rest.closure_number;
    if (rest.closure != walk::no_register)
        note_closure(tracker.in(rest.closure), effect);
}

void EffectFinder::note_uses(const Tracker& tracker, const Effect& callee, Effect& effect)
{
    for (uint32_t rest = callee.arguments; rest; rest &= rest - 1)
        mark(tracker.in(static_cast<uint8_t>(std::countr_zero(rest))), effect.arguments);
    for (uint32_t rest = callee.properties; rest; rest &= rest - 1)
        mark(tracker.in(static_cast<uint8_t>(std::countr_zero(rest))), effect.properties);
}

void EffectFinder::note_call(const Tracker& tracker, const Step& step, Effect& effect) const
{
    if (!calls_operation(tracker, step)) {
        // An address that is loaded as it is belongs to other shared code: a handler for one kind of slot. That of a
        // function is a sum.
        if (step.memory.is_used || tracker.in(step.from).is(Kind::Loaded))
            return;
        // Other registers can have an argument from before, but the function does not look at them.
        const std::optional<uint64_t> count = tracker.number_in(m_convention.count);
        const size_t in_registers = std::min<uint64_t>(count.value_or(0), m_convention.arguments.size());
        for (const uint8_t reg : m_convention.arguments.first(in_registers))
            mark(tracker.in(reg), effect.arguments);
        return;
    }
    const int64_t offset = step.memory.is_used ? step.memory.displacement : tracker.in(step.from).number;
    const uint64_t entry = static_cast<uint64_t>(offset) / 8;
    if (offset >= 0 && entry < m_values.size() && m_values[entry] < m_convention.parameters.size())
        mark(tracker.in(m_convention.parameters[m_values[entry]]), effect.properties);
}

void EffectFinder::note_closure(const Value& number, Effect& effect)
{
    if (number.is(Kind::Entry) || number.is(Kind::PartOfEntry))
        effect.closure = static_cast<uint8_t>(number.number);
    else if (number.is(Kind::Number))
        effect.closure_number = static_cast<uint32_t>(number.number) & mask_of_closure_number;
}

void EffectFinder::note_closure(const Tracker& tracker, const Memory& memory, Effect& effect) const
{
    if (memory.base == walk::no_register || memory.index == walk::no_register)
        return;
    const Value& words = tracker.in(memory.base);
    if (words.is(Kind::InstanceField) && words.number == *m_closure_words)
        note_closure(tracker.in(memory.index), effect);
}

bool EffectFinder::is_call_in_tail_position(const Tracker& tracker)
{
    const Value& stack = tracker.in(tracker.stack_register());
    return stack.is(Kind::Stack) && !stack.number;
}

bool EffectFinder::calls_operation(const Tracker& tracker, const Step& step)
{
    auto is_table = [](const Value& value) {
        return value.is(Kind::RuntimeEntry) || (value.is(Kind::InstanceField) && !value.number);
    };
    if (step.memory.is_used)
        return step.memory.base != walk::no_register && is_table(tracker.in(step.memory.base));
    const Value& target = tracker.in(step.from);
    return target.is(Kind::Loaded) && is_table(tracker.value(target.of));
}

std::optional<uint32_t> closure_made_by(const Effect& effect, const Tracker& tracker)
{
    if (effect.closure_number != none)
        return effect.closure_number;
    if (effect.closure == walk::no_register)
        return std::nullopt;
    const Value& value = tracker.in(effect.closure);
    if (!value.is(Kind::Number) && !value.is(Kind::LowNumber))
        return std::nullopt;
    return static_cast<uint32_t>(value.number) & mask_of_closure_number;
}

std::vector<uint32_t> values_of_properties(const EngineTables* engine)
{
    std::vector<uint32_t> result;
    for (const std::string_view name : engine ? engine->entries : std::vector<std::string_view> {}) {
        const RuntimeOperation* operation = find_operation(name);
        const bool sets_property = operation && !operation->is_leaf
            && (operation->name.starts_with("Put") || operation->name.starts_with("Define"));
        result.push_back(none);
        for (uint32_t index = 0; sets_property && index < operation->parameter_count; ++index) {
            const RuntimeOperation::Parameter& parameter = operation->parameters[index];
            if (parameter.type == ValueType::JSValue && (parameter.name == "value" || parameter.name == "valueOrGetter"))
                result.back() = index;
        }
    }
    return result;
}

} // namespace bunaot

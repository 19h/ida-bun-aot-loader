#include "stub_effects.hpp"

#include "code_walk.hpp"

#include <algorithm>
#include <bit>
#include <random>
#include <utility>
#include <unordered_map>

namespace bunaot {

struct StubEffectsFinder::Value {
    enum class Kind : uint8_t {
        Entry,     // exactly what one register had at the start
        Other,     // `from` says of which registers it can be the value
        Sum,       // something + place
        Stack,     // the stack pointer at the start + place
        Table,     // address in the runtime table, or in another one that only has functions of C++
        Operation, // what an entry of such a table holds
        Handler,   // what one of the tables of handlers holds, which starts at `place` in the instance
    };
    Registers from { 0 };
    int32_t place { 0 };
    Kind kind { Kind::Other };

    bool operator==(const Value&) const = default;
    bool is(Kind other) const { return kind == other; }
};

struct StubEffectsFinder::State {
    std::array<Value, 64> registers {};
    std::vector<std::pair<int32_t, Value>> slots {}; // of the stack, ascending

    const Value* slot(int32_t place) const
    {
        const auto found = std::ranges::lower_bound(slots, place, {}, &std::pair<int32_t, Value>::first);
        return found != slots.end() && found->first == place ? &found->second : nullptr;
    }
    void set_slot(int32_t place, const Value& value)
    {
        const auto found = std::ranges::lower_bound(slots, place, {}, &std::pair<int32_t, Value>::first);
        if (found != slots.end() && found->first == place)
            found->second = value;
        else
            slots.insert(found, { place, value });
    }

    // Adds what is known on another way to the same place. Returns whether that is anything new.
    bool unite(const State& other)
    {
        bool has_changed = false;
        auto unite_values = [&](Value& value, const Value& more) {
            if (value == more)
                return;
            const Value both { .from = value.from | more.from };
            has_changed |= both != value;
            value = both;
        };
        for (size_t number = 0; number < registers.size(); ++number)
            unite_values(registers[number], other.registers[number]);
        for (auto& [place, value] : slots) {
            const Value* more = other.slot(place);
            unite_values(value, more ? *more : Value {});
        }
        for (const auto& [place, value] : other.slots) {
            if (!slot(place)) {
                set_slot(place, { .from = value.from });
                has_changed = true;
            }
        }
        return has_changed;
    }
};

// One entry with the code that it runs through, up to other entries.
class StubEffectsFinder::Walk {
public:
    Walk(const StubEffectsFinder& finder, uint32_t start)
        : m_finder(finder)
        , m_convention(finder.m_convention)
        , m_start(start)
        , m_is_x86(finder.m_image.is_x86())
    {
    }

    void run()
    {
        State first;
        for (unsigned number = 0; number < first.registers.size(); ++number)
            first.registers[number] = { .from = register_bit(number), .kind = Kind::Entry };
        first.registers[m_convention.stack] = { .kind = Kind::Stack };
        m_ways.emplace_back(m_start, std::move(first));
        constexpr size_t most_steps = 20'000;
        size_t steps = 0;
        while (!m_ways.empty()) {
            m_finder.m_work += std::exchange(m_work, 0);
            auto [at, state] = std::move(m_ways.back());
            m_ways.pop_back();
            bool is_first = at == m_start && !steps;
            while (is_first || enter(at, state)) {
                is_first = false;
                if (m_finder.has_given_up()) {
                    give_up();
                    return;
                }
                const std::optional<CodeStep> code = code_step_at(m_finder.m_image, at);
                if (!code)
                    break;
                m_work += work_of_step;
                if (++steps > most_steps) {
                    give_up();
                    m_finder.m_work += m_work;
                    return;
                }
                if (!follow(*code, at, state))
                    break;
                at = code->next;
            }
        }
        m_finder.m_work += m_work;
    }

    const StubEffects& effects() const { return m_effects; }
    std::vector<uint32_t>& callees() { return m_callees; }

private:
    using Kind = Value::Kind;
    using Flow = CodeStep::Flow;

    static uint32_t word_at(const Image& image, uint32_t at) { return load_from<uint32_t>(image.code(), at); }

    void note_copy(const State& state) { m_work += state.registers.size() + state.slots.size(); }

    void give_up()
    {
        const Registers all = m_convention.volatiles | (m_is_x86 ? register_bit(x86::r12) : 0);
        m_effects = { .taken = 0, .changed = all, .passed = m_convention.general_arguments,
            .takes_stack = true, .returns = true };
    }

    template<typename Work> static void for_each(State& state, Registers registers, Work&& work)
    {
        for (; registers; registers &= registers - 1)
            work(state.registers[static_cast<unsigned>(std::countr_zero(registers))]);
    }
    void take(State& state, Registers registers)
    {
        for_each(state, registers, [&](const Value& value) { m_effects.taken |= value.from; });
    }
    void pass(State& state, Registers registers)
    {
        for_each(state, registers, [&](const Value& value) { m_effects.passed |= value.from; });
    }
    static void forget(State& state, Registers registers) { for_each(state, registers, [](Value& value) { value = {}; }); }

    bool is_at_return(const State& state) const
    {
        return state.registers[m_convention.stack] == Value { .kind = Kind::Stack };
    }
    // Where the stack pointer is another one, this is on its way to the handler of an exception.
    void finish(const State& state, Registers changed_by_last)
    {
        if (!is_at_return(state))
            return;
        m_effects.returns = true;
        for (unsigned number = 0; number < state.registers.size(); ++number) {
            const Value same { .from = register_bit(number), .kind = Kind::Entry };
            if (number != m_convention.stack && (changed_by_last >> number & 1 || state.registers[number] != same))
                m_effects.changed |= register_bit(number);
        }
    }
    void use_callee(uint32_t index, State& state)
    {
        const StubEffects& callee = m_finder.m_effects[index];
        m_callees.push_back(index);
        take(state, callee.taken);
        pass(state, callee.passed);
    }
    // To the start of another stub, with everything on the stack as it was.
    void leave_to(uint32_t index, State& state)
    {
        use_callee(index, state);
        const StubEffects& other = m_finder.m_effects[index];
        m_effects.takes_stack |= other.takes_stack;
        // One that returns in the place of its caller does not say what it changes.
        if (other.returns && m_finder.m_returning[m_finder.m_entries[index]])
            finish(state, other.changed);
    }

    // Whether there is anything new to find from here on; what other ways here have found is added to the state.
    bool enter(uint32_t at, State& state)
    {
        if (at >= m_finder.m_reader.size())
            return false;
        if (at != m_start && is_at_return(state)) {
            if (const uint32_t index = m_finder.index_of(at); index != none) {
                leave_to(index, state);
                return false;
            }
        }
        if (!m_finder.m_reader.has(at, SharedCodeReader::is_branch_target))
            return true;
        note_copy(state);
        const auto [label, is_new] = m_labels.try_emplace(at, state);
        if (is_new)
            return true;
        if (!label->second.unite(state))
            return false;
        state = label->second;
        return true;
    }

    bool follow(const CodeStep&, uint32_t at, State&);
    bool call(const CodeStep&, uint32_t at, State&);
    void call_away(const CodeStep&, uint32_t at, const walk::Step&, State&);
    std::span<const uint32_t> handlers_of(const walk::Step&, const State&) const;
    void jump_away(const CodeStep&, uint32_t at, const walk::Step&, State&);
    void apply(const walk::Step&, unsigned index, const CodeStep&, uint32_t at, State&);
    void load(uint8_t to, const walk::Memory&, std::optional<int32_t> slot, State&);

    const StubEffectsFinder& m_finder;
    const RegisterConvention& m_convention;
    uint32_t m_start;
    bool m_is_x86;
    StubEffects m_effects;
    uint64_t m_work { 0 }; // that m_finder does not know of yet
    std::vector<uint32_t> m_callees;
    std::vector<std::pair<uint32_t, State>> m_ways;
    std::unordered_map<uint32_t, State> m_labels;
};

// Of eight bytes to a general register.
void StubEffectsFinder::Walk::load(uint8_t to, const walk::Memory& memory, std::optional<int32_t> slot, State& state)
{
    Value result;
    const uint8_t instance = m_finder.m_reader.code().instance();
    if (slot) {
        const Value* value = state.slot(*slot);
        result = value ? *value : Value {};
        // On x86-64 the return address is in front of what the caller pushed.
        m_effects.takes_stack |= !value && *slot >= (m_is_x86 ? 8 : 0);
    } else if (memory.base < walk::most_registers) {
        const Value& base = state.registers[memory.base];
        const Value* index = memory.index < walk::most_registers ? &state.registers[memory.index] : nullptr;
        const bool is_table = !memory.displacement || memory.displacement == m_finder.m_place_of_native_functions;
        if (memory.base == instance && !index && is_table)
            result.kind = Kind::Table;
        else if (base.is(Kind::Table))
            result.kind = Kind::Operation;
        else if (memory.base == instance && index && memory.scale == sizeof(uint64_t)) {
            const int64_t number = index->is(Kind::Sum) ? index->place : 0;
            const int64_t place = number * int64_t { sizeof(uint64_t) } + memory.displacement;
            if (!m_finder.handlers_at(place).empty())
                result = { .place = static_cast<int32_t>(place), .kind = Kind::Handler };
        }
    }
    state.registers[to] = result;
}

// What one step does with registers and with the stack. The step of a pair for ARM64 is the first or second of two.
void StubEffectsFinder::Walk::apply(const walk::Step& step, unsigned index, const CodeStep& code, uint32_t at, State& state)
{
    using walk::Action;
    const walk::Memory& memory = step.memory;
    std::optional<int32_t> slot;
    if (memory.base < walk::most_registers && memory.index == walk::no_register) {
        if (const Value& base = state.registers[memory.base]; base.is(Kind::Stack))
            slot = moved(base.place, memory.displacement);
    }
    Value& stack = state.registers[m_convention.stack];
    const Registers vectors_read = code.access.read >> first_vector_register;
    const Registers vectors_written = code.access.written >> first_vector_register;
    auto vector = [&]() -> Value& {
        const unsigned number = m_is_x86 ? static_cast<unsigned>(std::countr_zero(vectors_read | vectors_written))
                                         : arm64::detail::bits(word_at(m_finder.m_image, at), index ? 10 : 0, 5);
        return state.registers[first_vector_register + number % 32];
    };
    auto do_other = [&] {
        if (const Value* value = slot && memory.is_used ? state.slot(*slot) : nullptr)
            m_effects.taken |= value->from;
        take(state, code.access.read);
        forget(state, code.access.written);
    };
    const bool is_general = step.from < walk::most_registers;
    switch (step.action) {
    case Action::Push:
        if (!is_general)
            take(state, code.access.read);
        stack.place = moved(stack.place, -8);
        if (stack.is(Kind::Stack))
            state.set_slot(stack.place, is_general ? state.registers[step.from] : Value {});
        return;
    case Action::Pop: {
        if (is_general) // leave
            stack = state.registers[step.from];
        const Value* value = stack.is(Kind::Stack) ? state.slot(stack.place) : nullptr;
        const Value result = value ? *value : Value {};
        stack.place = moved(stack.place, 8);
        state.registers[step.to % walk::most_registers] = result;
        return;
    }
    case Action::Move:
        if (step.width != 8)
            break;
        state.registers[step.to % walk::most_registers] = state.registers[step.from % walk::most_registers];
        return;
    case Action::Exchange:
        std::swap(state.registers[step.to % walk::most_registers], state.registers[step.from % walk::most_registers]);
        return;
    case Action::Address: {
        if (memory.base >= walk::most_registers)
            break;
        const Value base = state.registers[memory.base];
        const auto to = static_cast<uint8_t>(step.to % walk::most_registers);
        if (slot)
            state.registers[to] = { .place = *slot, .kind = Kind::Stack };
        else {
            do_other();
            if (base.is(Kind::Table))
                state.registers[to].kind = Kind::Table;
            else if (memory.index == walk::no_register)
                state.registers[to] = { .place = static_cast<int32_t>(memory.displacement), .kind = Kind::Sum };
        }
        return;
    }
    case Action::AddMemory:
        do_other();
        if (memory.base == m_finder.m_reader.code().instance() && memory.index == walk::no_register && !memory.displacement)
            state.registers[step.to % walk::most_registers].kind = Kind::Table;
        return;
    case Action::And:
        // The place is not known then, but it is always the same, far from all others.
        if (step.to == m_convention.stack) {
            constexpr int32_t aligned = -(1 << 24);
            stack = { .place = aligned, .kind = Kind::Stack };
            return;
        }
        break;
    case Action::Store:
        if (slot && vectors_read) {
            state.set_slot(*slot, vector());
            return;
        }
        if (slot && is_general && step.width == 8) {
            state.set_slot(*slot, state.registers[step.from]);
            return;
        }
        do_other();
        if (slot)
            state.set_slot(*slot, {});
        return;
    case Action::StoreConstant:
        do_other();
        if (slot)
            state.set_slot(*slot, {});
        return;
    case Action::Load:
        if (step.width != 8)
            break;
        if (!slot)
            take(state, code.access.read);
        load(static_cast<uint8_t>(step.to % walk::most_registers), memory, slot, state);
        return;
    default:
        // movq between a general and a vector register, which some stubs use to keep the latter.
        if (m_is_x86 && !memory.is_used) {
            const std::span<const uint8_t> bytes = m_finder.m_image.code().subspan(at);
            const bool is_long = bytes.size() > 4 && bytes[0] == 0x66 && (bytes[1] & 0xf8) == 0x48 && bytes[2] == 0x0f;
            if (is_long && (bytes[3] | 0x10) == 0x7e && bytes[4] >= 0xc0) {
                Value& vector_register = state.registers[first_vector_register + (bytes[4] >> 3 & 7) + (bytes[1] & 4 ? 8 : 0)];
                Value& general = state.registers[(bytes[4] & 7) + (bytes[1] & 1 ? 8 : 0)];
                (bytes[3] == 0x7e ? general : vector_register) = bytes[3] == 0x7e ? vector_register : general;
                return;
            }
        }
        if (!m_is_x86 && !memory.is_used) {
            const uint32_t word = word_at(m_finder.m_image, at);
            const uint32_t from = arm64::detail::bits(word, 5, 5);
            const uint32_t to = arm64::detail::bits(word, 0, 5);
            constexpr uint32_t zero = 31;
            // fmov Xd, Dn and fmov Dd, Xn
            if ((word & 0xfffffc00) == 0x9e660000 && to != zero) {
                state.registers[to] = state.registers[first_vector_register + from];
                return;
            }
            if ((word & 0xfffffc00) == 0x9e670000 && from != zero) {
                state.registers[first_vector_register + to] = state.registers[from];
                return;
            }
        }
        if (slot && memory.is_used && vectors_written && !vectors_read) {
            const Value* value = state.slot(*slot);
            m_effects.takes_stack |= !value && *slot >= (m_is_x86 ? 8 : 0);
            vector() = value ? *value : Value {};
            return;
        }
        break;
    }
    if (slot && memory.is_used)
        m_effects.takes_stack |= !state.slot(*slot) && *slot >= (m_is_x86 ? 8 : 0);
    do_other();
}

// Returns whether the code goes on behind it.
bool StubEffectsFinder::Walk::call(const CodeStep& code, uint32_t, State& state)
{
    if (code.target == m_finder.m_save || code.target == m_finder.m_restore) {
        const Value stack = state.registers[m_convention.stack];
        constexpr unsigned vectors = 16;
        for (unsigned number = 0; number < vectors; ++number) {
            Value& vector = state.registers[first_vector_register + number];
            const int32_t place = moved(stack.place, number * int64_t { sizeof(uint64_t) });
            const Value* slot = state.slot(place);
            if (!stack.is(Kind::Stack))
                vector = {};
            else if (code.target == m_finder.m_save)
                state.set_slot(place, vector);
            else
                vector = slot ? *slot : Value {};
        }
        return true;
    }
    const uint32_t index = m_finder.index_of(code.target);
    if (index == none) {
        pass(state, m_convention.general_arguments | m_convention.vector_arguments);
        forget(state, m_convention.volatiles | (m_is_x86 ? register_bit(x86::r12) : 0));
        return true;
    }
    use_callee(index, state);
    forget(state, m_finder.m_effects[index].changed);
    return m_finder.m_returning[code.target];
}

// Of a handler, through the runtime table, or of a function of the program or of the engine.
void StubEffectsFinder::Walk::call_away(const CodeStep& code, uint32_t at, const walk::Step& step, State& state)
{
    take(state, code.access.read);
    if (const std::span<const uint32_t> handlers = handlers_of(step, state); !handlers.empty()) {
        Registers changed = 0;
        for (uint32_t index : handlers) {
            if (index == none)
                continue;
            use_callee(index, state);
            changed |= m_finder.m_effects[index].changed;
        }
        forget(state, changed);
        return;
    }
    const std::vector<SharedCodeReader::RuntimeCall>& calls = m_finder.m_reader.runtime_calls();
    const auto known = std::ranges::lower_bound(calls, at, {}, &SharedCodeReader::RuntimeCall::at);
    const uint8_t through = step.from < walk::most_registers ? step.from : step.memory.base;
    const Kind kind = through < walk::most_registers ? state.registers[through].kind : Kind::Other;
    bool is_operation = kind == Kind::Operation || (kind == Kind::Table && step.from >= walk::most_registers);
    const bool is_known = known != calls.end() && known->at == at;
    is_operation |= is_known;
    if (is_known && known->entry < m_finder.m_taken_by_operations.size() && m_finder.m_taken_by_operations[known->entry])
        take(state, *m_finder.m_taken_by_operations[known->entry]);
    else
        pass(state, m_convention.general_arguments | m_convention.vector_arguments);
    if (is_known && known->entry < m_finder.m_changed_by_operations.size() && m_finder.m_changed_by_operations[known->entry]) {
        forget(state, m_finder.m_changed_by_operations[known->entry]);
        return;
    }
    // Functions of the program keep nothing for their callers; those of C++ do.
    forget(state, m_convention.volatiles | (m_is_x86 && !is_operation ? register_bit(x86::r12) : 0));
}

// Of a jump or call that goes to one of them.
std::span<const uint32_t> StubEffectsFinder::Walk::handlers_of(const walk::Step& step, const State& state) const
{
    if (step.from < walk::most_registers) {
        const Value& value = state.registers[step.from];
        return value.is(Kind::Handler) ? m_finder.handlers_at(value.place) : std::span<const uint32_t> {};
    }
    const walk::Memory& memory = step.memory;
    if (memory.base != m_finder.m_reader.code().instance() || memory.index == walk::no_register || memory.scale != 8)
        return {};
    return m_finder.handlers_at(memory.displacement);
}

void StubEffectsFinder::Walk::jump_away(const CodeStep& code, uint32_t at, const walk::Step& step, State& state)
{
    const std::span<const uint32_t> handlers = handlers_of(step, state);
    if (handlers.empty() || !is_at_return(state)) {
        call_away(code, at, step, state);
        finish(state, 0);
        return;
    }
    take(state, code.access.read);
    for (uint32_t index : handlers) {
        if (index != none)
            leave_to(index, state);
    }
}

// Returns whether the code goes on behind the instruction.
bool StubEffectsFinder::Walk::follow(const CodeStep& code, uint32_t at, State& state)
{
    std::array<walk::Step, 3> steps;
    unsigned count = 1;
    CodeStep exact = code;
    const Image& image = m_finder.m_image;
    if (m_is_x86) {
        x86::Instruction next;
        x86::decode(image.code().subspan(at), next);
        steps[0] = walk::from_x86(next, at);
    } else {
        const uint32_t word = word_at(image, at);
        count = walk::from_arm64(word, at, image.place_of_code(at) & 0xfff, steps);
        if ((word & 0x5fe00000) == 0x5ac00000) // clz and others: what looks like a second register is the operation
            exact.access.read = register_bit(arm64::detail::bits(word, 5, 5));
        else if ((word & 0x7f800000) == 0x33000000) // bfi keeps the other bits
            exact.access.read |= register_bit(arm64::detail::bits(word, 0, 5));
        exact.access.read &= ~register_bit(arm64::sp_or_zero);
        exact.access.written &= ~register_bit(arm64::sp_or_zero);
    }
    switch (code.flow) {
    case Flow::Calls:
        return call(exact, at, state);
    case Flow::CallsAway:
        call_away(exact, at, steps[0], state);
        return true;
    case Flow::JumpsAway:
        jump_away(exact, at, steps[0], state);
        return false;
    case Flow::Returns:
        finish(state, 0);
        return false;
    case Flow::Stops:
        return false;
    case Flow::Jumps:
        m_ways.emplace_back(code.target, std::move(state));
        return false;
    case Flow::Branches:
        take(state, exact.access.read);
        note_copy(state);
        m_ways.emplace_back(code.target, state);
        return true;
    case Flow::GoesOn:
        break;
    }
    for (unsigned index = 0; index < count; ++index)
        apply(steps[index], index, exact, at, state);
    constexpr size_t most_slots = 256;
    if (state.slots.size() > most_slots)
        state.slots.clear();
    return true;
}

StubEffectsFinder::StubEffectsFinder(const Image& image, const SharedCodeReader& reader, std::span<const uint32_t> entries,
    const std::vector<bool>& returning, std::span<const std::optional<Registers>> taken_by_operations,
    std::optional<int32_t> handlers)
    : m_image(image)
    , m_reader(reader)
    , m_convention(register_convention(image))
    , m_entries(entries)
    , m_returning(returning)
    , m_taken_by_operations(taken_by_operations)
    , m_place_of_handlers(handlers)
    , m_effects(entries.size())
    , m_most_work(work_for_byte * reader.size())
{
    if (!handlers || image.section(Section::SlotHandlers).size() != slot_tables * slot_kinds * sizeof(uint32_t))
        return;
    m_handlers.reserve(slot_tables * slot_kinds);
    for (uint32_t index = 0; index < slot_tables * slot_kinds; ++index)
        m_handlers.push_back(index_of(image.section_word(Section::SlotHandlers, index)));
}

uint32_t StubEffectsFinder::index_of(uint32_t at) const
{
    const auto found = std::ranges::lower_bound(m_entries, at);
    return found != m_entries.end() && *found == at ? static_cast<uint32_t>(found - m_entries.begin()) : none;
}

// The table that a jump through [instance + 8 * kind + place] uses; nothing if there is none.
std::span<const uint32_t> StubEffectsFinder::handlers_at(int64_t place) const
{
    constexpr int64_t size_of_table = slot_kinds * sizeof(uint64_t);
    const int64_t distance = place - m_place_of_handlers.value_or(0);
    if (m_handlers.empty() || distance < 0 || distance % size_of_table || distance / size_of_table >= slot_tables)
        return {};
    return std::span(m_handlers).subspan(static_cast<size_t>(distance / size_of_table) * slot_kinds, slot_kinds);
}

StubEffects StubEffectsFinder::of(uint32_t at) const
{
    Walk walk(*this, at);
    walk.run();
    return walk.effects();
}

const std::vector<StubEffects>& StubEffectsFinder::run()
{
    // What a stub does depends on those that it calls. All start with nothing and are looked at again when one of
    // those got more, which ends because effects only grow.
    std::vector<uint32_t> work(m_entries.size());
    for (uint32_t index = 0; index < work.size(); ++index)
        work[index] = index;
    std::vector<std::vector<uint32_t>> callees(m_entries.size());
    std::vector<std::vector<uint32_t>> callers(m_entries.size());
    std::vector<StubEffects> results;
    while (!work.empty()) {
        // Large stubs are next to each other, and every thread gets one piece of the list.
        std::ranges::shuffle(work, std::minstd_rand {});
        results.assign(work.size(), {});
        parallel_for(work.size(), [&](size_t first, size_t last, unsigned) {
            for (size_t place = first; place < last; ++place) {
                Walk walk(*this, m_entries[work[place]]);
                walk.run();
                results[place] = walk.effects();
                callees[work[place]] = std::move(walk.callees());
            }
        });
        // The sum is the same in whatever order the walks were made, unlike the one that goes beyond the limit.
        if (has_given_up()) {
            m_effects.assign(m_effects.size(), of(0));
            return m_effects;
        }
        std::vector<uint32_t> next;
        for (size_t place = 0; place < work.size(); ++place) {
            const uint32_t index = work[place];
            for (uint32_t callee : callees[index])
                callers[callee].push_back(index);
        }
        for (size_t place = 0; place < work.size(); ++place) {
            StubEffects& known = m_effects[work[place]];
            const StubEffects& more = results[place];
            const StubEffects all { .taken = known.taken | more.taken,
                .changed = known.changed | more.changed,
                .passed = known.passed | more.passed,
                .takes_stack = known.takes_stack || more.takes_stack,
                .returns = known.returns || more.returns };
            if (all == known)
                continue;
            known = all;
            next.insert(next.end(), callers[work[place]].begin(), callers[work[place]].end());
        }
        std::ranges::sort(next);
        next.erase(std::ranges::unique(next).begin(), next.end());
        work = std::move(next);
    }
    return m_effects;
}

} // namespace bunaot

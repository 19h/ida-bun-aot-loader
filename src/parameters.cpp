#include "parameters.hpp"

#include "functions.hpp"
#include "shared_code.hpp"
#include "x86.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <map>
#include <mutex>
#include <set>
#include <shared_mutex>
#include <unordered_map>

namespace bunaot {

namespace {

// What is known of one function.
struct Use {
    struct Call {
        uint32_t target;     // code offset
        Registers untouched; // what still has the value that the caller of this function gave it
    };

    Registers taken { 0 };
    std::vector<Call> calls;
    Registers open { 0 };          // what is untouched where code goes on that nothing is known of
    bool returns_general { false };     // changes the register for general results before it returns
    bool returns_vector { false };
};

// Not a handler: nothing calls one, and what it takes is known.
bool is_of_program(const CodeItem& item) { return item.kind == ItemKind::Function || item.kind == ItemKind::Part; }

class UseOfFunctions {
public:
    UseOfFunctions(const Image&, const SharedCode&, std::span<const CodeItem>);

    const Use& operator[](size_t item) const { return m_uses[item]; }

    struct SharedUse : StubUse {
        Registers lost { 0 }; // what no longer has the value of the caller; only a part of `changed`
        Registers counted { 0 }; // the registers for values if its prototype has a count of them, though not all of them
    };
    const SharedUse& stub_at(uint32_t code_offset) const;
    bool has_given_up() const { return m_stub_uses.has_given_up(); }
    // The function that starts at a place; `none` if none does.
    uint32_t item_at(uint32_t code_offset) const;

private:
    struct State;
    struct Walk;

    Use follow(uint32_t item, uint32_t start) const;
    bool follow(const CodeStep&, State&, Walk&) const;
    uint32_t item_around(uint32_t code_offset) const;
    uint32_t use_of(uint32_t target) const;
    void follow_targets_inside();
    void pass_on();

    const Image& m_image;
    const SharedCode& m_shared;
    std::span<const CodeItem> m_items;
    const RegisterConvention& m_convention;
    Registers m_arguments;
    std::vector<Use> m_uses;                   // of the items, and of the code from each of these places on
    std::unordered_map<uint32_t, uint32_t> m_use_inside {}; // the last ones, by code offset
    mutable std::shared_mutex m_mutex;
    mutable StubUses m_stub_uses;
    mutable std::unordered_map<uint32_t, SharedUse> m_stubs;
};

// 0 for a name that is no register of these conventions.
Registers register_with_name(std::string_view name, bool is_x86)
{
    constexpr std::array<std::string_view, 16> x86_names { "rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi", "r8", "r9",
        "r10", "r11", "r12", "r13", "r14", "r15" };
    const bool is_vector = is_x86 ? name.starts_with("xmm") : name.starts_with('D') || name.starts_with('Q');
    if (!is_vector && is_x86) {
        // Only the numbered ones have names for a part that occur here: r10d.
        const std::string_view whole = name.size() > 2 && name.ends_with('d') ? name.substr(0, name.size() - 1) : name;
        const auto known = std::ranges::find(x86_names, whole);
        return known != x86_names.end() ? register_bit(static_cast<unsigned>(known - x86_names.begin())) : 0;
    }
    unsigned number = 0;
    for (const char digit : name.substr(std::min(name.size(), name.find_first_of("0123456789"))))
        number = digit >= '0' && digit <= '9' ? number * 10 + static_cast<unsigned>(digit - '0') : first_vector_register;
    return number < first_vector_register && name.size() > 1 ? register_bit(number + (is_vector ? first_vector_register : 0)) : 0;
}

// The registers that a prototype names: f@<rax>(JSValue key@<rsi>).
Registers registers_in(std::string_view prototype, bool is_x86)
{
    Registers result = 0;
    const size_t parameters = prototype.find('(');
    for (size_t at = prototype.find("@<", parameters); at != prototype.npos; at = prototype.find("@<", at + 1)) {
        const std::string_view name = prototype.substr(at + 2);
        result |= register_with_name(name.substr(0, name.find('>')), is_x86);
    }
    return result;
}

// __spoils<rax,r10>; all without such a list.
Registers changed_registers_in(std::string_view prototype, bool is_x86)
{
    constexpr std::string_view start = "__spoils<";
    const size_t at = prototype.find(start);
    if (at == prototype.npos)
        return ~Registers { 0 };
    std::string_view list = prototype.substr(at + start.size());
    list = list.substr(0, list.find('>'));
    Registers result = 0;
    while (!list.empty()) {
        const size_t end = std::min(list.size(), list.find(','));
        result |= register_with_name(list.substr(0, end), is_x86);
        list.remove_prefix(std::min(list.size(), end + 1));
    }
    return result;
}

UseOfFunctions::UseOfFunctions(const Image& image, const SharedCode& shared, std::span<const CodeItem> items)
    : m_image(image)
    , m_shared(shared)
    , m_items(items)
    , m_convention(register_convention(image))
    , m_arguments(m_convention.general_arguments | m_convention.vector_arguments)
    , m_uses(items.size())
    , m_stub_uses(image)
{
    // What is found out about stubs that call each other in a circle depends on the first one that is asked for, which must
    // not be up to the threads.
    for (const SharedEntry& entry : shared.entries())
        stub_at(entry.code_start);
    parallel_for(items.size(), [&](size_t first, size_t last, unsigned) {
        for (size_t item = first; item < last; ++item) {
            if (is_of_program(items[item]))
                m_uses[item] = follow(static_cast<uint32_t>(item), items[item].code_start);
        }
    });
    follow_targets_inside();
    pass_on();
}

// The caller has done there what the start of the function does: it moves values to where the rest wants them.
void UseOfFunctions::follow_targets_inside()
{
    // Programs need a tenth of their code for this.
    uint64_t left = 4 * uint64_t { m_image.code().size() };
    std::vector<uint32_t> more;
    size_t first = 0;
    do {
        more.clear();
        for (; first < m_uses.size(); ++first) {
            for (const Use::Call& call : m_uses[first].calls) {
                if (use_of(call.target) == none && item_around(call.target) != none)
                    more.push_back(call.target);
            }
        }
        std::ranges::sort(more);
        const auto repeated = std::ranges::unique(more);
        more.erase(repeated.begin(), repeated.end());
        for (const uint32_t target : more) {
            const CodeItem& item = m_items[item_around(target)];
            const uint64_t size = item.code_end - item.code_start;
            if (size > left)
                return;
            left -= size;
        }
        std::vector<Use> uses(more.size());
        parallel_for(more.size(), [&](size_t begin, size_t end, unsigned) {
            for (size_t index = begin; index < end; ++index)
                uses[index] = follow(item_around(more[index]), more[index]);
        });
        for (size_t index = 0; index < more.size(); ++index)
            m_use_inside.emplace(more[index], static_cast<uint32_t>(m_uses.size() + index));
        std::ranges::move(uses, std::back_inserter(m_uses));
    } while (!more.empty());
}

uint32_t UseOfFunctions::item_around(uint32_t code_offset) const
{
    const auto next = std::ranges::upper_bound(m_items, code_offset, {}, &CodeItem::code_start);
    if (next == m_items.begin())
        return none;
    const auto found = std::prev(next);
    return code_offset < found->code_end && is_of_program(*found) ? static_cast<uint32_t>(found - m_items.begin()) : none;
}

uint32_t UseOfFunctions::use_of(uint32_t target) const
{
    if (const uint32_t item = item_at(target); item != none)
        return item;
    const auto inside = m_use_inside.find(target);
    return inside != m_use_inside.end() ? inside->second : none;
}

uint32_t UseOfFunctions::item_at(uint32_t code_offset) const
{
    const auto found = std::ranges::lower_bound(m_items, code_offset, {}, &CodeItem::code_start);
    const bool is_known = found != m_items.end() && found->code_start == code_offset && is_of_program(*found);
    return is_known ? static_cast<uint32_t>(found - m_items.begin()) : none;
}

const UseOfFunctions::SharedUse& UseOfFunctions::stub_at(uint32_t code_offset) const
{
    {
        const std::shared_lock lock(m_mutex);
        if (const auto known = m_stubs.find(code_offset); known != m_stubs.end())
            return known->second;
    }
    const std::scoped_lock lock(m_mutex);
    auto [known, is_new] = m_stubs.try_emplace(code_offset);
    if (is_new) {
        static_cast<StubUse&>(known->second) = m_stub_uses.of(code_offset);
        // The code of a stub for calls reads all registers that arguments can be in; its prototype knows how many there
        // are. That of a family can name what a member does not need, though, and that of an operation of the runtime is
        // about the registers of its function, not about those of a stub that moves something there.
        StubUse& use = known->second;
        const SharedEntry* entry = m_shared.entry(m_shared.offset_in_first_copy(code_offset));
        if (entry && !entry->prototype.empty()) {
            Registers taken = 0;
            for (Registers rest = registers_in(entry->prototype, m_image.is_x86()); rest; rest &= rest - 1) {
                const auto number = static_cast<unsigned>(std::countr_zero(rest));
                const Registers given = number < use.given.size() ? use.given[number] : 0;
                if ((use.taken | given) & register_bit(number))
                    taken |= register_bit(number);
                else if (entry->row == none)
                    taken |= given;
            }
            use.taken = taken;
        }
        // The prototypes know more about what stubs keep.
        known->second.lost = use.changed;
        if (entry)
            known->second.lost &= changed_registers_in(entry->prototype, m_image.is_x86());
        if (entry && entry->prototype.contains("argumentCount@<"))
            known->second.counted = m_convention.all_values();
        if (entry && entry->noreturn)
            known->second.returns = false;
    }
    return known->second;
}

// What is known at a place in a function, on any way to it.
struct UseOfFunctions::State {
    Registers untouched;     // these have the values from the call
    Registers written { 0 };
    int64_t count { -1 };    // of arguments, for the next call through a value; -1 if it is not known

    bool operator==(const State&) const = default;

    bool add(const State& other)
    {
        const State before = *this;
        untouched |= other.untouched;
        written |= other.written;
        count = count == other.count ? count : -1;
        return *this != before;
    }
};

struct UseOfFunctions::Walk {
    uint32_t item;
    Use use {};
    std::map<uint32_t, State> states {}; // at the targets of jumps
    std::vector<uint32_t> ways {};       // those of them where something new is known

    void go_to(uint32_t target, const State& state)
    {
        auto [known, is_new] = states.try_emplace(target, state);
        if (is_new || known->second.add(state))
            ways.push_back(target);
    }
};

Use UseOfFunctions::follow(uint32_t index, uint32_t start) const
{
    const CodeItem& item = m_items[index];
    Walk walk { .item = index };
    walk.go_to(start, { .untouched = m_arguments });
    const size_t most_steps = std::max<size_t>(1 << 12, 4 * size_t { std::max(item.code_end, item.code_start) - item.code_start });
    size_t steps = 0;
    while (!walk.ways.empty()) {
        uint32_t at = walk.ways.back();
        walk.ways.pop_back();
        State state = walk.states.at(at);
        for (bool is_first = true; state.untouched; is_first = false) {
            if (auto known = is_first ? walk.states.end() : walk.states.find(at); known != walk.states.end()) {
                if (!known->second.add(state))
                    break;
                state = known->second;
            }
            if (const uint32_t next = at == item.code_start ? none : item_at(at); next != none) { // runs into the one behind it
                walk.use.calls.push_back({ at, state.untouched });
                break;
            }
            const std::optional<CodeStep> step = code_step_at(m_image, at);
            if (!step || ++steps > most_steps) {
                walk.use.open |= state.untouched;
                break;
            }
            if (!follow(*step, state, walk))
                break;
            at = step->next;
        }
        if (!state.untouched)
            walk.use.returns_general = true; // nothing says what the rest does
    }
    walk.use.taken &= m_arguments;
    return std::move(walk.use);
}

// Returns false where nothing goes on behind the instruction.
bool UseOfFunctions::follow(const CodeStep& step, State& state, Walk& walk) const
{
    using Flow = CodeStep::Flow;
    Use& use = walk.use;
    auto change = [&](Registers registers) {
        state.untouched &= ~registers;
        state.written |= registers;
        if (registers & register_bit(m_convention.count))
            state.count = -1;
    };
    use.taken |= step.access.read & state.untouched;
    change(step.access.written);
    if (step.constant_in == m_convention.count)
        state.count = step.constant;

    switch (step.flow) {
    case Flow::GoesOn:
        return true;
    case Flow::CallsAway:
        if (state.count >= 0)
            use.taken |= m_convention.without_unused(~Registers { 0 }, state.count) & m_convention.all_values() & state.untouched;
        change(m_convention.volatiles);
        return true;
    case Flow::JumpsAway:
        use.open |= state.untouched;
        return false;
    case Flow::Returns:
        use.returns_general |= (state.written & register_bit(0)) != 0;
        use.returns_vector |= (state.written & register_bit(first_vector_register)) != 0;
        return false;
    case Flow::Stops:
        return false;
    case Flow::Calls:
    case Flow::Jumps:
    case Flow::Branches:
        break;
    }
    const bool is_call = step.flow == Flow::Calls;
    if (const uint32_t callee = item_at(step.target); callee != none) {
        if (step.flow != Flow::Branches || callee != walk.item)
            use.calls.push_back({ step.target, state.untouched });
    } else if (m_shared.offset_in_first_copy(step.target) != none) {
        const SharedUse& stub = stub_at(step.target);
        use.taken |= m_convention.without_unused(stub.taken | stub.counted, state.count) & stub.taken & state.untouched;
        if (is_call) {
            change(stub.lost);
            return stub.returns;
        }
    } else if (!is_call)
        walk.go_to(step.target, state);
    else
        use.calls.push_back({ step.target, state.untouched });
    if (is_call)
        change(m_convention.volatiles);
    return step.flow != Flow::Jumps;
}

// A function also takes what those it calls take from its caller.
void UseOfFunctions::pass_on()
{
    struct Caller {
        uint32_t use;
        Registers untouched;
    };
    std::vector<std::vector<Caller>> callers(m_uses.size());
    for (uint32_t item = 0; item < m_uses.size(); ++item) {
        for (const Use::Call& call : m_uses[item].calls) {
            if (const uint32_t callee = use_of(call.target); callee != none)
                callers[callee].push_back({ item, call.untouched });
        }
    }
    std::vector<uint32_t> changed;
    for (uint32_t item = 0; item < m_uses.size(); ++item) {
        if (m_uses[item].taken && !callers[item].empty())
            changed.push_back(item);
    }
    while (!changed.empty()) {
        const uint32_t item = changed.back();
        changed.pop_back();
        for (const Caller& caller : callers[item]) {
            Registers& taken = m_uses[caller.use].taken;
            const Registers more = m_uses[item].taken & caller.untouched & ~taken;
            if (!more)
                continue;
            taken |= more;
            changed.push_back(caller.use);
        }
    }
}

// A register that compiled code gives a value in.
struct Place {
    uint8_t number;
    std::string_view name;
};

// In the order in which direct calls use them (stubs/AOTConvention.h: directArgumentGPR); several results use the same.
std::span<const Place> general_places(bool is_x86)
{
    static constexpr std::array<Place, 8> on_x86 { { { x86::rdi, "rdi" }, { x86::rsi, "rsi" }, { x86::rdx, "rdx" }, { x86::rcx, "rcx" },
        { x86::r8, "r8" }, { x86::r9, "r9" }, { x86::rax, "rax" }, { x86::r10, "r10" } } };
    static constexpr std::array<Place, 8> on_arm64 { { { 0, "X0" }, { 1, "X1" }, { 2, "X2" }, { 3, "X3" }, { 4, "X4" }, { 5, "X5" },
        { 6, "X6" }, { 7, "X7" } } };
    return is_x86 ? on_x86 : on_arm64;
}

// Where functions leave their results. No table says it: a number can come back in a vector register, and what the caller
// would only take apart, such as a new object, in several registers (plan/AOTScalarizedResults.cpp). But callers read the
// result behind their calls.
class ResultsOfFunctions {
public:
    ResultsOfFunctions(const Image&, const SharedCode&, std::span<const CodeItem>, const UseOfFunctions&);

    // 0 if nothing shows it.
    Registers operator[](size_t item) const { return m_results[item]; }

private:
    struct Read {
        uint32_t item;
        Registers registers;
    };
    // `from` returns with what `by`, which it calls last, has left in these registers.
    struct Handed {
        uint32_t from;
        uint32_t by;
        Registers registers;
        bool is_result; // it does nothing in between
    };
    struct Found {
        std::vector<Read> reads;
        std::vector<Handed> handed;
    };

    void read(uint32_t item, Found&) const;
    uint32_t item_around(uint32_t code_offset) const;
    void pass_on(const std::vector<Handed>&);

    const Image& m_image;
    const SharedCode& m_shared;
    std::span<const CodeItem> m_items;
    const UseOfFunctions& m_uses;
    Registers m_possible;
    std::vector<Registers> m_results;
};

ResultsOfFunctions::ResultsOfFunctions(
    const Image& image, const SharedCode& shared, std::span<const CodeItem> items, const UseOfFunctions& uses)
    : m_image(image)
    , m_shared(shared)
    , m_items(items)
    , m_uses(uses)
    , m_possible(register_convention(image).vector_arguments)
    , m_results(items.size())
{
    for (const Place& place : general_places(image.is_x86()))
        m_possible |= register_bit(place.number);
    std::vector<Found> found(max_workers);
    parallel_for(items.size(), [&](size_t first, size_t last, unsigned worker) {
        for (size_t item = first; item < last; ++item) {
            if (is_of_program(items[item]))
                read(static_cast<uint32_t>(item), found[worker]);
        }
    });
    std::vector<Handed> handed;
    for (const Found& part : found) {
        for (const Read& read : part.reads)
            m_results[read.item] |= read.registers;
        handed.insert(handed.end(), part.handed.begin(), part.handed.end());
    }
    pass_on(handed);
}

// Direct calls can skip the start of a function.
uint32_t ResultsOfFunctions::item_around(uint32_t code_offset) const
{
    const auto next = std::ranges::upper_bound(m_items, code_offset, {}, &CodeItem::code_start);
    if (next == m_items.begin())
        return none;
    const auto found = std::prev(next);
    return code_offset < found->code_end && is_of_program(*found) ? static_cast<uint32_t>(found - m_items.begin()) : none;
}

// From one instruction to the next, whatever the ways through the code are: what a call leaves is used up soon. Only jumps
// that the code takes on its way from a call to there count.
void ResultsOfFunctions::read(uint32_t index, Found& found) const
{
    using Flow = CodeStep::Flow;
    const CodeItem& item = m_items[index];
    // The code of handlers and what is behind them belongs to the function as well, and returns for it.
    uint32_t end = item.code_end;
    for (size_t next = index + 1; next < m_items.size() && m_items[next].kind == ItemKind::Handler; ++next)
        end = next + 1 < m_items.size() ? m_items[next + 1].code_start : std::max(end, m_items[next].code_end);
    uint32_t callee = none;
    Registers left = 0; // what still has the value from there
    // Code that takes arguments does not need all registers that it reads, so only these say something.
    constexpr Registers only_result = register_bit(0) | register_bit(first_vector_register);
    bool is_used = false;
    auto use = [&](Registers registers) {
        if (!(registers & left))
            return;
        found.reads.push_back({ callee, registers & left });
        is_used = true;
    };
    bool goes_on = true;
    uint32_t at = item.code_start;
    uint32_t back = none; // where to go on after the code behind a jump
    constexpr unsigned most_steps_there = 32;
    unsigned steps_there = 0;
    while (at < end) {
        if (back != none && (!left || ++steps_there > most_steps_there)) {
            at = std::exchange(back, none);
            left = 0;
            continue;
        }
        // Most of the code is far from any call of a function, and the length of its instructions is all that matters.
        if (x86::Instruction plain; !left && m_image.is_x86()) {
            if (!x86::decode(m_image.code().subspan(at), plain))
                return;
            const bool has_target = plain.is_call() || plain.is_jump() || plain.is_conditional_jump();
            const uint64_t target = plain.target(at);
            const bool is_in_item = !plain.is_call() && target >= item.code_start && target < end;
            if (!has_target || is_in_item || target < m_image.header().shared_code_size) {
                at += plain.length;
                goes_on = !plain.ends_flow() && !plain.is_call();
                continue;
            }
        }
        const std::optional<CodeStep> step = code_step_at(m_image, at);
        if (!step)
            return;
        at = step->next;
        goes_on = step->flow == Flow::GoesOn || step->flow == Flow::Branches;
        use(step->access.read);
        left &= ~step->access.written;
        if (step->flow == Flow::GoesOn)
            continue;
        const bool is_direct = step->flow == Flow::Calls || step->flow == Flow::Jumps || step->flow == Flow::Branches;
        const bool is_inside = step->flow != Flow::Calls && step->target >= item.code_start && step->target < end;
        const uint32_t next = is_direct && !is_inside ? item_around(step->target) : none;
        if (next != none) {
            if (m_items[next].code_start == step->target)
                use(m_uses[next].taken & only_result);
            if (step->flow != Flow::Calls && back == none)
                found.handed.push_back({ index, next, m_possible, true });
        }
        switch (step->flow) {
        case Flow::Branches:
            break;
        case Flow::Calls:
            if (next != none) {
                callee = next;
                left = back == none ? m_possible : 0;
                is_used = false;
            } else if (left) {
                const StubUse& stub = m_uses.stub_at(step->target);
                const SharedEntry* entry = m_shared.entry(m_shared.offset_in_first_copy(step->target));
                if (entry && !entry->prototype.empty()) // otherwise it can be read on ways that nobody goes
                    use(stub.taken & only_result);
                left &= stub.returns ? ~stub.changed : 0;
            }
            break;
        case Flow::Jumps:
            if (left && is_inside) {
                if (back == none) {
                    back = at;
                    steps_there = 0;
                }
                at = step->target;
                break;
            }
            left = 0;
            break;
        case Flow::Returns:
            if (left)
                found.handed.push_back({ index, callee, left, left == m_possible && !is_used });
            [[fallthrough]];
        default:
            left = 0;
            break;
        }
    }
    if (const uint32_t next = goes_on ? m_uses.item_at(at) : none; next != none)
        found.handed.push_back({ index, next, m_possible, true });
}

// What the callers of a function read is what the ones have left that it calls last. If nobody reads the results of a
// function, they are the ones of these.
void ResultsOfFunctions::pass_on(const std::vector<Handed>& handed)
{
    std::vector<std::vector<Handed>> by_function(m_items.size());
    auto spread = [&](std::vector<uint32_t> open, bool to_callers, const std::vector<char>& is_fixed) {
        while (!open.empty()) {
            const uint32_t item = open.back();
            open.pop_back();
            for (const Handed& next : by_function[item]) {
                const uint32_t other = to_callers ? next.from : next.by;
                const Registers more = m_results[item] & next.registers & ~m_results[other];
                if (!more || (to_callers && (is_fixed[other] || !next.is_result)))
                    continue;
                m_results[other] |= more;
                open.push_back(other);
            }
        }
    };
    for (const bool to_callers : { false, true }) {
        for (std::vector<Handed>& list : by_function)
            list.clear();
        for (const Handed& next : handed)
            by_function[to_callers ? next.by : next.from].push_back(next);
        std::vector<uint32_t> open;
        std::vector<char> is_fixed(m_items.size());
        for (uint32_t item = 0; item < m_items.size(); ++item) {
            is_fixed[item] = m_results[item] != 0;
            if (is_fixed[item])
                open.push_back(item);
        }
        spread(std::move(open), to_callers, is_fixed);
    }
}

class Prototypes {
public:
    explicit Prototypes(const Image& image)
        : m_is_x86(image.is_x86())
        , m_convention(register_convention(image))
    {
    }

    // `results` is 0 if nothing is known about them.
    std::string of_body(const Use&, Registers results) const;
    void add_values(std::string& prototype, const Use&) const;
    void shorten(std::string& prototype, const Use&) const;
    static void name_parameters(std::string& prototype, std::span<const std::string> names);
    // The type of several results, and a line for the comment; "" for others.
    std::string declaration_of(Registers results) const;
    std::string description_of(Registers results) const;

private:
    struct Results {
        size_t general; // the number of registers of each kind
        size_t vector;
    };
    Results count(Registers results) const;
    static std::string name_of(Results);

    const bool m_is_x86;
    const RegisterConvention& m_convention;
};

// Which of its registers has which parameter of the source is not certain, since captures come in the same registers and
// parameters that nobody uses in none (plan/AOTCallingConventions.cpp). So they only have numbers.
std::string Prototypes::of_body(const Use& use, Registers results) const
{
    const std::span<const Place> places = general_places(m_is_x86);
    const std::string_view vector = m_is_x86 ? "xmm" : "D";
    const Results count = this->count(results);
    const size_t all = count.general + count.vector;
    std::string result;
    if (all > 1) {
        result = name_of(count) + " __usercall f@<";
        unsigned offset = 0;
        for (size_t index = 0; index < count.general; ++index, offset += 8)
            result += std::format("{}:{},", offset, places[index].name);
        for (size_t index = 0; index < count.vector; ++index, offset += 8)
            result += std::format("{}:{}{}.8,", offset, vector, index);
        result.back() = '>';
        result += '(';
    } else if (all ? count.vector == 1 : use.returns_vector && !use.returns_general) {
        result = std::format("double __usercall f@<{}0>(", vector);
    } else {
        const bool is_first_of_several = all && !(results & register_bit(0));
        result = std::format("__int64 __usercall f@<{}>(", is_first_of_several || !m_is_x86 ? places[0].name : "rax");
    }

    unsigned number = 0;
    for (const auto& [reg, name] : places) {
        if (use.taken & register_bit(reg))
            result += std::format("__int64 a{}@<{}>, ", ++number, name);
    }
    // The function object comes in the register that it has at a call through a value.
    if (constexpr uint8_t callee = 10; !m_is_x86 && use.taken & register_bit(callee))
        result += std::format("__int64 a{}@<X{}>, ", ++number, callee);
    for (unsigned reg = 0; reg < 8; ++reg) {
        if (use.taken & register_bit(first_vector_register + reg))
            result += std::format("double a{}@<{}{}>, ", ++number, vector, reg);
    }
    return result + (m_is_x86 ? "AOTInstancePointer inst@<r13>, JSCell *cage@<r14>)"
                              : "AOTInstancePointer inst@<X26>, JSCell *cage@<X25>, __int64 numberTag@<X27>, __int64 notCellMask@<X28>)");
}

// One result is in the first register for results. Several are in the registers for arguments, without a gap: a caller can
// leave out what it does not need.
Prototypes::Results Prototypes::count(Registers results) const
{
    if (results == register_bit(0) || results == register_bit(first_vector_register))
        return { .general = results == register_bit(0), .vector = results != register_bit(0) };
    const std::span<const Place> places = general_places(m_is_x86);
    // Nobody leaves out all of the first six to look at the seventh: then the callers do not agree.
    const Registers in_front_of_rax = register_bit(x86::rdi) | register_bit(x86::rsi) | register_bit(x86::rdx)
        | register_bit(x86::rcx) | register_bit(x86::r8) | register_bit(x86::r9);
    if (m_is_x86 && results & register_bit(x86::rax) && !(results & in_front_of_rax))
        return { 0, 0 };
    Results result { 0, 0 };
    for (size_t index = 0; index < places.size(); ++index) {
        if (results & register_bit(places[index].number))
            result.general = index + 1;
    }
    for (Registers vectors = results >> first_vector_register; vectors; vectors >>= 1)
        ++result.vector;
    return result;
}

std::string Prototypes::name_of(Results count)
{
    return count.vector ? std::format("AOTResults_{}_{}", count.general, count.vector) : std::format("AOTResults_{}", count.general);
}

std::string Prototypes::declaration_of(Registers results) const
{
    const Results count = this->count(results);
    if (count.general + count.vector < 2)
        return {};
    std::string text = std::format("struct {} {{", name_of(count));
    for (size_t index = 0; index < count.general; ++index)
        text += std::format(" __int64 {};", general_places(m_is_x86)[index].name);
    for (size_t index = 0; index < count.vector; ++index)
        text += std::format(" double {}{};", m_is_x86 ? "xmm" : "D", index);
    return text + " };";
}

// An entry that makes an array of all arguments, for a rest array or `arguments`, stores the registers of those as well that
// the closure does not count as parameters.
void Prototypes::add_values(std::string& prototype, const Use& use) const
{
    const size_t end = prototype.find("JSValue this_@<");
    if (end == prototype.npos || !(use.taken & register_bit(m_convention.count)))
        return;
    const std::string_view known = std::string_view(prototype).substr(prototype.find('('));
    const std::span<const Place> places = general_places(m_is_x86);
    const bool takes_new_target = known.starts_with("(JSValue newTarget@<");
    std::string more;
    for (size_t index = 0; index < places.size(); ++index) {
        const auto& [reg, name] = places[index];
        if (reg == m_convention.values[index] && use.taken & register_bit(reg) && !known.contains(std::format("@<{}>", name)))
            more += std::format("JSValue a{}@<{}>, ", index + 1 - takes_new_target, name);
    }
    prototype.insert(end, more);
}

std::string Prototypes::description_of(Registers results) const
{
    const Results count = this->count(results);
    if (count.general + count.vector < 2 && (count.general != 1 || results & register_bit(0)))
        return {};
    std::string text;
    for (const auto& [reg, name] : general_places(m_is_x86))
        text += results & register_bit(reg) ? std::format(", {}", name) : "";
    for (size_t index = 0; index < count.vector; ++index) {
        if (results & register_bit(first_vector_register + static_cast<unsigned>(index)))
            text += std::format(", {}{}", m_is_x86 ? "xmm" : "D", index);
    }
    text.erase(0, 2);
    // One that is returned in another register than rax is never alone (AOTScalarizedResults.cpp).
    return count.general + count.vector == 1 ? std::format("returns several values, of which only the one in {} is known", text)
                                             : "returns several values, callers read " + text;
}

// Where the code does not look at `this`, at the function object or at the number of arguments, the decompiler shows
// callers as if they passed whatever is in these registers.
void Prototypes::shorten(std::string& prototype, const Use& use) const
{
    for (const std::string_view name : { " this_@<", " *callee@<", " argc@<" }) {
        const size_t at = prototype.find(name);
        if (at == prototype.npos)
            continue;
        const size_t end = prototype.find(", ", at);
        const size_t before = prototype.find_last_of("(,", at);
        if (end == prototype.npos || before == prototype.npos)
            continue;
        if (registers_in("(" + prototype.substr(at, end - at), m_is_x86) & (use.taken | use.open))
            continue;
        const size_t start = prototype[before] == ',' ? before + 2 : before + 1;
        prototype.erase(start, end + 2 - start);
    }
}

// a1, a2 and so on become what the source calls them.
void Prototypes::name_parameters(std::string& prototype, std::span<const std::string> names)
{
    if (names.empty())
        return;
    // The last one first: the source can call the first one a2.
    for (auto index = static_cast<size_t>(std::ranges::count(prototype, '<')); index-- > 0;) {
        std::string name = std::format("a{}", index + 1);
        const size_t at = prototype.find(std::format(" {}@<", name));
        const size_t size = name.size();
        if (at == prototype.npos)
            continue;
        if (index < names.size() && !names[index].empty()) {
            name = names[index];
        } else {
            while (std::ranges::contains(names, name))
                name += '_';
        }
        prototype.replace(at + 1, size, name);
    }
}

} // namespace

CompletedPrototypes complete_prototypes(
    std::vector<CodeItem>& code, const Image& image, const Functions& functions, const SharedCode& shared)
{
    const UseOfFunctions uses(image, shared, code);
    const ResultsOfFunctions results(image, shared, code, uses);
    const Prototypes prototypes(image);
    std::unordered_map<uint32_t, uint32_t> closures;
    for (uint32_t number = 0; number < functions.closure_count(); ++number) {
        if (const std::optional<Closure> closure = functions.closure(number))
            closures.try_emplace(closure->code_start, number);
    }
    parallel_for(code.size(), [&](size_t first, size_t last, unsigned) {
        for (size_t index = first; index < last; ++index) {
            CodeItem& item = code[index];
            if (!is_of_program(item))
                continue;
            if (item.prototype.empty()) {
                item.prototype = prototypes.of_body(uses[index], results[index]);
                if (const std::string line = prototypes.description_of(results[index]); !line.empty())
                    item.comment += (item.comment.empty() ? "" : "\n") + line;
                continue;
            }
            prototypes.add_values(item.prototype, uses[index]);
            prototypes.shorten(item.prototype, uses[index]);
            if (const auto closure = closures.find(item.code_start); closure != closures.end())
                Prototypes::name_parameters(item.prototype, functions.parameter_names(closure->second));
        }
    });
    // A handler returns from the function in whose frame it runs.
    const CodeItem* function = nullptr;
    for (CodeItem& item : code) {
        if (is_of_program(item))
            function = &item;
        else if (item.kind == ItemKind::Handler && function && function->index == item.index)
            item.prototype.replace(0, item.prototype.find('('), function->prototype, 0, function->prototype.find('('));
    }
    std::set<std::string> declarations;
    for (size_t index = 0; index < code.size(); ++index) {
        if (std::string declaration = prototypes.declaration_of(results[index]); !declaration.empty())
            declarations.insert(std::move(declaration));
    }
    CompletedPrototypes result { .declarations { declarations.begin(), declarations.end() }, .warnings {} };
    if (uses.has_given_up())
        result.warnings.emplace_back("the stubs have more code to follow than those of the compiler; prototypes can lack parameters");
    return result;
}

} // namespace bunaot

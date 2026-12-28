#include "register_use.hpp"

#include "arm64.hpp"
#include "code_walk.hpp"
#include "x86.hpp"

#include <algorithm>
#include <bit>
#include <limits>
#include <map>

namespace bunaot {

namespace {

constexpr Registers bit_if_any(uint8_t reg) { return reg < 32 ? register_bit(reg) : 0; }
constexpr Registers vector_bit(uint8_t reg) { return register_bit(first_vector_register + (reg & 31)); }

// ---- x86-64 ------------------------------------------------------------------

// Instructions with an opcode of two bytes; most work on vector registers, and some on both kinds.
RegisterAccess access_of_two_bytes(const x86::Instruction& next)
{
    using x86::Instruction;
    const uint8_t code = next.opcode;
    const bool is_register = next.mod == 3;
    const Registers reg = bit_if_any(next.reg);
    const Registers rm = is_register ? bit_if_any(next.rm) : 0;
    const Registers vector_reg = vector_bit(next.reg);
    const Registers vector_rm = is_register ? vector_bit(next.rm) : 0;
    const bool is_single = next.prefixes & Instruction::repe;

    if (next.is_conditional_jump())
        return {};
    if ((code & 0xf0) == 0x40) // cmov
        return { .read = reg | rm };
    if ((code & 0xf0) == 0x90) // setcc
        return {};
    if (code >= 0xc8 && code <= 0xcf) // bswap
        return { .read = bit_if_any(next.low_register()) };
    switch (code) {
    case 0x10: case 0x12: case 0x16: case 0x28: case 0x51: case 0x52: case 0x53: case 0x5a: case 0x5b: case 0x6f: case 0x70: case 0xe6:
        return { .read = vector_rm, .written = vector_reg };
    case 0x11: case 0x13: case 0x17: case 0x29: case 0x7f: case 0xd6: case 0xe7:
        return { .read = vector_reg, .written = vector_rm };
    case 0x2a: case 0x6e: case 0xc4:
        return { .read = rm, .written = vector_reg };
    case 0x2c: case 0x2d: case 0x50: case 0xc5: case 0xd7:
        return { .read = vector_rm };
    case 0x2e: case 0x2f:
        return { .read = vector_reg | vector_rm };
    case 0x71: case 0x72: case 0x73:
        return { .read = vector_rm, .written = vector_rm };
    case 0x7e:
        return is_single ? RegisterAccess { .read = vector_rm, .written = vector_reg } : RegisterAccess { .read = vector_reg };
    case 0x57: case 0xef:
        if (vector_reg == vector_rm)
            return { .written = vector_reg };
        break;
    case 0xa3: case 0xab: case 0xaf: case 0xb3: case 0xbb: case 0xc0: case 0xc1:
        return { .read = reg | rm };
    case 0xa4: case 0xa5: case 0xac: case 0xad:
        return { .read = reg | rm | (code & 1 ? register_bit(x86::rcx) : 0) };
    case 0xb0: case 0xb1:
        return { .read = reg | rm | register_bit(x86::rax) };
    case 0xb6: case 0xb7: case 0xb8: case 0xba: case 0xbc: case 0xbd: case 0xbe: case 0xbf:
        return { .read = rm };
    case 0x05: case 0x0b: case 0x0d: case 0x18: case 0x1f: case 0x31: case 0xa2: case 0xae: case 0xc7:
        return {};
    default:
        break;
    }
    if ((code >= 0x14 && code <= 0x15) || (code >= 0x54 && code <= 0x76) || code == 0xc2 || code == 0xc6 || code >= 0xd0)
        return { .read = vector_reg | vector_rm, .written = vector_reg };
    return {};
}

RegisterAccess access_of_one_byte(const x86::Instruction& next)
{
    const uint8_t code = next.opcode;
    const Registers reg = bit_if_any(next.reg);
    const Registers rm = next.has_modrm && next.mod == 3 ? bit_if_any(next.rm) : 0;
    const Registers rax = register_bit(x86::rax);
    if (code < 0x40) {
        const unsigned operation = code >> 3;
        if ((code & 7) >= 4)
            return { .read = (code & 7) < 6 ? rax : 0 };
        // xor and sub of a register with itself
        return { .read = (operation == 6 || operation == 5) && reg == rm ? 0 : reg | rm };
    }
    if (code >= 0x50 && code <= 0x57)
        return { .read = bit_if_any(next.low_register()) };
    if (code >= 0x91 && code <= 0x97)
        return { .read = rax | bit_if_any(next.low_register()) };
    switch (code) {
    case 0x63: case 0x69: case 0x6b: case 0x80: case 0x81: case 0x83: case 0x8a: case 0x8b: case 0xc0: case 0xc1: case 0xd0: case 0xd1:
    case 0xfe: case 0xff:
        return { .read = rm };
    case 0x84: case 0x85: case 0x86: case 0x87:
        return { .read = reg | rm };
    case 0x88: case 0x89:
        return { .read = reg };
    case 0x98: case 0x99: case 0xa8: case 0xa9:
        return { .read = rax };
    case 0xa4: case 0xa5:
        return { .read = register_bit(x86::rsi) | register_bit(x86::rdi) | register_bit(x86::rcx) };
    case 0xaa: case 0xab:
        return { .read = rax | register_bit(x86::rdi) | register_bit(x86::rcx) };
    case 0xd2: case 0xd3:
        return { .read = rm | register_bit(x86::rcx) };
    case 0xf6: case 0xf7:
        return { .read = rm | (next.extension() >= 4 ? rax : 0) | (next.extension() >= 6 ? register_bit(x86::rdx) : 0) };
    default:
        return {};
    }
}

CodeStep step_of_x86(const x86::Instruction& next, uint32_t at)
{
    using Flow = CodeStep::Flow;
    using x86::Map;
    CodeStep step;
    if (next.map == Map::OneByte)
        step.access = access_of_one_byte(next);
    else if (next.map == Map::TwoByte)
        step.access = access_of_two_bytes(next);
    else if (next.map == Map::Three38 && next.opcode >= 0xf0)
        step.access.read = bit_if_any(next.reg) | (next.mod == 3 ? bit_if_any(next.rm) : 0);
    else if (next.map == Map::Three3A && next.opcode >= 0x08 && next.opcode <= 0x0b) // roundsd
        step.access = { .read = next.mod == 3 ? vector_bit(next.rm) : 0, .written = vector_bit(next.reg) };
    else // the third operand of the forms with VEX is not decoded
        step.access = { .read = vector_bit(next.reg) | (next.mod == 3 ? vector_bit(next.rm) : 0), .written = vector_bit(next.reg) };
    if (next.has_memory())
        step.access.read |= bit_if_any(next.base) | bit_if_any(next.index);
    const walk::Step general = walk::from_x86(next, at);
    step.access.written |= general.written;
    if (general.action == walk::Action::Constant) {
        step.constant_in = general.to;
        step.constant = general.value;
    }
    step.next = at + next.length;
    if (next.is_call() || next.is_jump() || next.is_conditional_jump()) {
        step.flow = next.is_call() ? Flow::Calls : next.is_jump() ? Flow::Jumps : Flow::Branches;
        step.target = static_cast<uint32_t>(next.target(at));
        if (next.is_conditional_jump())
            step.condition = next.opcode & 15;
    } else if (next.is_indirect_call() || next.is_indirect_jump())
        step.flow = next.is_indirect_call() ? Flow::CallsAway : Flow::JumpsAway;
    else if (next.ends_flow())
        step.flow = next.is_return() ? Flow::Returns : Flow::Stops;
    return step;
}

// ---- ARM64 -------------------------------------------------------------------

// The decoder leaves out what happens to vector registers.
RegisterAccess access_of_vectors(uint32_t word)
{
    using arm64::detail::bits;
    const uint8_t rd = bits(word, 0, 5);
    const uint8_t rn = bits(word, 5, 5);
    const uint8_t rm = bits(word, 16, 5);
    if ((word & 0x5f000000) == 0x1f000000) // fmadd and others
        return { .read = vector_bit(rn) | vector_bit(rm) | vector_bit(static_cast<uint8_t>(bits(word, 10, 5))), .written = vector_bit(rd) };
    if ((word & 0x0f2e0c00) == 0x0e200800) // cnt, addv
        return { .read = vector_bit(rn), .written = vector_bit(rd) };
    if ((word & 0x9ff80400) == 0x0f000400) // movi: a constant, such as 0.0
        return { .written = vector_bit(rd) };
    if ((word & 0x5f200000) != 0x1e200000) // vectors: the few that occur have two sources at most
        return { .read = vector_bit(rn) | (bits(word, 21, 1) ? vector_bit(rm) : 0), .written = vector_bit(rd) };
    if (!bits(word, 10, 6)) { // between a general and a vector register
        const unsigned operation = bits(word, 16, 3);
        if (operation == 2 || operation == 3 || operation == 7)
            return { .read = rn == arm64::sp_or_zero ? 0 : bit_if_any(rn), .written = vector_bit(rd) };
        return { .read = vector_bit(rn) };
    }
    if (bits(word, 10, 5) == 0x10) // one source
        return { .read = vector_bit(rn), .written = vector_bit(rd) };
    if (bits(word, 10, 3) == 4) // a constant
        return { .written = vector_bit(rd) };
    if (bits(word, 10, 4) == 8) // fcmp, also with 0.0
        return { .read = vector_bit(rn) | (bits(word, 3, 1) ? 0 : vector_bit(rm)) };
    const bool is_comparison = bits(word, 10, 2) == 1; // fccmp
    return { .read = vector_bit(rn) | vector_bit(rm), .written = is_comparison ? 0 : vector_bit(rd) };
}

CodeStep step_of_arm64(uint32_t word, uint32_t at)
{
    using arm64::Operation;
    using arm64::detail::bits;
    using Flow = CodeStep::Flow;
    const arm64::Instruction next = arm64::decode(word);
    // Register 31 is the zero register or that of the stack: code is given nothing in either.
    auto general = [](uint8_t reg) { return reg == arm64::sp_or_zero ? 0 : bit_if_any(reg); };
    CodeStep step;
    step.next = at + 4;
    Registers& read = step.access.read;
    read = general(next.first) | general(next.index);
    step.access.written = next.written;
    if (!next.is_vector)
        read |= next.is_pair ? 0 : general(next.second) | general(next.third);
    if (next.operation == Operation::MoveKeep)
        read |= general(next.destination);
    if (next.operation == Operation::MoveConstant) {
        step.constant_in = next.destination;
        step.constant = next.immediate;
    }
    const bool is_vector_code = (word >> 25 & 7) == 7;
    if (is_vector_code) {
        const RegisterAccess vectors = access_of_vectors(word);
        read |= vectors.read;
        step.access.written |= vectors.written;
    } else if (next.has_memory() || next.operation == Operation::LoadLiteral) {
        const bool is_store = next.operation == Operation::Store;
        const auto first = static_cast<uint8_t>(bits(word, 0, 5));
        const auto second = static_cast<uint8_t>(bits(word, 10, 5));
        const Registers data = next.is_vector ? vector_bit(first) | (next.is_pair ? vector_bit(second) : 0)
                                              : general(first) | (next.is_pair ? general(second) : 0);
        if (is_store)
            read |= data;
        else if (next.is_vector)
            step.access.written |= data;
    }
    switch (next.operation) {
    case Operation::Jump:
    case Operation::Call:
    case Operation::ConditionalJump:
        step.flow = next.operation == Operation::Jump ? Flow::Jumps : next.operation == Operation::Call ? Flow::Calls : Flow::Branches;
        step.target = static_cast<uint32_t>(next.target(at));
        if ((word & 0xff000010) == 0x54000000 && bits(word, 0, 4) < 14)
            step.condition = static_cast<uint8_t>(bits(word, 0, 4));
        break;
    case Operation::JumpToRegister: step.flow = Flow::JumpsAway; break;
    case Operation::CallRegister: step.flow = Flow::CallsAway; break;
    case Operation::Return: step.flow = Flow::Returns; break;
    case Operation::Trap: step.flow = Flow::Stops; break;
    default: break;
    }
    return step;
}

} // namespace

static std::optional<CodeStep> decode_step(const Image& image, uint32_t at)
{
    const std::span<const uint8_t> code = image.code();
    if (at >= code.size())
        return std::nullopt;
    if (!image.is_x86())
        return at + 4 <= code.size() ? std::optional(step_of_arm64(load_from<uint32_t>(code, at), at)) : std::nullopt;
    x86::Instruction next;
    return x86::decode(code.subspan(at), next) ? std::optional(step_of_x86(next, at)) : std::nullopt;
}

std::optional<CodeStep> code_step_at(const Image& image, uint32_t at)
{
    std::optional<CodeStep> step = decode_step(image, at);
    // A jump to another one that asks for the same condition knows where that goes. Otherwise registers would seem to be
    // read that only the way between the two has written to.
    for (unsigned most = 8; most && step && step->condition != no_condition; --most) {
        const std::optional<CodeStep> next = decode_step(image, step->target);
        if (!next || next->condition == no_condition || (next->condition ^ step->condition) > 1)
            break;
        step->target = next->condition == step->condition ? next->target : next->next;
    }
    return step;
}

const RegisterConvention& register_convention(const Image& image)
{
    using namespace x86;
    constexpr Registers low_vectors = Registers { 0xff } << first_vector_register;
    static constexpr RegisterConvention for_x86 {
        .volatiles = register_bit(rax) | register_bit(rcx) | register_bit(rdx) | register_bit(rsi) | register_bit(rdi) | 0xf00
            | Registers { 0xffff } << first_vector_register,
        .general_arguments = register_bit(rdi) | register_bit(rsi) | register_bit(rdx) | register_bit(rcx) | register_bit(r8)
            | register_bit(r9) | register_bit(rax) | register_bit(r10),
        .vector_arguments = low_vectors,
        .stack = rsp,
        .frame = rbp,
        .count = r10,
        .values { rdi, rsi, rdx, rcx, no_general_register, no_general_register, no_general_register, no_general_register },
    };
    static constexpr RegisterConvention for_arm64 {
        .volatiles = 0x3ffff | Registers { 0xffff00ff } << first_vector_register,
        .general_arguments = 0x7ff, // x8 to x10 have what rax, r10 and r8 have there
        .vector_arguments = low_vectors,
        .stack = walk::arm64_sp,
        .frame = arm64::fp,
        .count = arm64::x9,
        .values { 0, 1, 2, 3, 4, 5, 6, 7 },
    };
    return image.is_x86() ? for_x86 : for_arm64;
}

Registers RegisterConvention::all_values() const
{
    Registers result = 0;
    for (const uint8_t reg : values)
        result |= bit_if_any(reg);
    return result;
}

Registers RegisterConvention::without_unused(Registers taken, int64_t arguments) const
{
    const Registers needed = all_values() | register_bit(count);
    if ((taken & needed) != needed || arguments < 0)
        return taken;
    for (size_t index = static_cast<size_t>(arguments); index < values.size(); ++index)
        taken &= ~bit_if_any(values[index]);
    return taken;
}

// ---- Stubs -------------------------------------------------------------------

struct StubUses::Value {
    Registers entries { 0 };  // registers whose value at the call this can be
    bool is_other { false };  // it can be something else
    bool is_stack { false };  // it is a place on the stack:
    int32_t place { 0 };      // the distance from the stack pointer of the caller

    bool operator==(const Value&) const = default;
};

struct StubUses::State {
    std::array<Value, 64> registers {};
    std::map<int32_t, Value> slots {}; // of the stack
    int64_t count { -1 };              // of arguments, for the next call through a value; -1 if it is not known

    bool operator==(const State&) const = default;
};

StubUses::StubUses(const Image& image)
    : m_image(image)
    , m_convention(register_convention(image))
    , m_careful { .changed = m_convention.volatiles, .returns = true }
{
}

// Adds what is known on another way to the same place. Returns whether that is anything new.
bool StubUses::unite(State& state, const State& other)
{
    bool has_changed = false;
    auto unite_values = [&](Value& value, const Value& more) {
        if (value == more)
            return;
        const Value both { .entries = value.entries | more.entries,
            .is_other = value.is_other || more.is_other || value.is_stack || more.is_stack };
        has_changed |= both != value;
        value = both;
    };
    for (size_t number = 0; number < state.registers.size(); ++number)
        unite_values(state.registers[number], other.registers[number]);
    if (state.count != other.count && state.count >= 0) {
        state.count = -1;
        has_changed = true;
    }
    constexpr Value unknown { .is_other = true };
    for (auto& [place, value] : state.slots) {
        const auto found = other.slots.find(place);
        unite_values(value, found != other.slots.end() ? found->second : unknown);
    }
    for (const auto& [place, value] : other.slots) {
        if (!state.slots.contains(place)) {
            state.slots.emplace(place, value).first->second.is_other = true;
            has_changed = true;
        }
    }
    return has_changed;
}

// Whether the stack is as it was at the call. Then a jump is as good as a call with a return behind it.
bool StubUses::is_at_return(const State& state) const
{
    return state.registers[m_convention.stack] == Value { .is_stack = true };
}

const StubUse* StubUses::known_at(uint32_t start, unsigned depth)
{
    constexpr unsigned deepest = 64;
    if (const auto known = m_known.find(start); known != m_known.end())
        return known->second.is_final ? &known->second.use : nullptr;
    if (depth >= deepest)
        return nullptr;
    Known& known = m_known[start];
    if (StubUse result; walk(start, depth, result))
        known.use = result;
    else
        known.use = m_careful;
    known.is_final = true;
    return &known.use;
}

// Follows all ways through the code. Returns false if there is too much of it.
bool StubUses::walk(uint32_t start, unsigned depth, StubUse& result)
{
    // What is known at the targets of jumps. Stubs share their ends and come there with more or less on the stack, which is
    // no reason to lose track of it.
    using Place = std::pair<uint32_t, int32_t>;
    std::map<Place, State> states;
    auto place_of = [&](uint32_t at, const State& state) {
        const Value& stack = state.registers[m_convention.stack];
        return Place { at, stack.is_stack ? stack.place : std::numeric_limits<int32_t>::max() };
    };
    State first;
    for (unsigned number = 0; number < first.registers.size(); ++number)
        first.registers[number].entries = register_bit(number);
    first.registers[m_convention.stack] = { .is_stack = true };
    std::vector<Place> ways { place_of(start, first) };
    states.emplace(ways.front(), std::move(first));
    constexpr size_t most_steps = 1 << 15;
    size_t steps = 0;
    Registers written = 0;
    // Whether a vector register is really read is only certain when all ways to that place are known: see take_registers().
    // The second time finds those that go on into the target of a jump, and the third time counts.
    for (unsigned rounds = 3; rounds; --rounds) {
        while (!ways.empty()) {
            State state = states.at(ways.back());
            uint32_t at = ways.back().first;
            ways.pop_back();
            for (bool is_first = true;; is_first = false) {
                if (auto label = is_first ? states.end() : states.find(place_of(at, state)); label != states.end()) {
                    if (!unite(label->second, state))
                        break;
                    state = label->second;
                }
                const std::optional<CodeStep> step = code_step_at(m_image, at);
                if (!step)
                    break;
                const bool goes_on = step->flow == CodeStep::Flow::GoesOn;
                m_work += goes_on ? 16 : state.registers.size() + 4 * state.slots.size(); // which are in nodes of a map
                if (++steps > most_steps || m_work > most_work)
                    return false;
                const StubUse* known = step->flow == CodeStep::Flow::Calls ? known_at(step->target, depth + 1) : nullptr;
                const StubUse& callee = known ? *known : m_careful;
                const bool is_call = step->flow == CodeStep::Flow::Calls || step->flow == CodeStep::Flow::CallsAway;
                written |= step->access.written | (is_call ? callee.changed : 0);
                if (!follow(*step, at, callee, state, result))
                    break;
                const bool is_jump = step->flow == CodeStep::Flow::Jumps;
                if (is_jump || step->flow == CodeStep::Flow::Branches) {
                    // Most ends are shared by many stubs. One that is not final is on the way from there to here.
                    if (const StubUse* rest = is_at_return(state) ? known_at(step->target, depth + 1) : nullptr) {
                        State there = state;
                        call(*rest, there, result);
                        if (rest->returns)
                            finish(there, result);
                    } else {
                        auto [label, is_new_label] = states.try_emplace(place_of(step->target, state), state);
                        if (is_new_label || unite(label->second, state))
                            ways.push_back(label->first);
                    }
                }
                if (is_jump)
                    break;
                at = step->next;
            }
        }
        constexpr Registers vectors = ~(register_bit(first_vector_register) - 1);
        if (rounds == 1 || !(result.taken & written & vectors))
            break;
        result.taken &= ~vectors;
        for (const auto& [place, state] : states)
            ways.push_back(place);
    }
    return true;
}

void StubUses::take_registers(const State& state, Registers registers, StubUse& use)
{
    for (; registers; registers &= registers - 1) {
        const auto number = static_cast<unsigned>(std::countr_zero(registers));
        const Value& value = state.registers[number];
        // Where the stub has put a number there on one way, the other ones come with something that is none and leave before
        // they calculate with it: stub_FilterArray_ElementEquals.
        if (number < first_vector_register || !value.is_other)
            use.taken |= value.entries;
    }
}

void StubUses::forget(State& state, Registers registers)
{
    for (; registers; registers &= registers - 1)
        state.registers[static_cast<unsigned>(std::countr_zero(registers))] = { .is_other = true };
}

void StubUses::call(const StubUse& callee, State& state, StubUse& use) const
{
    const Registers taken = m_convention.without_unused(callee.taken, state.count);
    take_registers(state, taken, use);
    for (size_t number = 0; number < use.given.size(); ++number) {
        for (Registers rest = callee.given[number] & (taken | ~callee.taken); rest; rest &= rest - 1)
            use.given[number] |= state.registers[static_cast<unsigned>(std::countr_zero(rest))].entries;
    }
    forget(state, callee.changed);
    if (callee.changed & register_bit(m_convention.count))
        state.count = -1;
}

void StubUses::finish(const State& state, StubUse& use) const
{
    // Without the address that it was called from, this is not the return of the stub.
    if (!is_at_return(state))
        return;
    for (unsigned number = 0; number < state.registers.size(); ++number) {
        if (number != m_convention.stack && state.registers[number] != Value { .entries = register_bit(number) })
            use.changed |= register_bit(number);
    }
    use.returns = true;
}

// Moves what a stub was given through registers and stack, and notes what of it is used.
void StubUses::follow_values(const CodeStep& code, uint32_t at, State& state, StubUse& use) const
{
    using walk::Action;
    constexpr Value unknown { .is_other = true };
    std::array<walk::Step, 3> steps;
    unsigned count = 1;
    if (m_image.is_x86()) {
        x86::Instruction next;
        x86::decode(m_image.code().subspan(at), next);
        steps[0] = walk::from_x86(next, at);
    } else {
        const uint32_t word = load_from<uint32_t>(m_image.code(), at);
        const unsigned rd = arm64::detail::bits(word, 0, 5);
        const unsigned rn = arm64::detail::bits(word, 5, 5);
        // fmov: some stubs save a vector register in a general one instead of on the stack.
        if ((word & 0xfffffc00) == 0x9e660000 && rd != arm64::sp_or_zero) {
            state.registers[rd] = state.registers[first_vector_register + rn];
            return;
        }
        if ((word & 0xfffffc00) == 0x9e670000 && rn != arm64::sp_or_zero) {
            state.registers[first_vector_register + rd] = state.registers[rn];
            return;
        }
        count = walk::from_arm64(word, at, m_image.place_of_code(at) & 0xfff, steps);
    }

    // The vector register that a step loads or stores, of the two in a pair for ARM64. Saved ones come back like others.
    const Registers vectors_read = code.access.read >> first_vector_register;
    const Registers vectors_written = code.access.written >> first_vector_register;
    auto vector = [&](unsigned index) -> Value& {
        const unsigned number = m_image.is_x86()
            ? static_cast<unsigned>(std::countr_zero(vectors_read | vectors_written))
            : arm64::detail::bits(load_from<uint32_t>(m_image.code(), at), index ? 10 : 0, 5);
        return state.registers[first_vector_register + number];
    };
    for (unsigned index = 0; index < count; ++index) {
        const walk::Step& step = steps[index];
        Value& stack = state.registers[m_convention.stack];
        std::optional<int32_t> slot;
        if (step.memory.base < 32 && step.memory.index == walk::no_register) {
            if (const Value& base = state.registers[step.memory.base]; base.is_stack)
                slot = moved(base.place, step.memory.displacement);
        }
        auto in_slot = [&] {
            const auto found = slot ? state.slots.find(*slot) : state.slots.end();
            return found != state.slots.end() ? found->second : unknown;
        };
        auto do_other = [&] {
            use.taken |= in_slot().entries;
            take_registers(state, code.access.read, use);
            // Not all that the instruction writes: it can also move the stack pointer, which is a step of its own.
            forget(state, step.written | (code.access.written >> first_vector_register << first_vector_register));
        };
        switch (step.action) {
        case Action::Push:
            if (step.from >= 32)
                take_registers(state, code.access.read, use);
            stack.place = moved(stack.place, -8);
            state.slots[stack.place] = step.from < 32 ? state.registers[step.from] : unknown;
            break;
        case Action::Pop:
            if (step.from < 32) // leave
                stack = state.registers[step.from];
            slot = stack.place;
            stack.place = moved(stack.place, 8);
            state.registers[step.to & 31] = in_slot();
            break;
        case Action::Move:
            if (step.width == 8)
                state.registers[step.to & 31] = state.registers[step.from & 31];
            else
                do_other();
            break;
        case Action::Exchange:
            std::swap(state.registers[step.to & 31], state.registers[step.from & 31]);
            break;
        case Action::Address:
            if (slot)
                state.registers[step.to & 31] = { .is_stack = true, .place = *slot };
            else
                do_other();
            break;
        case Action::And: // `and rsp, -10h` for a call: what comes below is in the same order wherever that is
            if (step.to == m_convention.stack && stack.is_stack)
                stack.place &= static_cast<int32_t>(step.value);
            else
                do_other();
            break;
        case Action::Store:
            if (slot && vectors_read)
                state.slots[*slot] = vector(index);
            else if (slot && step.from < 32 && step.width == 8)
                state.slots[*slot] = state.registers[step.from];
            else {
                do_other();
                if (slot)
                    state.slots.erase(*slot);
            }
            break;
        case Action::StoreConstant:
            if (slot)
                state.slots[*slot] = unknown;
            else
                do_other();
            break;
        case Action::Load:
            if (slot && step.width == 8)
                state.registers[step.to & 31] = in_slot();
            else
                do_other();
            break;
        case Action::Call:
        case Action::CallAway:
        case Action::JumpAway:
        case Action::Return:
        case Action::Trap:
        case Action::Jump:
            break;
        default:
            if (slot && vectors_written && !vectors_read)
                vector(index) = in_slot();
            else
                do_other();
            break;
        }
    }
}

// Returns false where nothing goes on behind the instruction.
bool StubUses::follow(const CodeStep& code, uint32_t at, const StubUse& callee, State& state, StubUse& use) const
{
    using Flow = CodeStep::Flow;
    // What a stub puts in place for a function of the runtime was given to it.
    auto call_runtime = [&] {
        take_registers(state, code.access.read, use);
        for (unsigned number = 0; number < use.given.size(); ++number) {
            if (m_convention.general_arguments >> number & 1) {
                use.given[number] |= state.registers[number].entries;
                use.taken |= state.registers[number].entries & ~register_bit(number);
            }
        }
        forget(state, m_convention.volatiles);
    };

    follow_values(code, at, state, use);
    if (code.access.written & register_bit(m_convention.count))
        state.count = code.constant_in == m_convention.count ? code.constant : -1;
    // With a stack from elsewhere the code goes on in the handler of an exception, not for its caller.
    if (!state.registers[m_convention.stack].is_stack && !state.registers[m_convention.frame].is_stack)
        return false;
    constexpr size_t most_slots = 256;
    if (state.slots.size() > most_slots)
        state.slots.clear();

    switch (code.flow) {
    case Flow::Calls:
        call(callee, state, use);
        return callee.returns;
    case Flow::CallsAway:
        call_runtime();
        return true;
    case Flow::JumpsAway:
        call_runtime();
        finish(state, use);
        return false;
    case Flow::Returns:
        finish(state, use);
        return false;
    case Flow::Stops:
        return false;
    default:
        return true;
    }
}

} // namespace bunaot

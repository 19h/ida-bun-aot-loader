#include "class_places.hpp"

#include "arm64.hpp"
#include "engine.hpp"
#include "objects.hpp"
#include "register_use.hpp"
#include "x86.hpp"

#include <algorithm>
#include <bit>
#include <functional>
#include <optional>
#include <tuple>
#include <unordered_set>

namespace bunaot {

namespace {

// No table says where the program keeps a class. Code makes one with operationAOTNewClass, whose first argument names
// the layout by its request, and stores the result. This follows that value through one function at a time.
// Constructors of errors do `this.name = "NotFound"`, which is a constant that goes to a stub with a key. One that throws
// an error does the same with the object of another class, so the name only counts for the object that is returned.
class ClassWalk {
public:
    struct Put {
        uint32_t target; // code offset of the stub that gets the class and a key
        uint32_t key;
        uint32_t index;
    };

    ClassWalk(const Image& image, const InstanceLayout& instance, std::vector<uint32_t> stubs,
        std::function<const Class*(uint32_t)> find_class)
        : m_image(image)
        , m_stubs(std::move(stubs))
        , m_find_class(std::move(find_class))
        , m_requests(image.table("requests"))
        , m_key_cells(image.table("keyCellIdentifiers"))
        , m_statics(instance.part(Area::Statics).start)
        , m_size_of_statics(instance.size_of_statics)
        , m_place_of_string_cells(instance.part(Area::StringCells).start)
        , m_place_of_key_cells(instance.field("runtime.constants.keyCells"))
        , m_stub_uses(image)
    {
    }

    bool calls_new_class(uint64_t target) const { return std::ranges::find(m_stubs, target) != m_stubs.end(); }

    // Results of calls are only followed in constructors: other functions can be very long.
    void walk(std::span<const uint8_t> code, uint32_t start, bool is_constructor)
    {
        m_is_constructor = is_constructor;
        // Values at a label are those that all ways to it agree on. The ways from behind it are only known the next
        // time, so go through the function again with what they had. That holds if it comes out once more, and maybe more
        // with it: code that is seldom reached is at the end of a function, and each round knows more of it.
        constexpr unsigned most_rounds = 12;
        m_from_behind.clear();
        m_joined.clear();
        name_of_objects.reset();
        std::optional<Findings> found;
        for (unsigned round = 0; round < most_rounds; ++round) {
            m_from_ahead.clear();
            m_next_from_behind.clear();
            m_remembered = 0;
            m_found = {};
            m_state = {};
            m_is_reached = true;
            m_has_table = false;
            if (m_image.is_x86())
                walk_x86(code, start);
            else
                walk_arm64(code, start);
            // A table of jumps can lead to places that look as if only the code in front of them came there.
            if (m_has_table)
                return;
            if (is_confirmed())
                found = std::move(m_found);
            if (m_next_from_behind == m_from_behind)
                break;
            m_from_behind = std::move(m_next_from_behind);
        }
        if (found)
            take(*found);
    }

    enum class PutValue : uint8_t { Argument, Any };
    // Whether a stub stores its second operand in a property of the first one, by a way without calls. Those that get
    // the class for another reason do not. Some fetch a value from a place that they know themselves.
    bool is_put(uint32_t target, PutValue = PutValue::Argument);

    std::map<uint32_t, uint32_t> class_of_slot {}; // `none` for a slot that several classes get
    std::vector<Put> puts {};
    size_t made { 0 };
    size_t failures { 0 }; // calls with an argument that is no request for a class
    // The constant that the last function puts under the key `name` of what it returns. Behind what it has from the
    // constructor of its base, which can be compiled into it, comes its own.
    std::optional<std::string> name_of_objects {};

private:
    // A result by the address of its call or by a number below 0 for one of several, the constants by their rows.
    enum class Kind : uint8_t { Unknown, Number, Class, Address, Result, StringConstant, KeyConstant };
    struct Value {
        Kind kind;
        int64_t number;

        bool operator==(const Value&) const = default;
    };
    static constexpr Value unknown { Kind::Unknown, 0 };

    // Bounds for damaged images, of values that are looked at (ten times what an image with 3,500 classes needs) and
    // of those that are remembered for the labels of one function.
    static constexpr size_t most_work = 1 << 25;
    static constexpr size_t most_remembered = 1 << 21;

    // What is known, by register or by place on the stack: in front of that the number of the base register.
    using State = std::map<int64_t, Value>;
    static int64_t place_on_stack(unsigned base, int64_t offset)
    {
        return (int64_t { base } + 1) * (int64_t { 1 } << 40) + offset;
    }

    struct Findings {
        std::vector<std::pair<uint32_t, uint32_t>> slots {};
        std::vector<Put> puts {};
        size_t made { 0 };
        size_t failures { 0 };
        std::vector<std::pair<int64_t, std::string>> names_of_objects {}; // by the calls that made them
        std::vector<int64_t> returned {};
    };

    // A stub that makes the cell of a constant string in the register that has the number.
    struct ConstantStub {
        Kind kind; // Unknown for all other stubs
        uint8_t reg;
    };
    ConstantStub constant_stub(uint32_t target);
    std::optional<std::string> text_of(const Value&) const;
    bool is_name_key(uint32_t key) const
    {
        return key && key < m_image.header().end_of_identifiers && m_image.key(key) == "name";
    }

    Value get(int64_t place) const
    {
        auto found = m_state.find(place);
        return found != m_state.end() ? found->second : unknown;
    }
    void set(int64_t place, const Value& value = unknown)
    {
        if (value.kind == Kind::Unknown)
            m_state.erase(place);
        else
            m_state[place] = value;
    }
    void forget_registers(uint32_t kept)
    {
        std::erase_if(m_state, [&](const auto& entry) { return entry.first < 32 && !(kept >> entry.first & 1); });
    }
    void forget_stack(unsigned base, int64_t first = -(int64_t { 1 } << 32), int64_t last = int64_t { 1 } << 32)
    {
        m_state.erase(m_state.lower_bound(place_on_stack(base, first)), m_state.lower_bound(place_on_stack(base, last)));
    }

    void unite(std::map<uint64_t, State>& states, uint64_t label, const State& state)
    {
        auto [known, is_new] = states.try_emplace(label, state);
        if (!is_new)
            keep_common(known->second, state, label);
    }
    void keep_common(State& state, const State& other, uint64_t label)
    {
        std::erase_if(state, [&](auto& entry) {
            auto found = other.find(entry.first);
            if (found == other.end())
                return true;
            // The object of a constructor comes from that of its base, which can be compiled into it, or from a call of it.
            if (entry.second != found->second && entry.second.kind == Kind::Result && found->second.kind == Kind::Result) {
                const std::tuple sources { label, entry.second.number, found->second.number };
                entry.second.number = m_joined.try_emplace(sources, -1 - static_cast<int64_t>(m_joined.size())).first->second;
                return false;
            }
            return found->second != entry.second;
        });
    }
    bool is_confirmed() const
    {
        return std::ranges::equal(m_from_behind, m_next_from_behind, [](const auto& assumed, const auto& known) {
            return assumed.first == known.first && std::ranges::all_of(assumed.second, [&](const auto& entry) {
                auto same = known.second.find(entry.first);
                return same != known.second.end() && same->second == entry.second;
            });
        });
    }
    void take(const Findings& found)
    {
        for (const auto& [slot, index] : found.slots) {
            auto [known, is_new] = class_of_slot.try_emplace(slot, index);
            if (known->second != index)
                known->second = none;
        }
        puts.insert(puts.end(), found.puts.begin(), found.puts.end());
        made += found.made;
        failures += found.failures;
        for (const auto& [object, name] : found.names_of_objects) {
            if (std::ranges::contains(found.returned, object))
                name_of_objects = name;
        }
    }
    void count_work()
    {
        m_work += m_state.size();
        if (m_work > most_work)
            fail("code that makes classes takes too long to follow");
    }
    void jump(uint64_t at, uint64_t target)
    {
        if (!m_is_reached)
            return;
        count_work();
        m_remembered += m_state.size();
        if (m_remembered > most_remembered)
            fail("a function that makes classes has too many labels");
        unite(target > at ? m_from_ahead : m_next_from_behind, target, m_state);
    }
    void arrive(uint64_t at, bool is_padding)
    {
        const bool was_reached = m_is_reached;
        for (std::map<uint64_t, State>* states : { &m_from_ahead, &m_from_behind }) {
            auto way = states->find(at);
            if (way == states->end())
                continue;
            if (m_is_reached)
                keep_common(m_state, way->second, at);
            else
                m_state = way->second;
            m_is_reached = true;
        }
        if (!was_reached && !m_is_reached) {
            // A handler of exceptions, or a label that jumps further down go to: nothing is known.
            m_state.clear();
            m_is_reached = !is_padding;
        }
    }

    Value load(int64_t displacement) const
    {
        if (displacement < m_statics || displacement - m_statics >= m_size_of_statics)
            return unknown;
        auto known = class_of_slot.find(static_cast<uint32_t>(displacement - m_statics));
        return known != class_of_slot.end() && known->second != none ? Value { Kind::Class, known->second } : unknown;
    }
    void store(int64_t displacement, const Value& value)
    {
        const int64_t slot = displacement - m_statics;
        if (value.kind == Kind::Class && slot >= 0 && slot <= m_size_of_statics - 8)
            m_found.slots.emplace_back(static_cast<uint32_t>(slot), static_cast<uint32_t>(value.number));
    }

    // Of the call of a stub or a function. `kept` are the registers that functions leave alone. The register of the result
    // also has the object whose property a stub changes, while `argument` has the value.
    void call(uint64_t at, uint64_t target, unsigned argument, unsigned name, unsigned result, uint32_t kept)
    {
        count_work();
        const bool is_stub = target < m_image.header().shared_code_size;
        const Value first = get(argument);
        const Value object = get(result);
        const uint32_t key = get(name).kind == Kind::Number ? static_cast<uint32_t>(get(name).number) : none;
        const ConstantStub constant = is_stub ? constant_stub(static_cast<uint32_t>(target)) : ConstantStub { Kind::Unknown, 0 };
        const Value number = get(constant.reg);
        // Many stubs keep more than functions do, even the register of the result. Those that store a property keep its
        // object (ClobbersOnlyScratch in stubs/AOTStubsPropertyFamilies.def), but can go on through a table of handlers.
        if (is_stub)
            kept = ~static_cast<uint32_t>(m_stub_uses.of(static_cast<uint32_t>(target)).changed);
        if (is_stub && key != none && object.kind == Kind::Result && is_put(static_cast<uint32_t>(target), PutValue::Any))
            kept |= 1u << result;
        forget_registers(kept);
        if (!(kept >> result & 1))
            set(result, result_of_call(at));
        if (constant.kind != Kind::Unknown) {
            if (number.kind == Kind::Number)
                set(constant.reg, { constant.kind, number.number });
        } else if (calls_new_class(target)) {
            ++m_found.made;
            if (first.kind != Kind::Number)
                return;
            const uint64_t row = static_cast<uint64_t>(first.number) / 4;
            const bool is_row = first.number % 4 == 0 && row < m_requests.count;
            const uint32_t index = is_row ? m_image.load<uint32_t>(m_image.element(m_requests, row, 4)) : none;
            if (index != none && m_find_class(index))
                set(result, { Kind::Class, index });
            else
                ++m_found.failures;
        } else if (is_stub && key != none) {
            if (first.kind == Kind::Class)
                m_found.puts.push_back({ static_cast<uint32_t>(target), key, static_cast<uint32_t>(first.number) });
            else if (object.kind == Kind::Result && is_name_key(key) && is_put(static_cast<uint32_t>(target))) {
                if (std::optional<std::string> text = text_of(first))
                    m_found.names_of_objects.emplace_back(object.number, std::move(*text));
            }
            // What defines a static field returns the class.
            const Class* changed = object.kind == Kind::Class ? m_find_class(static_cast<uint32_t>(object.number)) : nullptr;
            if (changed && std::ranges::contains(changed->static_fields, key, &Field::key))
                set(result, object);
        }
    }

    Value result_of_call(uint64_t at) const { return m_is_constructor ? Value { Kind::Result, static_cast<int64_t>(at) } : unknown; }
    void call_away(uint64_t at, unsigned result, uint32_t kept)
    {
        forget_registers(kept);
        set(result, result_of_call(at));
    }
    void leave(unsigned result)
    {
        if (const Value value = get(result); m_is_reached && value.kind == Kind::Result)
            m_found.returned.push_back(value.number);
        m_is_reached = false;
    }

    void walk_x86(std::span<const uint8_t> code, uint32_t start);
    void walk_arm64(std::span<const uint8_t> code, uint32_t start);

    const Image& m_image;
    const std::vector<uint32_t> m_stubs;
    const std::function<const Class*(uint32_t)> m_find_class;
    const Table m_requests;
    const Table m_key_cells;
    const int64_t m_statics;
    const int64_t m_size_of_statics;
    const int64_t m_place_of_string_cells;
    const std::optional<int32_t> m_place_of_key_cells;

    State m_state;
    size_t m_work { 0 };
    size_t m_remembered { 0 };
    bool m_is_reached { true };
    bool m_has_table { false };
    bool m_is_constructor { false };
    std::map<uint64_t, State> m_from_ahead;  // by label, from jumps in front of it
    std::map<uint64_t, State> m_from_behind; // from jumps behind it, of the last round
    std::map<uint64_t, State> m_next_from_behind;
    std::map<std::tuple<uint64_t, int64_t, int64_t>, int64_t> m_joined; // results, by label and the two that meet there
    Findings m_found;
    std::map<std::pair<uint32_t, PutValue>, bool> m_puts; // answers of is_put()
    std::map<uint32_t, ConstantStub> m_constant_stubs;
    StubUses m_stub_uses;
};

// It starts with a look into the table of the cells: strings in the instance itself, property keys behind a reference.
ClassWalk::ConstantStub ClassWalk::constant_stub(uint32_t target)
{
    auto [answer, is_new] = m_constant_stubs.try_emplace(target, ConstantStub { Kind::Unknown, 0 });
    if (!is_new)
        return answer->second;
    const std::span<const uint8_t> code = m_image.code().subspan(target);
    if (m_image.is_x86()) {
        auto is_load = [](const x86::Instruction& next) { return next.is(0x8b) && next.has_memory(); };
        auto is_look_into = [&](const x86::Instruction& next, uint8_t base, int64_t displacement) {
            return is_load(next) && !next.is_wide && next.base == base && next.index != x86::no_register && next.scale == 4
                && next.displacement == displacement;
        };
        x86::Instruction first;
        x86::Instruction second;
        if (!x86::decode(code, first))
            return answer->second;
        if (is_look_into(first, x86::r13, m_place_of_string_cells))
            answer->second = { Kind::StringConstant, first.index };
        else if (m_place_of_key_cells && is_load(first) && first.is_wide && first.base == x86::r13 && first.index == x86::no_register
            && first.displacement == *m_place_of_key_cells && x86::decode(code.subspan(first.length), second)
            && is_look_into(second, first.reg, 0))
            answer->second = { Kind::KeyConstant, second.index };
    } else if (code.size() >= 8) {
        using arm64::Operation;
        const arm64::Instruction first = arm64::decode(load_from<uint32_t>(code, 0));
        const arm64::Instruction second = arm64::decode(load_from<uint32_t>(code, 4));
        const bool is_look = second.operation == Operation::Load && second.size == 4 && !second.is_pair && !second.is_vector
            && second.index != arm64::no_register && second.first == first.destination;
        if (is_look && first.operation == Operation::AddImmediate && first.first == arm64::x26 && first.immediate == m_place_of_string_cells)
            answer->second = { Kind::StringConstant, second.index };
        else if (is_look && m_place_of_key_cells && first.operation == Operation::Load && first.size == 8 && first.first == arm64::x26
            && first.index == arm64::no_register && first.immediate == *m_place_of_key_cells)
            answer->second = { Kind::KeyConstant, second.index };
    }
    return answer->second;
}

std::optional<std::string> ClassWalk::text_of(const Value& value) const
{
    const Header& header = m_image.header();
    const auto row = static_cast<uint64_t>(value.number);
    try {
        if (value.kind == Kind::KeyConstant && row < m_key_cells.count)
            return m_image.string(m_image.load<uint32_t>(m_image.element(m_key_cells, row, 4)));
        if (value.kind != Kind::StringConstant || row >= header.section(Section::StringConstants).size / 4)
            return std::nullopt;
        const uint32_t word = m_image.section_word(Section::StringConstants, row);
        return row < header.placed_constants ? m_image.text(word >> 7, word & 127, false) : m_image.string_of_word(word);
    } catch (const FormatError&) {
        return std::nullopt;
    }
}

bool ClassWalk::is_put(uint32_t target, PutValue value)
{
    auto [answer, is_new] = m_puts.try_emplace({ target, value }, false);
    if (!is_new)
        return answer->second;
    constexpr size_t most_instructions = 2000;
    const std::span<const uint8_t> code = m_image.code().first(m_image.header().shared_code_size);
    std::vector<uint64_t> ways { target };
    std::unordered_set<uint64_t> seen;
    while (!ways.empty()) {
        uint64_t at = ways.back();
        ways.pop_back();
        while (at < code.size() && seen.size() < most_instructions && seen.insert(at).second) {
            if (m_image.is_x86()) {
                x86::Instruction next;
                if (!x86::decode(code.subspan(at), next) || next.is_call() || next.is_indirect_call())
                    break;
                if (next.is(0x89) && next.is_wide && next.reg == x86::rsi && next.has_memory() && next.base == x86::rax
                    && next.index != x86::no_register)
                    return answer->second = true;
                const bool has_own_value = (next.is(0x8b) && next.reg == x86::rsi)
                    || (next.is(0x89) && next.mod == 3 && next.rm == x86::rsi) || next.is(0xb8 + x86::rsi);
                if (has_own_value && value == PutValue::Argument)
                    break;
                if (next.is_jump() || next.is_conditional_jump())
                    ways.push_back(next.target(at));
                if (next.ends_flow())
                    break;
                at += next.length;
            } else {
                if (at + 4 > code.size())
                    break;
                using arm64::Operation;
                const arm64::Instruction next = arm64::decode(load_from<uint32_t>(code, at));
                if (next.operation == Operation::Store && next.size == 8 && !next.is_pair && next.destination == 1
                    && next.first == arm64::x0 && next.index != arm64::no_register)
                    return answer->second = true;
                if (next.operation == Operation::Jump || next.operation == Operation::ConditionalJump)
                    ways.push_back(next.target(at));
                const bool is_call = next.operation == Operation::Call || next.operation == Operation::CallRegister;
                if (next.ends_flow() || is_call || (next.written & 2 && value == PutValue::Argument))
                    break;
                at += 4;
            }
        }
    }
    return false;
}

void ClassWalk::walk_x86(std::span<const uint8_t> code, uint32_t start)
{
    using namespace x86;
    constexpr uint32_t kept = 1u << rbx | 1u << rbp | 1u << rsp | 1u << r13 | 1u << r14 | 1u << r15; // stubs/AOTStubRegisters.h

    Instruction next;
    for (size_t offset = 0; offset < code.size() && decode(code.subspan(offset), next); offset += next.length) {
        const uint64_t at = start + offset;
        // Behind a call that does not return there is udb, D6, or hlt.
        const bool is_trap = next.is_trap();
        arrive(at, is_trap || next.is(0x90) || next.is_two_byte(0x1f));
        if (next.is_jump() || next.is_conditional_jump())
            jump(at, next.target(at));
        m_has_table |= next.is_indirect_jump() && !next.has_memory();
        if (next.is_return())
            leave(rax);
        if (next.ends_flow()) {
            m_is_reached = false;
            continue;
        }
        if (next.is_conditional_jump())
            continue;
        if (next.is_call()) {
            call(at, next.target(at), rsi, r10, rax, kept);
            continue;
        }
        if (next.is_indirect_call()) {
            call_away(at, rax, kept);
            continue;
        }

        const bool is_plain = next.map == Map::OneByte && next.vector == Instruction::Vector::None && !next.prefixes;
        const bool is_exchange = (next.opcode > 0x90 && next.opcode <= 0x97) || (next.opcode == 0x87 && next.mod == 3);
        const bool is_static = next.has_memory() && next.index == no_register && next.base == r13;
        const bool is_on_stack = next.has_memory() && next.index == no_register && (next.base == rbp || next.base == rsp);
        const int64_t place = is_on_stack ? place_on_stack(next.base, next.displacement) : 0;
        auto write = [&](unsigned number, const Value& value = unknown) {
            set(number, value);
            if (number == rsp || number == rbp)
                forget_stack(number);
        };

        if (is_plain && next.opcode == 0x89 && next.is_wide) { // mov r/m64, r64
            if (next.mod == 3)
                write(next.rm, get(next.reg));
            else if (is_on_stack)
                set(place, get(next.reg));
            else if (is_static)
                store(next.displacement, get(next.reg));
        } else if (is_plain && next.opcode == 0x8b && next.is_wide) { // mov r64, r/m64
            write(next.reg, next.mod == 3 ? get(next.rm)
                    : is_on_stack ? get(place)
                    : is_static ? load(next.displacement)
                    : unknown);
        } else if (is_plain && next.opcode >= 0xb8 && next.opcode <= 0xbf) { // mov r, imm
            const int64_t number = next.is_wide ? next.immediate : static_cast<int64_t>(static_cast<uint32_t>(next.immediate));
            write(next.low_register(), { Kind::Number, number });
        } else if (is_plain && next.opcode >= 0x50 && next.opcode <= 0x5f) { // push, pop
            write(rsp);
            if (next.opcode >= 0x58)
                write(next.low_register());
        } else if (is_plain && next.opcode == 0xc9) { // leave
            write(rsp);
            write(rbp);
        } else if (is_plain && next.is_wide && is_exchange) {
            const Register first = next.has_modrm ? static_cast<Register>(next.reg) : rax;
            const Register second = next.has_modrm ? static_cast<Register>(next.rm) : next.low_register();
            const Value value = get(first);
            write(first, get(second));
            write(second, value);
        } else if (!next.has_modrm) {
            // test al, imm; nop. Others write registers that they do not name.
            if (!is_plain || (next.opcode != 0xa8 && next.opcode != 0xa9 && next.opcode != 0x90))
                m_state.clear();
        } else {
            auto is_one_of = [&](uint8_t first, uint8_t last) {
                return next.map == Map::OneByte && next.vector == Instruction::Vector::None && next.opcode >= first
                    && next.opcode <= last;
            };
            // Of these the field `reg` is a part of the opcode.
            const bool is_group = is_one_of(0x80, 0x83) || is_one_of(0xc0, 0xc1) || is_one_of(0xc6, 0xc7) || is_one_of(0xd0, 0xd3)
                || is_one_of(0xf6, 0xf7) || is_one_of(0xfe, 0xff);
            if (is_one_of(0x38, 0x3b) || is_one_of(0x84, 0x85) || (is_one_of(0x80, 0x83) && next.extension() == 7)) // cmp, test
                continue;
            if (is_on_stack && !next.is(0x8d)) // up to 64 bytes
                forget_stack(next.base, int64_t { next.displacement } - 7, int64_t { next.displacement } + 64);
            if (is_one_of(0x88, 0x89) && next.has_memory())
                continue;
            // mul, div and cmpxchg have operands in rax and rdx, and some of BMI write a register that is not decoded.
            if ((is_one_of(0xf6, 0xf7) && next.extension() >= 4) || next.is_two_byte(0xb0) || next.is_two_byte(0xb1)
                || (next.map == Map::Three38 && next.opcode >= 0xf0)) {
                m_state.clear();
                continue;
            }
            if (!is_group)
                write(next.reg);
            if (next.mod == 3)
                write(next.rm);
        }
    }
}

void ClassWalk::walk_arm64(std::span<const uint8_t> code, uint32_t start)
{
    using namespace arm64;
    constexpr uint32_t kept = 0x7ff80000; // x19 to x30

    for (size_t offset = 0; offset + 4 <= code.size(); offset += 4) {
        const uint64_t at = start + offset;
        const arm64::Instruction next = arm64::decode(load_from<uint32_t>(code, offset));
        constexpr uint32_t nop = 0xd503201f;
        arrive(at, next.operation == Operation::Trap || load_from<uint32_t>(code, offset) == nop);
        if (next.operation == Operation::Jump || next.operation == Operation::ConditionalJump)
            jump(at, next.target(at));
        m_has_table |= next.operation == Operation::JumpToRegister;
        if (next.operation == Operation::Return)
            leave(x0);
        if (next.ends_flow()) {
            m_is_reached = false;
            continue;
        }
        if (next.operation == Operation::Call) {
            call(at, next.target(at), 1, x9, x0, kept);
            continue;
        }
        if (next.operation == Operation::CallRegister) {
            call_away(at, x0, kept);
            continue;
        }

        Value value = unknown;
        if (next.has_memory()) {
            const bool is_on_stack = next.first == sp_or_zero && next.index == no_register;
            const bool is_simple = next.size == 8 && !next.is_vector && !next.is_pair && next.index == no_register;
            const Value base = next.first == x26 ? Value { Kind::Address, 0 } : next.first < sp_or_zero ? get(next.first) : unknown;
            const int64_t place = is_on_stack ? place_on_stack(sp_or_zero, next.immediate) : 0;
            if (next.operation == Operation::Store) {
                const Value stored = is_simple && next.destination != sp_or_zero ? get(next.destination) : unknown;
                if (is_on_stack) {
                    forget_stack(sp_or_zero, next.immediate - 7, next.immediate + 32);
                    set(place, stored);
                } else if (is_simple && base.kind == Kind::Address)
                    store(base.number + next.immediate, stored);
            } else if (is_simple && is_on_stack)
                value = get(place);
            else if (is_simple && base.kind == Kind::Address)
                value = load(base.number + next.immediate);
        } else if (next.operation == Operation::MoveConstant)
            value = { Kind::Number, next.immediate };
        else if (next.operation == Operation::MoveKeep && get(next.destination).kind == Kind::Number) {
            const uint64_t rest = static_cast<uint64_t>(get(next.destination).number) & ~(uint64_t { 0xffff } << next.shift);
            value = { Kind::Number, static_cast<int64_t>(rest | static_cast<uint64_t>(next.immediate)) };
        } else if (next.is_move() && next.is_wide)
            value = next.second == sp_or_zero ? Value { Kind::Number, 0 } : get(next.second);
        else if (next.operation == Operation::AddImmediate && next.first == x26 && next.is_wide)
            value = { Kind::Address, next.immediate };

        for (uint32_t written = next.written; written; written &= written - 1) {
            const unsigned number = static_cast<unsigned>(std::countr_zero(written));
            if (number == sp_or_zero)
                forget_stack(sp_or_zero);
            else
                set(number, number == next.destination ? value : unknown);
        }
    }
}

// Entries of the shared code that call a runtime operation of this name, by the number that they load for it.
std::vector<uint32_t> find_callers_of_operation(const Image& image, std::string_view name)
{
    const Header& header = image.header();
    std::optional<uint32_t> entry;
    for (const EngineTables& engine : engine_tables()) {
        if (engine.format_version != header.format_version || (engine.entries.size() + 31) / 32 != header.entries_used_words)
            continue;
        if (auto found = std::ranges::find(engine.entries, name); found != engine.entries.end())
            entry = static_cast<uint32_t>(found - engine.entries.begin());
    }
    if (!entry)
        return {};
    std::vector<uint32_t> places;
    std::span<const uint8_t> code = image.code().first(header.shared_code_size);
    const uint32_t number = *entry * 8;
    if (image.is_x86()) { // mov r10d, number; jmp
        for (size_t at = 0; at + 7 <= code.size(); ++at) {
            const bool is_move = code[at] == 0x41 && code[at + 1] == 0xba && load_from<uint32_t>(code, at + 2) == number;
            if (is_move && (code[at + 6] == 0xe9 || code[at + 6] == 0xeb))
                places.push_back(static_cast<uint32_t>(at));
        }
    } else { // movz w9, number; b
        for (size_t at = 0; at + 8 <= code.size(); at += 4) {
            if (load_from<uint32_t>(code, at) == (0x52800009 | number << 5) && load_from<uint32_t>(code, at + 4) >> 26 == 5)
                places.push_back(static_cast<uint32_t>(at));
        }
    }
    return places;
}

// Other names than `Foo` say what a class or object is good for: `constructor`, `default`, `schema`.
bool looks_like_class(std::string_view name)
{
    const size_t start = name.find_first_not_of("_$");
    return start != name.npos && name[start] >= 'A' && name[start] <= 'Z' && is_identifier(name);
}

const Class* find_class_in(std::span<const Class> classes, uint32_t index)
{
    const auto found = std::ranges::lower_bound(classes, index, {}, &Class::index);
    return found != classes.end() && found->index == index ? &*found : nullptr;
}

void find_names_of_objects(const Image& image, ClassWalk& walk, std::span<const Class> classes, ClassPlaces& result)
{
    std::unordered_map<uint32_t, uint32_t> class_of_constructor; // by source function; layout index
    for (const Class& next : classes) {
        if (next.constructor != none)
            class_of_constructor.emplace(image.source_of(next.constructor), next.index);
    }
    const std::span<const uint32_t> starts = image.function_starts();
    const std::span<const uint32_t> ids = image.function_ids();
    if (class_of_constructor.empty() || ids.size() + 1 < starts.size())
        return;
    for (size_t unit = 0; unit + 1 < starts.size(); ++unit) {
        if (starts[unit] >= starts[unit + 1] || starts[unit + 1] > image.code().size())
            continue;
        const auto constructor = class_of_constructor.find(image.source_of(ids[unit]));
        if (constructor == class_of_constructor.end())
            continue;
        walk.walk(image.code().subspan(starts[unit], starts[unit + 1] - starts[unit]), starts[unit], true);
        if (walk.name_of_objects && looks_like_class(*walk.name_of_objects))
            result.name_of_objects.try_emplace(constructor->second, *walk.name_of_objects);
    }
    // What the constructor of a base does is compiled into those of the classes that extend it.
    std::vector<uint32_t> inherited;
    for (const auto& [index, name] : result.name_of_objects) {
        constexpr unsigned most_bases = 32;
        const Class* next = find_class_in(classes, index);
        for (unsigned count = 0; next && next->parent != none && count < most_bases; ++count) {
            const auto of_base = result.name_of_objects.find(next->parent);
            if (of_base != result.name_of_objects.end() && of_base->second == name) {
                inherited.push_back(index);
                break;
            }
            next = find_class_in(classes, next->parent);
        }
    }
    for (uint32_t index : inherited)
        result.name_of_objects.erase(index);
}

bool has_call_of_new_class(const Image& image, const ClassWalk& walk, uint32_t at, uint32_t end)
{
    const std::span<const uint8_t> code = image.code();
    if (image.is_x86()) {
        for (; at + 5 <= end; ++at) {
            const void* next = std::memchr(code.data() + at, 0xe8, end - 4 - at);
            if (!next)
                return false;
            at = static_cast<uint32_t>(static_cast<const uint8_t*>(next) - code.data());
            if (walk.calls_new_class(at + 5 + load_from<uint32_t>(code, at + 1)))
                return true;
        }
        return false;
    }
    for (; at + 4 <= end; at += 4) {
        const uint32_t word = load_from<uint32_t>(code, at);
        if (word >> 26 == 0x25 && walk.calls_new_class(arm64::decode(word).target(at))) // bl
            return true;
    }
    return false;
}

// Few functions make classes, so only these are worth a walk. Returns places in Image::function_starts().
std::vector<uint32_t> find_makers_of_classes(const Image& image, const ClassWalk& walk)
{
    const std::span<const uint32_t> starts = image.function_starts();
    std::array<std::vector<uint32_t>, max_workers> parts;
    parallel_for(starts.size() - 1, [&](size_t first, size_t last, unsigned worker) {
        for (size_t index = first; index < last; ++index) {
            if (starts[index] < starts[index + 1] && starts[index + 1] <= image.code().size()
                && has_call_of_new_class(image, walk, starts[index], starts[index + 1]))
                parts[worker].push_back(static_cast<uint32_t>(index));
        }
    });
    std::vector<uint32_t> result;
    for (const std::vector<uint32_t>& part : parts)
        result.insert(result.end(), part.begin(), part.end());
    return result;
}

} // namespace

ClassPlaces find_class_places(const Image& image, const InstanceLayout& instance, std::span<const Class> classes)
{
    auto find_class = [classes](uint32_t index) { return find_class_in(classes, index); };
    ClassPlaces result;
    ClassWalk walk(image, instance, find_callers_of_operation(image, "operationAOTNewClass"), find_class);
    std::span<const uint32_t> starts = image.function_starts();
    if (starts.empty())
        return result;
    const std::span<const uint8_t> code = image.code();
    const std::vector<uint32_t> makers = find_makers_of_classes(image, walk);
    // The second time the walk knows which classes come out of the statics.
    for (int round = 0; round < 2; ++round) {
        walk.made = walk.failures = 0;
        walk.puts.clear();
        for (uint32_t index : makers)
            walk.walk(code.subspan(starts[index], starts[index + 1] - starts[index]), starts[index], false);
    }
    // Any of these calls names a class, unless the operation has another number in this engine.
    if (walk.failures > walk.made / 100) {
        result.warnings.push_back(
            std::format("{} of {} places that make classes name none; names of classes are missing", walk.failures, walk.made));
        return result;
    }
    for (const auto& [offset, index] : walk.class_of_slot) {
        if (index != none)
            result.class_of_slot.emplace(offset, index);
    }
    std::unordered_set<uint32_t> ambiguous;
    for (const ClassWalk::Put& put : walk.puts) {
        if (put.key >= image.header().end_of_identifiers || !walk.is_put(put.target))
            continue;
        try {
            const std::string name = image.key_kind(put.key) == KeyKind::Text ? image.key(put.key) : "";
            if (!looks_like_class(name))
                continue;
            if (auto [known, is_new] = result.name_of_class.try_emplace(put.index, name); known->second != name)
                ambiguous.insert(put.index);
        } catch (const FormatError&) {
            continue; // damaged text
        }
    }
    for (uint32_t index : ambiguous)
        result.name_of_class.erase(index);
    try {
        find_names_of_objects(image, walk, classes, result);
    } catch (const FormatError& error) {
        result.warnings.push_back(std::format("the names of the objects of some classes are missing: {}", error.what()));
    }
    return result;
}

} // namespace bunaot

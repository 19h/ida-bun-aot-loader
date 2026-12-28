// Follows values through compiled code: where the content of a register comes from, in terms that x86-64 and ARM64 share.
#pragma once

#include "aot_image.hpp"
#include "arm64.hpp"
#include "x86.hpp"

#include <array>
#include <optional>
#include <span>
#include <vector>

namespace bunaot::walk {

inline constexpr uint8_t no_register = 0xff;
inline constexpr unsigned most_registers = 32;

enum class Action : uint8_t {
    Other,           // only `written` is known, and what memory it uses
    Constant,        // to = value
    KeepBits,        // to = to with 16 bits at `shift` replaced by those of value
    Move,            // to = from
    Address,         // to = address of memory, or of the place `value` in the code
    Load,            // to = memory
    Store,           // memory = from
    StoreConstant,   // memory = value
    Or,              // to = from | second << shift, or | value
    And,             // to = from & value
    AddMemory,       // to = to + memory
    ShiftLeft,       // to = from << value
    ShiftRight,
    SubtractMemory,  // to = to - memory
    Subtract,        // to = from - second
    Exchange,        // to and from
    Push,            // from, or nothing that is known
    Pop,             // to
    CompareConstant, // to or memory with value
    Compare,         // to with from, or memory with from
    ConditionalJump, // value: target
    Jump,
    Call,
    CallAway,        // through memory or a register
    JumpAway,
    Return,
    Trap,
    ToDouble,        // the bits of from become a floating-point number
};

enum class Condition : uint8_t { Other, Equal, NotEqual, Below, NotBelow, Above, NotAbove }; // the last four without sign

// What a memory operand addresses: base + index * scale + displacement, or a place in the code.
struct Memory {
    uint8_t base { no_register };
    uint8_t index { no_register };
    uint8_t scale { 1 };
    uint8_t width { 0 };          // in bytes; 0 if it is not known
    uint8_t number { no_register }; // of the operand in IDA
    bool is_used { false };
    bool is_place { false };      // `displacement` is a code offset
    int64_t displacement { 0 };
};

struct Step {
    uint32_t at { 0 };   // code offset
    uint32_t next { 0 }; // of the instruction behind it
    Action action { Action::Other };
    Condition condition { Condition::Other }; // that it asks for
    uint8_t to { no_register };
    uint8_t from { no_register };
    uint8_t second { no_register };
    uint8_t width { 8 }; // of the operation in bytes; those of 4 clear the upper half
    uint8_t shift { 0 };
    bool is_value_here { false }; // the constant is an operand of this instruction: its number is `value_number`
    bool is_bit_test { false };   // x86 TEST reads two operands but does not compare the pointers for equality
    uint8_t value_number { 1 };
    uint32_t written { 0 };
    int64_t value { 0 };
    Memory memory {};
};

// The steps of one instruction. On ARM64 it can be several: a pair, a new address in the base register, a jump that tests
// a register; the result is their number, and `place_in_page` is the lower part of the address of the instruction.
inline constexpr uint8_t arm64_sp = 31;
Step from_x86(const x86::Instruction&, uint32_t at);
unsigned from_arm64(uint32_t word, uint32_t at, uint64_t place_in_page, std::array<Step, 3>& steps);

// The instructions in a range of the code as steps.
class Decoder {
public:
    explicit Decoder(const Image& image)
        : m_code(image.code())
        , m_is_x86(image.is_x86())
        , m_start(image.header().address + image.header().code_offset)
    {
    }

    bool is_x86() const { return m_is_x86; }

    // Writes the steps of one instruction. 0 if there is none; then `steps[0].next` says where to go on.
    unsigned decode(uint32_t at, uint32_t end, std::array<Step, 3>& steps) const;

private:
    std::span<const uint8_t> m_code;
    bool m_is_x86;
    uint64_t m_start;
};

namespace detail {

constexpr uint32_t bit_of(uint8_t reg) { return reg < most_registers ? 1u << reg : 0; }

} // namespace detail

using detail::bit_of;

// Where a value comes from. Two registers with the same identity hold the same value.
struct Value {
    enum class Kind : uint8_t {
        Unknown,
        Number,
        LowNumber,     // the same, but only the lower half is known
        Place,         // address in the code: `number`
        Cage,          // the base of the cells, whose low 32 bits are 0
        Instance,      // address `number` in the instance area
        Stack,         // address `number`, from the stack pointer at the start
        InstanceField, // what is at `number` in the instance area
        IdentifierSlotAddress, // image.identifierSlots + byte offset `number`
        IdentifierSlot, // pointer loaded from slot `number` in format 10
        Loaded,        // from address `of` + index * scale + `number`
        Shifted,       // `of` >> 3: a reference in 32 bits
        Entry,         // register `number` when the code was entered
        PartOfEntry,   // some bits of it, the lowest at their place
        RuntimeEntry,  // address in the runtime table
        ReturnAddress,
        Closure,       // function object `number`
        ClosureCell,   // the word in the table of function objects that belongs to it, or one more, which is its reference
        Object,        // new object of row `number` of allocationRows
        Case,          // number of the case that the string switch at `number` found
        Distance,      // address of a string from the first one of the identifiers
        FreeCell,      // new object of any kind
        Property,      // what was read under the name `number`
    };

    Kind kind { Kind::Unknown };
    uint8_t scale { 1 };
    uint8_t width { 0 };
    uint8_t base { no_register }; // of Loaded: the register that had the address
    bool is_computed { false };   // of Unknown: arithmetic can have made it, so that it is no boxed value as it is
    uint32_t at { 0 };           // instruction that made it, if its constant can be named there
    uint32_t of { 0 };
    uint32_t index { 0 };
    uint32_t cell { 0 };         // the reference that it is in 64 bits, if it is one in 32
    uint32_t shape { 0 };        // that the object has at any time; 0 if that is not known
    int64_t number { 0 };

    bool is(Kind other) const { return kind == other; }
    bool same(const Value& other) const
    {
        return kind == other.kind && kind != Kind::Unknown && number == other.number && of == other.of
            && index == other.index && scale == other.scale && width == other.width && !cell == !other.cell
            && kind != Kind::Loaded && kind != Kind::InstanceField && kind != Kind::IdentifierSlot;
    }
};

struct State {
    static constexpr unsigned most_slots = 128;
    static constexpr unsigned most_shapes = 12;
    struct Slot {
        int32_t offset;
        uint32_t value;
        int64_t end() const { return int64_t { offset } + 8; }
    };
    struct Shape {
        uint32_t value;
        uint32_t shape;
    };

    std::array<uint32_t, most_registers> registers;
    std::array<Slot, most_slots> slots;
    std::array<Shape, most_shapes> shapes;
    uint8_t slot_count;
    uint8_t shape_count;
    uint8_t next_slot;  // to give up if there is no room
    uint8_t next_shape;
};

class Tracker {
public:
    using Kind = Value::Kind;

    Tracker(bool is_x86, std::optional<int32_t> identifier_slots = {})
        : m_instance(is_x86 ? static_cast<uint8_t>(x86::r13) : static_cast<uint8_t>(arm64::x26))
        , m_cage(is_x86 ? static_cast<uint8_t>(x86::r14) : static_cast<uint8_t>(arm64::x25))
        , m_stack(is_x86 ? static_cast<uint8_t>(x86::rsp) : arm64_sp)
        , m_frame(is_x86 ? static_cast<uint8_t>(x86::rbp) : static_cast<uint8_t>(arm64::fp))
        , m_registers(is_x86 ? 16 : 32)
        , m_saved(is_x86 ? 1u << x86::rbx | 1u << x86::rbp | 1u << x86::r12 | 1u << x86::r15 : 0x7ff80000u)
        , m_arguments(is_x86
                  ? 1u << x86::rdi | 1u << x86::rsi | 1u << x86::rdx | 1u << x86::rcx | 1u << x86::r8 | 1u << x86::r9
                  : 0xffu)
        , m_identifier_slots(identifier_slots)
    {
    }

    uint8_t instance_register() const { return m_instance; }
    // Whether arithmetic or a load of less than 64 bits made the value, as far as that is known.
    static bool is_computed(const Value& value) { return value.is_computed || (value.width && value.width < 8); }
    // No code changes them.
    uint32_t fixed_registers() const { return 1u << m_instance | 1u << m_cage; }
    uint8_t stack_register() const { return m_stack; }
    uint8_t frame_register() const { return m_frame; }
    unsigned register_count() const { return m_registers; }

    // At the start of a function or a stub.
    void enter();

    // Where something unknown jumps to. The stack is as it was.
    void restart();

    State state;

    const Value& value(uint32_t identity) const { return m_values[identity]; }
    // Most unknown values are never looked at. They get a number of their own when something asks for it.
    static constexpr uint32_t unknown = 0;
    static constexpr uint32_t unknown_computed = 1;
    uint32_t identity(uint8_t reg)
    {
        if (reg >= m_registers)
            return 0;
        uint32_t& identity = state.registers[reg];
        if (identity <= unknown_computed) {
            const bool is_computed = identity == unknown_computed;
            identity = add_unknown();
            m_values[identity].is_computed = is_computed;
        }
        return identity;
    }
    const Value& in(uint8_t reg) const { return m_values[reg < m_registers ? state.registers[reg] : unknown]; }
    std::optional<uint64_t> number_in(uint8_t reg) const
    {
        const Value& value = in(reg);
        return value.is(Kind::Number) ? std::optional(static_cast<uint64_t>(value.number)) : std::nullopt;
    }

    uint32_t add(Kind kind, int64_t number, uint32_t at = 0)
    {
        Value& value = m_values.emplace_back();
        value.kind = kind;
        value.number = number;
        value.at = at;
        return static_cast<uint32_t>(m_values.size() - 1);
    }
    uint32_t add_unknown() { return add(Kind::Unknown, 0); }
    // What the table of function objects has for one: its reference less 1, or 0.
    uint32_t add_closure_cell(uint32_t closure) { return add(Kind::ClosureCell, closure); }
    void set(uint8_t reg, uint32_t identity)
    {
        if (reg < m_registers)
            state.registers[reg] = identity;
    }

    // The object that a memory operand is a part of, and the offset in it; 0 if it has an index or no base.
    uint32_t object_of(const Memory& memory);
    // Offset from the instance register, if that is what a memory operand addresses.
    std::optional<int64_t> place_in_instance(const Memory& memory) const;
    // Identifier whose slot is compared with JSString::m_value.
    std::optional<uint32_t> compared_identifier(const Step& step) const;
    // A reference of 32 bits as one of 64.
    uint32_t cell_of(uint32_t identity);

    std::optional<uint32_t> shape_of(uint32_t identity) const
    {
        const uint32_t shape = shape_in(state, identity);
        return shape ? std::optional(shape) : std::nullopt;
    }
    // False if there is no use in asking for one: that takes time.
    bool may_have_shapes() const { return state.shape_count || m_has_shapes; }
    void set_shape_for_good(uint32_t identity, uint32_t shape)
    {
        m_values[identity].shape = shape;
        m_has_shapes = true;
    }
    void set_shape(State& where, uint32_t identity, uint32_t shape) const;

    // Everything but `kept` may have changed.
    void forget_registers(uint32_t kept);
    void forget_slots(int64_t first, int64_t last)
    {
        erase_slots([&](const State::Slot& slot) { return slot.offset < last && slot.end() > first; });
    }

    // Brings `known` down to what the state agrees with; false if nothing changed.
    bool unite(State& known, const State& other);

    // Everything that an instruction does to registers and the stack, except calls.
    void apply(const Step& step);

private:
    struct United {
        uint32_t first;
        uint32_t second;
        uint32_t result;
        uint32_t shape;
    };

    // Whether this is what a caller finds in the registers again. That is never a part of what a callee may write to.
    bool is_saved(const Value& value) const
    {
        return value.is(Kind::ReturnAddress) || (value.is(Kind::Entry) && m_saved >> value.number & 1);
    }

    // 0 if it is not known. Shape 0 belongs to no object with names.
    uint32_t shape_in(const State& where, uint32_t identity) const
    {
        // A comparison knows better: what `new` makes for a class can be an instance of one that extends it.
        for (unsigned index = 0; index < where.shape_count; ++index) {
            if (where.shapes[index].value == identity)
                return where.shapes[index].shape;
        }
        return m_values[identity].shape;
    }
    static uint32_t value_of_slot(const State& state, int64_t offset)
    {
        for (unsigned index = 0; index < state.slot_count; ++index) {
            if (state.slots[index].offset == offset)
                return state.slots[index].value;
        }
        return 0;
    }
    template<typename Test>
    void erase_slots(Test&& is_gone)
    {
        for (unsigned index = 0; index < state.slot_count;) {
            if (is_gone(state.slots[index])) {
                state.slots[index] = state.slots[--state.slot_count];
                state.next_slot = 0;
            } else
                ++index;
        }
    }
    void store_in_slot(int64_t offset, unsigned width, uint32_t value);

    uint32_t add_number(uint64_t number, uint8_t width, uint32_t at)
    {
        return add(Kind::Number, static_cast<int64_t>(width < 8 ? number & 0xffffffff : number), at);
    }

    uint32_t address(const Memory& memory, uint8_t width, uint32_t at);
    std::optional<uint32_t> identifier_slot_offset(const Memory& memory) const;

    uint32_t load(const Step& step);

    // The new value of `to`; 0 if nothing is known about it.
    uint32_t move(const Step& step);
    uint32_t unite_bits(const Step& step);
    uint32_t shift_right(const Step& step);
    uint32_t push(const Step& step);
    uint32_t pop(const Step& step);
    uint32_t result_of(const Step& step);

    uint8_t m_instance;
    uint8_t m_cage;
    uint8_t m_stack;
    uint8_t m_frame;
    uint8_t m_registers;
    uint32_t m_saved;
    uint32_t m_arguments;
    std::optional<int32_t> m_identifier_slots;
    bool m_has_shapes { false }; // one of the values has one
    std::vector<Value> m_values;
    std::vector<United> m_united; // by the last call of unite()
};

} // namespace bunaot::walk

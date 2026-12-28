// Follows a number through the code that all functions share, to find what it is a number of. Works on what an
// instruction does with registers, so that one walk serves both processors. Only the files for stubs need this.
#pragma once

#include "arm64.hpp"
#include "support.hpp"
#include "x86.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <deque>
#include <optional>
#include <vector>

namespace bunaot {

// An instruction, as far as it matters where values go.
struct Step {
    enum class Kind : uint8_t {
        Other,    // changes `written`
        Move,     // to = from
        Constant, // to = value
        Insert,   // 16 bits of `to` at `scale` = value
        Load,     // to = [memory]
        Address,  // to = address of memory
        Multiply, // to = from * value
        MultiplyAdd, // to = from * second + third
        Add,      // to = from + (second, memory or value)
        Combine,  // the same for the other operations
        Compare,  // from with second, memory or value
        Store,    // [memory] = from
        Push,     // from
        Swap,     // to and from
        Jump, Branch, Call, // to `value`
        JumpIndirect, CallIndirect, // to `from` or [memory]
        End,      // return or trap
    };
    static constexpr uint8_t no = 0xff;

    Kind kind { Kind::Other };
    uint8_t length { 0 };
    uint8_t to { no };
    uint8_t from { no };
    uint8_t second { no };
    uint8_t third { no };
    bool has_memory { false };
    bool has_value { false };
    bool is_padding { false }; // hlt, udf
    bool is_return { false };
    bool is_wide { false };    // all 64 bits of `to`
    uint8_t base { no };
    uint8_t index { no };
    uint8_t scale { 1 };
    uint8_t size { 0 };        // of memory, in bytes; 0 if it is not known
    int32_t displacement { 0 };
    uint32_t written { 0 };    // registers
    int64_t value { 0 };

    bool ends_flow() const { return kind == Kind::Jump || kind == Kind::JumpIndirect || kind == Kind::End; }
};

// Bytes of code and the processor that they are for.
class CodeReader {
public:
    CodeReader(std::span<const uint8_t> code, bool is_x86)
        : m_code(code)
        , m_is_x86(is_x86)
    {
    }

    bool is_x86() const { return m_is_x86; }
    uint32_t size() const { return static_cast<uint32_t>(m_code.size()); }
    std::span<const uint8_t> bytes() const { return m_code; }

    // False behind the end and for bytes that are no instruction.
    bool read(uint32_t at, Step&) const;

    // Registers that have the same meaning everywhere (stubs/AOTStubRegisters.h).
    uint8_t instance() const { return m_is_x86 ? static_cast<uint8_t>(x86::r13) : static_cast<uint8_t>(arm64::x26); }
    uint8_t cage() const { return m_is_x86 ? static_cast<uint8_t>(x86::r14) : static_cast<uint8_t>(arm64::x25); }
    uint8_t frame() const { return m_is_x86 ? static_cast<uint8_t>(x86::rbp) : static_cast<uint8_t>(arm64::fp); }
    uint8_t stack() const { return m_is_x86 ? static_cast<uint8_t>(x86::rsp) : static_cast<uint8_t>(arm64::sp_or_zero); }

private:
    std::span<const uint8_t> m_code;
    bool m_is_x86;
};

// What a register holds, as far as it matters for following a number.
struct Value {
    enum class Kind : uint8_t {
        Unknown,
        Number,           // the number * multiplier + offset
        Instance,         // instance + offset
        NumberInInstance, // instance + number * multiplier + offset
        Field,            // what the instance holds at `offset`, or what is behind `depth` more loads from there
        TableEntry,       // entry `offset` of the runtime table
        TableEntryPlace,  // its address
        Constant,
    };
    Kind kind { Kind::Unknown };
    uint8_t depth { 0 };
    uint32_t multiplier { 0 };
    int32_t offset { 0 };
    uint64_t constant { 0 };

    bool is_number() const { return kind == Kind::Number; }
    bool is_plain_number() const { return kind == Kind::Number && multiplier == 1 && !offset; }
    bool is_table() const { return kind == Kind::Field && !offset && !depth; }
};

// The registers in a straight piece of code.
class RegisterValues {
public:
    // `entries` is the number of entries of the runtime table.
    RegisterValues(const CodeReader& code, uint32_t entries)
        : m_instance(code.instance())
        , m_entries(entries)
    {
        clear();
    }

    void clear();

    static constexpr unsigned size() { return 32; }
    Value get(uint8_t reg) const { return reg < size() ? m_values[reg] : Value {}; }
    void set(uint8_t reg, const Value& value) { m_values[reg % size()] = value; }

    // What the register that an instruction names as its result holds then.
    Value result_of(const Step&) const;
    // Which entry of the runtime table an indirect call or jump goes to.
    std::optional<uint32_t> entry_called_by(const Step&) const;

    void apply(const Step&);
    // Behind a call. Many stubs keep the registers of their callers, and a number does not become another one.
    void forget_all_but_numbers();

    // base + index * scale + displacement
    static Value address(const Value& base, const Value& index, uint32_t scale, int32_t displacement);
    // The second operand of an arithmetic instruction.
    Value second_operand(const Step&) const;

private:
    std::optional<uint32_t> entry_at(uint64_t offset) const;
    Value entry_or_unknown(Value::Kind, uint64_t offset) const;

    std::array<Value, 32> m_values;
    uint8_t m_instance;
    uint32_t m_entries;
};

// What happens to a number that a register holds at an entry.
struct NumberUses {
    // The number times `multiplier` plus what the instance holds at `displacement`, or plus that place itself.
    struct Use {
        int32_t displacement;
        uint32_t multiplier;
        bool is_place;  // [instance + number * multiplier + displacement]
        bool is_access; // memory at that address is read or written
        uint8_t depth;  // of the loads that lead from the place in the instance to the pointer
        bool operator==(const Use&) const = default;
    };
    // The number is in these registers when an entry of the runtime table is called.
    struct Operation {
        uint32_t entry;
        uint32_t registers;
        bool operator==(const Operation&) const = default;
    };
    std::vector<Use> uses;
    std::vector<Operation> operations;
    bool is_compared_with_header { false }; // with 16 bits of a slot
    bool is_checked_for_width { false };    // whether it fits 16 bits, or added to a hash
    bool is_compared_with_stack { false };  // with a word that was pushed
};

// Follows the number on all paths from an entry, breadth first.
class NumberTrace {
public:
    // `code` holds the shared code.
    NumberTrace(const CodeReader& code, uint32_t entries)
        : m_code(code)
        , m_entries(entries)
        , m_seen(size_of_seen)
    {
    }

    static constexpr unsigned most_steps = 2500;
    NumberUses run(uint32_t entry, uint8_t number_register, unsigned most_steps);

private:
    static constexpr unsigned most_paths = 160;
    static constexpr unsigned bits_of_seen = 13; // so that it is never full
    static constexpr size_t size_of_seen = size_t { 1 } << bits_of_seen;

    struct Path {
        uint32_t at;
        RegisterValues registers;
    };
    struct Seen {
        uint64_t key { 0 };
        uint32_t run { 0 };
    };

    // Whether this place is new with the number in these registers.
    bool visit(uint32_t at, uint32_t registers);
    // push r11; ... cmp r11, [rsp + n]
    bool is_compared_with_pushed(uint32_t at, uint8_t pushed) const;
    void note_step(const Step&, uint32_t next, const RegisterValues&, NumberUses&) const;
    void follow(Path&, std::deque<Path>&, unsigned& steps, unsigned most_steps, NumberUses&);

    const CodeReader& m_code;
    uint32_t m_entries;
    uint32_t m_run { 0 };
    std::vector<Seen> m_seen;
};

} // namespace bunaot

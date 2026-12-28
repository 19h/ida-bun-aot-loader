#include "regexp_uses.hpp"

#include "arm64.hpp"
#include "code_walk.hpp"
#include "constants.hpp"

namespace bunaot {

namespace {

// What registers hold since the last jump. The compiler puts the operands of a call directly in front of it, and the address
// of a table in front of the test (image/AOTRegExpCompiler.cpp), so nothing jumps to a place in between.
class Operands {
public:
    enum class What : uint8_t { Nothing, Constant, Table, Byte };
    struct Value {
        What what { What::Nothing };
        uint64_t value { 0 };
    };

    void set(uint8_t reg, What what, uint64_t value)
    {
        if (reg < m_values.size())
            m_values[reg] = { what, value };
    }
    void keep_bits(uint8_t reg, unsigned shift, uint64_t bits)
    {
        if (reg < m_values.size() && m_values[reg].what == What::Constant)
            m_values[reg].value = (m_values[reg].value & ~(uint64_t { 0xffff } << shift)) | bits;
    }
    void forget(uint32_t registers)
    {
        for (; registers; registers &= registers - 1)
            m_values[std::countr_zero(registers)] = {};
    }
    void clear() { m_values = {}; }
    Value of(uint8_t reg) const { return reg < m_values.size() ? m_values[reg] : Value {}; }

private:
    std::array<Value, 32> m_values {};
};

using What = Operands::What;

class UseFinder {
public:
    UseFinder(const Image& image, uint32_t first_routine, uint32_t end_of_routines, std::vector<RegExpUse>& found)
        : m_image(image)
        , m_first_routine(first_routine)
        , m_end_of_routines(end_of_routines)
        , m_found(found)
    {
    }

    void find_x86(uint32_t start, uint32_t end)
    {
        std::span<const uint8_t> code = m_image.code().first(end);
        x86::Instruction instruction;
        for (uint32_t at = start; at < end; at += instruction.length) {
            if (!x86::decode(code.subspan(at), instruction)) {
                instruction.length = 1;
                m_operands.clear();
                continue;
            }
            if (instruction.is_call())
                call(at, instruction.target(at), x86::r9, x86::rax, x86::r11);
            if (instruction.is_call() || instruction.is_conditional_jump() || instruction.ends_flow()) {
                m_operands.clear();
                continue;
            }
            if (instruction.is(0xf6) && !instruction.extension() && instruction.has_memory()
                && !instruction.displacement) // test
                test(at, m_operands.of(instruction.base), static_cast<uint8_t>(instruction.immediate));
            const walk::Step step = walk::from_x86(instruction, at);
            m_operands.forget(step.written);
            if (step.action == walk::Action::Constant)
                m_operands.set(step.to, What::Constant, static_cast<uint64_t>(step.value));
            else if (instruction.is(0x8d) && instruction.is_rip_relative) // lea
                m_operands.set(instruction.reg, What::Table, instruction.address(at));
        }
    }

    void find_arm64(uint32_t start, uint32_t end)
    {
        std::span<const uint8_t> code = m_image.code().first(end);
        for (uint32_t at = static_cast<uint32_t>(round_up(start, 4)); at + 4 <= end; at += 4) {
            const uint32_t word = load_from<uint32_t>(code, at);
            const arm64::Instruction instruction = arm64::decode(word);
            if (instruction.operation == arm64::Operation::Call)
                call(at, instruction.target(at), 7, 6, arm64::x16);
            if ((word & 0x7e000000) == 0x36000000) { // tbz, tbnz
                const unsigned bit = (word >> 19 & 31) | (word >> 31) << 5;
                const Operands::Value value = m_operands.of(instruction.first);
                if (value.what == What::Byte && bit < 8)
                    test(at, { What::Table, value.value }, static_cast<uint8_t>(1u << bit));
            }
            if (instruction.operation == arm64::Operation::Call || instruction.operation == arm64::Operation::ConditionalJump
                || instruction.ends_flow()) {
                m_operands.clear();
                continue;
            }
            const Operands::Value table = m_operands.of(instruction.first);
            const uint8_t to = instruction.destination;
            if (instruction.operation == arm64::Operation::MoveKeep) {
                m_operands.keep_bits(to, instruction.shift, static_cast<uint64_t>(instruction.immediate));
                continue;
            }
            m_operands.forget(instruction.written);
            if (instruction.operation == arm64::Operation::MoveConstant)
                m_operands.set(to, What::Constant, static_cast<uint64_t>(instruction.immediate));
            else if (instruction.operation == arm64::Operation::Load && instruction.size == 1
                && instruction.index != arm64::no_register && table.what == What::Table)
                m_operands.set(to, What::Byte, table.value);
            else if (instruction.operation == arm64::Operation::AddImmediate && at >= start + 4) {
                if (const std::optional<uint32_t> place = address_of_pair(m_image, at - 4))
                    m_operands.set(to, What::Table, *place);
            }
        }
    }

private:
    void test(uint32_t at, Operands::Value table, uint8_t bits)
    {
        if (table.what == What::Table && table.value < m_image.code().size())
            m_found.push_back(
                { .at = at, .kind = RegExpUse::Kind::Bit, .bits = bits, .table = static_cast<uint32_t>(table.value) });
    }

    void call(uint32_t at, uint64_t target, uint8_t sought, uint8_t alternative, uint8_t table_of_class)
    {
        if (target < m_first_routine || target >= m_end_of_routines)
            return;
        RegExpUse use { .at = at, .kind = RegExpUse::Kind::CallWithTable, .routine = static_cast<uint32_t>(target) };
        for (uint8_t reg : { sought, table_of_class }) {
            const Operands::Value value = m_operands.of(reg);
            if (value.what == What::Table && value.value < m_image.code().size()) {
                use.table = static_cast<uint32_t>(value.value);
                m_found.push_back(use);
                return;
            }
        }
        const Operands::Value value = m_operands.of(sought);
        if (value.what != What::Constant)
            return;
        use.kind = RegExpUse::Kind::CallWithValue;
        use.sought = value.value;
        if (const Operands::Value other = m_operands.of(alternative); other.what == What::Constant)
            use.alternative = static_cast<uint32_t>(other.value);
        m_found.push_back(use);
    }

    const Image& m_image;
    const uint32_t m_first_routine;
    const uint32_t m_end_of_routines;
    std::vector<RegExpUse>& m_found;
    Operands m_operands;
};

} // namespace

void find_regexp_uses(const Image& image, uint32_t start, uint32_t end, uint32_t first_routine, uint32_t end_of_routines,
    std::vector<RegExpUse>& found)
{
    UseFinder finder(image, first_routine, end_of_routines, found);
    if (image.is_x86())
        finder.find_x86(start, end);
    else
        finder.find_arm64(start, end);
}

} // namespace bunaot

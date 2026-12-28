#include "stub_trace.hpp"

namespace bunaot {

namespace {

// Displacements can be anything in a damaged file.
int32_t sum(int32_t a, int32_t b)
{
    return static_cast<int32_t>(static_cast<uint32_t>(a) + static_cast<uint32_t>(b));
}

// Builds the step of an x86-64 instruction, by groups of opcodes.
class StepOfX86 {
public:
    StepOfX86(const x86::Instruction& instruction, uint32_t at)
        : m_instruction(instruction)
        , m_at(at)
        , m_opcode(instruction.opcode)
        , m_reg(instruction.reg)
        , m_rm(instruction.rm)
        , m_has_register(instruction.has_modrm && instruction.mod == 3)
        , m_size(instruction.is_wide                                                 ? 8
                  : instruction.prefixes & x86::Instruction::operand_size ? 2
                                                                          : 4)
    {
        m_step.length = instruction.length;
        m_step.is_wide = instruction.is_wide;
        m_step.has_memory = instruction.has_memory();
        if (m_step.has_memory && !instruction.is_rip_relative) {
            m_step.base = instruction.base;
            m_step.index = instruction.index;
            m_step.scale = instruction.scale ? instruction.scale : 1;
            m_step.displacement = instruction.displacement;
        }
    }

    Step step()
    {
        using x86::Map;
        if (m_instruction.vector != x86::Instruction::Vector::None || m_instruction.map == Map::Three38
            || m_instruction.map == Map::Three3A)
            read_vector();
        else if (m_instruction.map == Map::TwoByte)
            read_two_byte();
        else if (m_opcode < 0x40)
            read_arithmetic();
        else if (m_opcode < 0x60 || (m_opcode >= 0x70 && m_opcode < 0x80) || (m_opcode >= 0x90 && m_opcode < 0x98)
            || (m_opcode >= 0xb0 && m_opcode < 0xc0))
            read_with_register_in_opcode();
        else if (m_opcode >= 0xc2 && m_opcode != 0xc6 && m_opcode != 0xc7 && (m_opcode < 0xd0 || m_opcode > 0xd3)
            && m_opcode != 0xf6 && m_opcode != 0xf7 && m_opcode != 0xfe)
            read_flow();
        else
            read_one_byte();
        return m_step;
    }

private:
    using Kind = Step::Kind;

    void writes(uint8_t name) { m_step.written |= name < 16 ? 1u << name : 0; }
    void writes_operand()
    {
        if (m_has_register)
            writes(m_rm);
    }
    bool has_prefix(uint8_t prefix) const { return m_instruction.prefixes & prefix; }

    // to = to <operation> source, or a comparison
    void combine(Kind kind, uint8_t to, bool source_is_operand, uint8_t source)
    {
        m_step.kind = kind;
        m_step.size = m_size;
        if (kind == Kind::Compare)
            m_step.from = to;
        else {
            m_step.to = m_step.from = to;
            writes(to);
        }
        if (source_is_operand)
            m_step.second = m_has_register ? m_rm : Step::no;
        else
            m_step.second = source;
    }

    // The operand goes to a register.
    void load(uint8_t size)
    {
        m_step.kind = m_has_register ? Kind::Move : Kind::Load;
        m_step.size = size;
        m_step.to = m_reg;
        m_step.from = m_has_register ? m_rm : Step::no;
        writes(m_reg);
    }

    void set_constant(uint8_t to, int64_t value)
    {
        m_step.kind = Kind::Constant;
        m_step.to = to;
        m_step.value = value;
        writes(to);
    }
    int64_t constant() const
    {
        return m_instruction.is_wide ? m_instruction.immediate : static_cast<uint32_t>(m_instruction.immediate);
    }

    void go_to_target(Kind kind)
    {
        m_step.kind = kind;
        m_step.value = static_cast<int64_t>(m_instruction.target(m_at));
    }

    void read_vector();
    void read_two_byte();
    void read_arithmetic();
    void read_with_register_in_opcode();
    void read_flow();
    void read_one_byte();

    const x86::Instruction& m_instruction;
    uint32_t m_at;
    uint8_t m_opcode;
    uint8_t m_reg;
    uint8_t m_rm;
    bool m_has_register;
    uint8_t m_size;
    Step m_step;
};

void StepOfX86::read_vector()
{
    using x86::Map;
    const bool is_two = m_instruction.map == Map::TwoByte;
    const bool is_general = m_instruction.map == Map::Three38 && m_opcode >= 0xf0;
    if (is_general
        || (is_two
            && (m_opcode == 0x2c || m_opcode == 0x2d || m_opcode == 0x50 || m_opcode == 0xd7 || m_opcode == 0xc5)))
        writes(m_reg);
    if (is_general || (is_two && m_opcode == 0x7e && !has_prefix(x86::Instruction::repe))
        || (m_instruction.map == Map::Three3A && m_opcode >= 0x14 && m_opcode <= 0x17))
        writes_operand();
    if (m_instruction.map == Map::Three3A && m_opcode == 0xf0)
        writes(m_reg);
}

void StepOfX86::read_two_byte()
{
    if (m_instruction.is_conditional_jump()) {
        go_to_target(Kind::Branch);
        return;
    }
    if ((m_opcode >= 0x40 && m_opcode <= 0x4f) || (m_opcode >= 0xbc && m_opcode <= 0xbf)) {
        writes(m_reg);
        return;
    }
    if (m_opcode >= 0x90 && m_opcode <= 0x9f) {
        writes_operand();
        return;
    }
    if (m_opcode >= 0xc8 && m_opcode <= 0xcf) {
        writes(m_instruction.low_register());
        return;
    }
    switch (m_opcode) {
    case 0x0b:
        m_step.kind = Kind::End;
        break;
    case 0xb6: case 0xb7:
        load(m_opcode == 0xb6 ? 1 : 2);
        break;
    case 0x2c: case 0x2d: case 0x50: case 0xaf: case 0xb8: case 0xc5: case 0xd7:
        writes(m_reg);
        break;
    case 0xa4: case 0xa5: case 0xab: case 0xac: case 0xad: case 0xb3: case 0xbb:
        writes_operand();
        break;
    case 0xba:
        if (m_instruction.extension() > 4)
            writes_operand();
        break;
    case 0x7e:
        if (!has_prefix(x86::Instruction::repe))
            writes_operand();
        break;
    case 0xb0: case 0xb1:
        writes(x86::rax);
        writes_operand();
        break;
    case 0xc0: case 0xc1:
        writes(m_reg);
        writes_operand();
        break;
    case 0xa2:
        m_step.written = 1 << x86::rax | 1 << x86::rcx | 1 << x86::rdx | 1 << x86::rbx;
        break;
    case 0x31: case 0x01:
        m_step.written = 1 << x86::rax | 1 << x86::rcx | 1 << x86::rdx;
        break;
    case 0x05:
        m_step.written = 1 << x86::rax | 1 << x86::rcx | 1 << x86::r11;
        break;
    default:
        break;
    }
}

void StepOfX86::read_arithmetic()
{
    static constexpr std::array<Kind, 8> kinds {
        Kind::Add, Kind::Combine, Kind::Combine, Kind::Combine,
        Kind::Combine, Kind::Combine, Kind::Combine, Kind::Compare,
    };
    constexpr unsigned exclusive_or = 6;
    const Kind kind = kinds[m_opcode >> 3];
    const unsigned form = m_opcode & 7;
    if (form >= 4) {
        combine(kind, x86::rax, false, Step::no);
        m_step.has_value = true;
        m_step.value = m_instruction.immediate;
    } else if (m_opcode >> 3 == exclusive_or && form & 1 && m_has_register && m_reg == m_rm) {
        set_constant(m_reg, 0);
    } else if (form >= 2)
        combine(kind, m_reg, true, Step::no);
    else if (m_has_register)
        combine(kind, m_rm, false, m_reg);
    else if (kind == Kind::Compare) {
        m_step.kind = kind;
        m_step.from = m_reg;
    }
    if (!(form & 1))
        m_step.size = 1;
}

void StepOfX86::read_with_register_in_opcode()
{
    const uint8_t low = m_instruction.low_register();
    switch (m_opcode >> 3) {
    case 0x50 >> 3:
        m_step.kind = Kind::Push;
        m_step.from = low;
        break;
    case 0x58 >> 3: case 0xb0 >> 3:
        writes(low);
        break;
    case 0x70 >> 3: case 0x78 >> 3:
        go_to_target(Kind::Branch);
        break;
    case 0x90 >> 3:
        if (low != x86::rax) {
            m_step.kind = Kind::Swap;
            m_step.to = x86::rax;
            m_step.from = low;
            writes(x86::rax);
            writes(low);
        }
        break;
    case 0xb8 >> 3:
        set_constant(low, constant());
        break;
    default:
        break;
    }
}

void StepOfX86::read_flow()
{
    switch (m_opcode) {
    case 0xc2: case 0xc3:
        m_step.kind = Kind::End;
        m_step.is_return = true;
        break;
    case 0xc9:
        writes(x86::rbp);
        break;
    case 0xcc:
        m_step.kind = Kind::End;
        break;
    case 0xd6: // no instruction in this mode; the compiler puts it behind calls that never return
    case 0xf4:
        m_step.kind = Kind::End;
        m_step.is_padding = true;
        break;
    case 0xe8:
        go_to_target(Kind::Call);
        break;
    case 0xe9: case 0xeb:
        go_to_target(Kind::Jump);
        break;
    case 0xff:
        if (m_instruction.extension() < 2)
            writes_operand();
        else if (m_instruction.is_indirect_call() || m_instruction.is_indirect_jump()) {
            m_step.kind = m_instruction.is_indirect_call() ? Kind::CallIndirect : Kind::JumpIndirect;
            m_step.from = m_has_register ? m_rm : Step::no;
        }
        break;
    default:
        break;
    }
}

void StepOfX86::read_one_byte()
{
    const unsigned extension = m_instruction.extension();
    switch (m_opcode) {
    case 0x63:
        load(4);
        break;
    case 0x69: case 0x6b:
        writes(m_reg);
        if (m_has_register) {
            m_step.kind = Kind::Multiply;
            m_step.to = m_reg;
            m_step.from = m_rm;
            m_step.value = m_instruction.immediate;
        }
        break;
    case 0x80: case 0x81: case 0x83: {
        constexpr unsigned addition = 0;
        constexpr unsigned comparison = 7;
        if (m_has_register) {
            combine(extension == comparison ? Kind::Compare : extension == addition ? Kind::Add : Kind::Combine, m_rm, false,
                Step::no);
        } else if (extension == comparison)
            m_step.kind = Kind::Compare;
        m_step.has_value = true;
        m_step.value = m_instruction.immediate;
        m_step.size = m_opcode == 0x80 ? 1 : m_size;
        break;
    }
    case 0x86: case 0x87:
        writes(m_reg);
        writes_operand();
        if (m_has_register && m_instruction.is_wide) {
            m_step.kind = Kind::Swap;
            m_step.to = m_reg;
            m_step.from = m_rm;
        }
        break;
    case 0x89:
        m_step.size = m_size;
        m_step.kind = m_has_register ? Kind::Move : Kind::Store;
        m_step.from = m_reg;
        if (m_has_register) {
            m_step.to = m_rm;
            writes(m_rm);
        }
        break;
    case 0x8b:
        load(m_size);
        break;
    case 0x8a:
        writes(m_reg);
        break;
    case 0x8d:
        // The compiler makes small numbers of the base of the cage, which is a multiple of 4 GB.
        if (!m_instruction.is_wide && m_step.base == x86::r14 && m_step.index == Step::no) {
            m_step.has_memory = false;
            m_step.base = Step::no;
            set_constant(m_reg, static_cast<uint32_t>(m_step.displacement));
            break;
        }
        m_step.kind = Kind::Address;
        m_step.to = m_reg;
        writes(m_reg);
        break;
    case 0x88: case 0x8f: case 0xc0: case 0xc6: case 0xd0: case 0xd1: case 0xd2: case 0xd3: case 0xfe:
        writes_operand();
        break;
    case 0xc1:
        writes_operand();
        if (m_has_register && extension == 4) {
            m_step.kind = Kind::Multiply;
            m_step.to = m_step.from = m_rm;
            m_step.value = int64_t { 1 } << (m_instruction.immediate & (m_instruction.is_wide ? 63 : 31));
        }
        break;
    case 0xc7:
        if (m_has_register)
            set_constant(m_rm, constant());
        break;
    case 0x99:
        writes(x86::rdx);
        break;
    case 0x9f: case 0xa0: case 0xa1: case 0xac: case 0xad:
        writes(x86::rax);
        break;
    case 0xa4: case 0xa5: case 0xa6: case 0xa7:
        m_step.written = 1 << x86::rcx | 1 << x86::rsi | 1 << x86::rdi;
        break;
    case 0xaa: case 0xab: case 0xae: case 0xaf:
        m_step.written = 1 << x86::rcx | 1 << x86::rdi;
        break;
    case 0xf6: case 0xf7:
        if (extension >= 4)
            m_step.written = 1 << x86::rax | 1 << x86::rdx;
        else if (extension >= 2)
            writes_operand();
        break;
    default:
        break;
    }
}

Step step_of(const arm64::Instruction& instruction, uint32_t at)
{
    using Kind = Step::Kind;
    using arm64::Operation;
    auto general = [](uint8_t reg) { return reg < arm64::sp_or_zero ? reg : Step::no; };
    Step step;
    step.length = 4;
    step.is_wide = instruction.is_wide;
    step.written = instruction.written;
    step.to = general(instruction.destination);
    step.from = general(instruction.first);
    const bool compares = instruction.is_comparison();
    auto combine = [&](Kind kind) {
        step.kind = compares ? Kind::Compare : kind;
        step.size = instruction.is_wide ? 8 : 4;
    };
    auto set_memory = [&](uint8_t base, uint8_t index, unsigned shift, int64_t displacement) {
        step.has_memory = true;
        // The frame is of no interest, but it is not nothing.
        step.base = base;
        step.index = general(index);
        step.scale = static_cast<uint8_t>(shift < 8 ? 1u << shift : 0);
        step.displacement = static_cast<int32_t>(displacement);
    };
    switch (instruction.operation) {
    case Operation::MoveConstant:
        step.kind = Kind::Constant;
        step.value = instruction.immediate;
        break;
    case Operation::MoveKeep:
        step.kind = Kind::Insert;
        step.scale = instruction.shift;
        step.value = instruction.immediate;
        break;
    case Operation::AddImmediate:
        if (compares) {
            step.kind = Kind::Compare;
            step.size = instruction.is_wide ? 8 : 4;
            step.has_value = true;
            step.value = -instruction.immediate;
        } else if (!instruction.immediate)
            step.kind = step.from == Step::no || step.to == Step::no ? Kind::Other : Kind::Move;
        else {
            step.kind = Kind::Address;
            set_memory(instruction.first, Step::no, 0, instruction.immediate);
        }
        break;
    case Operation::Add:
        if (instruction.sets_flags) {
            combine(Kind::Combine);
            step.second = general(instruction.second);
        } else {
            step.kind = Kind::Address;
            set_memory(instruction.first, instruction.second, instruction.shift, 0);
        }
        break;
    case Operation::Subtract: case Operation::And: case Operation::Xor:
        combine(Kind::Combine);
        step.second = instruction.shift ? Step::no : general(instruction.second);
        break;
    case Operation::Or:
        if (instruction.is_move()) {
            step.kind = instruction.second == arm64::sp_or_zero ? Kind::Constant : Kind::Move;
            step.from = general(instruction.second);
            step.size = instruction.is_wide ? 8 : 4;
        } else {
            combine(Kind::Combine);
            step.second = general(instruction.second);
        }
        break;
    case Operation::ShiftLeft:
        step.kind = Kind::Multiply;
        step.value = instruction.shift < 32 ? int64_t { 1 } << instruction.shift : 0;
        break;
    case Operation::MultiplyAdd:
        step.kind = Kind::MultiplyAdd;
        step.second = general(instruction.second);
        step.third = general(instruction.third);
        break;
    case Operation::Load: case Operation::Store:
        set_memory(instruction.first, instruction.index, instruction.shift, instruction.immediate);
        step.size = instruction.size;
        step.from = Step::no;
        if (instruction.is_vector || instruction.is_pair)
            step.to = Step::no;
        else if (instruction.operation == Operation::Load)
            step.kind = Kind::Load;
        else {
            step.kind = Kind::Store;
            step.from = step.to;
            step.to = Step::no;
        }
        break;
    case Operation::Jump: case Operation::Call: case Operation::ConditionalJump:
        step.kind = instruction.operation == Operation::Jump ? Kind::Jump
            : instruction.operation == Operation::Call       ? Kind::Call
                                                             : Kind::Branch;
        step.value = static_cast<int64_t>(instruction.target(at));
        step.written = 0;
        break;
    case Operation::JumpToRegister: case Operation::CallRegister:
        step.kind = instruction.operation == Operation::JumpToRegister ? Kind::JumpIndirect : Kind::CallIndirect;
        step.written = 0;
        break;
    case Operation::Return:
        step.kind = Kind::End;
        step.is_return = true;
        break;
    case Operation::Trap:
        step.kind = Kind::End;
        step.is_padding = true;
        break;
    default:
        break;
    }
    return step;
}

void note(std::vector<NumberUses::Use>& uses, NumberUses::Use use)
{
    if (std::ranges::find(uses, use) == uses.end())
        uses.push_back(use);
}

// What an address says about the number in it.
void note_address(
    const Value& base, const Value& index, uint32_t scale, int32_t displacement, bool is_access, NumberUses& result)
{
    using Kind = Value::Kind;
    const Value sum = RegisterValues::address(base, index, scale, displacement);
    if (sum.kind == Kind::NumberInInstance)
        note(result.uses, { sum.offset, sum.multiplier, true, is_access, 0 });
    if (index.is_number() && base.kind == Kind::Field)
        note(result.uses, { base.offset, index.multiplier * scale, false, is_access, base.depth });
    if (base.is_number() && index.kind == Kind::Field && scale == 1)
        note(result.uses, { index.offset, base.multiplier, false, is_access, index.depth });
}

} // namespace

bool CodeReader::read(uint32_t at, Step& step) const
{
    if (at >= m_code.size())
        return false;
    if (m_is_x86) {
        x86::Instruction instruction;
        if (!x86::decode(m_code.subspan(at), instruction))
            return false;
        step = StepOfX86(instruction, at).step();
        return true;
    }
    if (at % 4 || m_code.size() - at < 4)
        return false;
    uint32_t word;
    std::memcpy(&word, m_code.data() + at, 4);
    step = step_of(arm64::decode(word), at);
    return true;
}

void RegisterValues::clear()
{
    m_values = {};
    m_values[m_instance] = { .kind = Value::Kind::Instance };
}

void RegisterValues::apply(const Step& step)
{
    if (step.kind == Step::Kind::Swap) {
        std::swap(m_values[step.to % size()], m_values[step.from % size()]);
        return;
    }
    const Value value = result_of(step);
    for (unsigned written = step.written; written; written &= written - 1)
        m_values[static_cast<unsigned>(std::countr_zero(written))] = {};
    if (step.to < size() && step.written >> step.to & 1)
        m_values[step.to] = value;
}

void RegisterValues::forget_all_but_numbers()
{
    for (Value& value : m_values) {
        if (!value.is_number() && value.kind != Value::Kind::Instance)
            value = {};
    }
}

Value RegisterValues::address(const Value& base, const Value& index, uint32_t scale, int32_t displacement)
{
    using Kind = Value::Kind;
    if (index.kind == Kind::Unknown) {
        Value result = base;
        if (base.kind == Kind::Instance || base.kind == Kind::Number || base.kind == Kind::NumberInInstance) {
            result.offset = sum(base.offset, displacement);
            return result;
        }
        return displacement ? Value {} : base;
    }
    if (index.is_number()) {
        const uint32_t multiplier = index.multiplier * scale;
        if (base.kind == Kind::Instance)
            return {
                .kind = Kind::NumberInInstance, .multiplier = multiplier, .offset = sum(base.offset, displacement)
            };
        if (base.is_number())
            return { .kind = Kind::Number,
                .multiplier = base.multiplier + multiplier,
                .offset = sum(base.offset, displacement) };
    }
    if (index.kind == Kind::Instance && scale == 1 && base.is_number())
        return {
            .kind = Kind::NumberInInstance, .multiplier = base.multiplier, .offset = sum(index.offset, displacement)
        };
    return {};
}

Value RegisterValues::second_operand(const Step& step) const
{
    const Value base = get(step.base);
    if (step.has_memory && base.kind == Value::Kind::Instance && step.index == Step::no)
        return { .kind = Value::Kind::Field, .offset = sum(base.offset, step.displacement) };
    return get(step.second);
}

std::optional<uint32_t> RegisterValues::entry_at(uint64_t offset) const
{
    return offset % 8 || offset / 8 >= m_entries ? std::nullopt : std::optional(static_cast<uint32_t>(offset / 8));
}

Value RegisterValues::entry_or_unknown(Value::Kind kind, uint64_t offset) const
{
    std::optional<uint32_t> entry = entry_at(offset);
    return entry ? Value { .kind = kind, .offset = static_cast<int32_t>(*entry) } : Value {};
}

Value RegisterValues::result_of(const Step& step) const
{
    using Kind = Value::Kind;
    const Value base = get(step.base);
    const Value index = get(step.index);
    const Value first = get(step.from);
    switch (step.kind) {
    case Step::Kind::Move:
        return first;
    case Step::Kind::Constant:
        return { .kind = Kind::Constant, .constant = static_cast<uint64_t>(step.value) };
    case Step::Kind::Insert: {
        Value value = get(step.to);
        if (value.kind != Kind::Constant)
            return {};
        value.constant = (value.constant & ~(uint64_t { 0xffff } << step.scale)) | static_cast<uint64_t>(step.value);
        return value;
    }
    case Step::Kind::Load:
        if (base.kind == Kind::Instance && step.index == Step::no)
            return { .kind = Kind::Field, .offset = sum(base.offset, step.displacement) };
        if (base.is_table() && step.index == Step::no)
            return entry_or_unknown(Kind::TableEntry, static_cast<uint32_t>(step.displacement));
        if (base.is_table() && index.kind == Kind::Constant && step.scale == 1)
            return entry_or_unknown(Kind::TableEntry, index.constant);
        if (base.kind == Kind::Field && step.index == Step::no) {
            Value value = base;
            value.depth = static_cast<uint8_t>(std::min(base.depth + 1, 8));
            return value;
        }
        return {};
    case Step::Kind::Address:
        return address(base, index, step.scale, step.displacement);
    case Step::Kind::Multiply: {
        if (!first.is_number() || step.value <= 0 || step.value >= 1 << 16)
            return {};
        Value value = first;
        value.multiplier *= static_cast<uint32_t>(step.value);
        value.offset = 0;
        return value;
    }
    case Step::Kind::MultiplyAdd: {
        Value product = first;
        Value factor = get(step.second);
        if (factor.is_number())
            std::swap(product, factor);
        if (!product.is_number() || factor.kind != Kind::Constant || factor.constant >= 1 << 16)
            return {};
        product.multiplier *= static_cast<uint32_t>(factor.constant);
        return step.third == Step::no ? product : address(get(step.third), product, 1, 0);
    }
    case Step::Kind::Add: {
        if (step.has_value)
            return address(first, {}, 1, static_cast<int32_t>(step.value));
        const Value second = second_operand(step);
        if (first.kind == Kind::Constant && second.is_table())
            return entry_or_unknown(Kind::TableEntryPlace, first.constant);
        return second.kind != Kind::Unknown ? address(first, second, 1, 0) : Value {};
    }
    default:
        return {};
    }
}

std::optional<uint32_t> RegisterValues::entry_called_by(const Step& step) const
{
    using Kind = Value::Kind;
    if (!step.has_memory) {
        const Value target = get(step.from);
        return target.kind == Kind::TableEntry ? std::optional(static_cast<uint32_t>(target.offset)) : std::nullopt;
    }
    const Value base = get(step.base);
    const Value index = get(step.index);
    const uint32_t displacement = static_cast<uint32_t>(step.displacement);
    if (step.index == Step::no) {
        if (base.kind == Kind::TableEntryPlace && !displacement)
            return static_cast<uint32_t>(base.offset);
        return base.is_table() ? entry_at(displacement) : std::nullopt;
    }
    if (step.scale != 1)
        return std::nullopt;
    if (base.is_table() && index.kind == Kind::Constant)
        return entry_at(index.constant + displacement);
    return index.is_table() && base.kind == Kind::Constant ? entry_at(base.constant + displacement) : std::nullopt;
}

NumberUses NumberTrace::run(uint32_t entry, uint8_t number_register, unsigned most_steps)
{
    NumberUses result;
    ++m_run;
    RegisterValues start(m_code, m_entries);
    start.set(number_register, { .kind = Value::Kind::Number, .multiplier = 1 });
    std::deque<Path> paths { { entry, start } };
    unsigned steps = 0;
    for (unsigned count = 0; !paths.empty() && count < most_paths && steps < most_steps; ++count) {
        Path path = std::move(paths.front());
        paths.pop_front();
        follow(path, paths, steps, most_steps, result);
    }
    return result;
}

bool NumberTrace::visit(uint32_t at, uint32_t registers)
{
    const uint64_t key = uint64_t { registers } << 32 | at;
    for (size_t slot = key * 0x9e3779b97f4a7c15 >> (64 - bits_of_seen);; slot = (slot + 1) % size_of_seen) {
        if (m_seen[slot].run != m_run) {
            m_seen[slot] = { key, m_run };
            return true;
        }
        if (m_seen[slot].key == key)
            return false;
    }
}

bool NumberTrace::is_compared_with_pushed(uint32_t at, uint8_t pushed) const
{
    Step step;
    for (unsigned count = 0; count < 5 && m_code.read(at, step); ++count, at += step.length) {
        if (step.kind == Step::Kind::Compare && step.from == pushed && step.has_memory && step.base == m_code.stack())
            return true;
    }
    return false;
}

void NumberTrace::note_step(const Step& step, uint32_t next, const RegisterValues& registers, NumberUses& result) const
{
    using Kind = Step::Kind;
    const Value base = registers.get(step.base);
    const Value index = registers.get(step.index);
    const Value first = registers.get(step.from);
    if (step.has_memory)
        note_address(base, index, step.scale, step.displacement, step.kind != Kind::Address, result);
    switch (step.kind) {
    case Kind::MultiplyAdd: {
        Step product = step;
        product.third = Step::no;
        if (step.third != Step::no)
            note_address(registers.get(step.third), registers.result_of(product), 1, 0, false, result);
        break;
    }
    case Kind::Add: {
        const Value second = registers.second_operand(step);
        note_address(first, second, 1, 0, false, result);
        // Its hash is what a name is looked up by.
        result.is_checked_for_width |= second.is_plain_number();
        break;
    }
    case Kind::Compare:
        result.is_checked_for_width |=
            first.is_plain_number() && step.has_value && (static_cast<uint32_t>(step.value) | 1) == 0xffff;
        result.is_compared_with_header |= first.is_plain_number() && step.has_memory && step.size == 2;
        break;
    case Kind::Push:
        result.is_compared_with_stack |= first.is_plain_number() && is_compared_with_pushed(next, step.from);
        break;
    case Kind::CallIndirect:
    case Kind::JumpIndirect:
        if (std::optional<uint32_t> entry = registers.entry_called_by(step)) {
            NumberUses::Operation operation { *entry, 0 };
            for (uint8_t reg = 0; reg < RegisterValues::size(); ++reg)
                operation.registers |= registers.get(reg).is_plain_number() ? 1u << reg : 0;
            if (operation.registers && std::ranges::find(result.operations, operation) == result.operations.end())
                result.operations.push_back(operation);
        }
        break;
    default:
        break;
    }
}

void NumberTrace::follow(Path& path, std::deque<Path>& paths, unsigned& steps, unsigned most_steps, NumberUses& result)
{
    using Kind = Step::Kind;
    RegisterValues& registers = path.registers;
    uint32_t at = path.at;
    while (steps < most_steps) {
        uint32_t holders = 0;
        bool is_alive = false;
        for (uint8_t reg = 0; reg < RegisterValues::size(); ++reg) {
            const Value value = registers.get(reg);
            holders |= value.is_plain_number() ? 1u << reg : 0;
            is_alive |= value.is_number() || value.kind == Value::Kind::NumberInInstance;
        }
        if (!is_alive || !visit(at, holders))
            return;
        ++steps;
        Step step;
        if (!m_code.read(at, step))
            return;
        const uint32_t next = at + step.length;
        note_step(step, next, registers, result);
        switch (step.kind) {
        case Kind::Jump:
            at = static_cast<uint32_t>(step.value);
            continue;
        case Kind::Branch:
            paths.push_back({ static_cast<uint32_t>(step.value), registers });
            break;
        case Kind::Call:
            paths.push_back({ static_cast<uint32_t>(step.value), registers });
            registers.forget_all_but_numbers();
            break;
        case Kind::JumpIndirect:
        case Kind::CallIndirect:
        case Kind::End:
            return;
        default:
            registers.apply(step);
            break;
        }
        at = next;
    }
}

} // namespace bunaot

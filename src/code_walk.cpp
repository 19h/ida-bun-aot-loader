#include "code_walk.hpp"

#include <algorithm>
#include <bit>
#include <limits>

namespace bunaot::walk {

namespace {

using x86::Instruction;

// From the number in the instruction.
constexpr Condition condition_of_x86(unsigned number)
{
    return number == 2 ? Condition::Below
        : number == 3  ? Condition::NotBelow
        : number == 4  ? Condition::Equal
        : number == 5  ? Condition::NotEqual
        : number == 6  ? Condition::NotAbove
        : number == 7  ? Condition::Above
                       : Condition::Other;
}
constexpr Condition condition_of_arm64(unsigned number)
{
    return number == 0 ? Condition::Equal
        : number == 1  ? Condition::NotEqual
        : number == 2  ? Condition::NotBelow
        : number == 3  ? Condition::Below
        : number == 9  ? Condition::NotAbove
        : number == 8  ? Condition::Above
                       : Condition::Other;
}

// Registers that an instruction changes which the switch of from_x86() has nothing better for.
uint32_t written_by(const x86::Instruction& instruction)
{
    using x86::Map;
    const uint8_t code = instruction.opcode;
    const uint32_t reg = bit_of(instruction.reg);
    const uint32_t rm = instruction.has_modrm && instruction.mod == 3 ? bit_of(instruction.rm) : 0;
    const bool is_vector = instruction.vector != Instruction::Vector::None;
    if (is_vector) {
        // vmovd, vmovq to a general register; vpextr; the BMI instructions, whose third operand is not decoded.
        if (instruction.map == Map::TwoByte)
            return code == 0x7e                                                                ? rm
                : code == 0x2c || code == 0x2d || code == 0x50 || code == 0xd7 || code == 0xc5 ? reg
                                                                                               : 0;
        if (instruction.map == Map::Three3A)
            return code >= 0x14 && code <= 0x17 ? rm : code == 0xf0 ? reg : 0;
        return code >= 0xf0 ? ~0u : 0;
    }
    switch (instruction.map) {
    case Map::OneByte:
        if (code < 0x40) {
            if ((code & 7) >= 6 || code >> 3 == 7)
                return 0;
            return (code & 7) >= 4 ? 1u << x86::rax : code & 2 ? reg : rm;
        }
        if (code >= 0x50 && code <= 0x57)
            return 0;
        if ((code >= 0x58 && code <= 0x5f) || (code >= 0xb0 && code <= 0xbf))
            return bit_of(instruction.low_register());
        if (code >= 0x91 && code <= 0x97)
            return bit_of(instruction.low_register()) | 1u << x86::rax;
        switch (code) {
        case 0x63: case 0x69: case 0x6b: case 0x8a: case 0x8b: case 0x8d: return reg;
        case 0x80: case 0x81: case 0x83: return instruction.extension() == 7 ? 0 : rm;
        case 0x84:
        case 0x85:
        case 0xa8:
        case 0xa9:
        case 0x90:
        case 0x9b:
        case 0x68:
        case 0x6a:
        case 0xcc:
        case 0xf4:
            return 0;
        case 0x86: case 0x87: return reg | rm;
        case 0x98: return 1u << x86::rax;
        case 0x99: return 1u << x86::rdx;
        case 0xa4: case 0xa5: return 1u << x86::rcx | 1u << x86::rsi | 1u << x86::rdi;
        case 0xaa: case 0xab: return 1u << x86::rcx | 1u << x86::rdi;
        case 0xf6: case 0xf7:
            return instruction.extension() < 2 ? 0 : instruction.extension() < 4 ? rm : 1u << x86::rax | 1u << x86::rdx;
        case 0xff: case 0xfe: return instruction.extension() < 2 ? rm : 0;
        case 0xc9: return 1u << x86::rsp | 1u << x86::rbp;
        default: return rm;
        }
    case Map::TwoByte:
        if ((code & 0xf0) == 0x40 || code == 0xaf || (code >= 0xb6 && code <= 0xb8) || (code >= 0xbc && code <= 0xbf))
            return reg;
        if ((code & 0xf0) == 0x90)
            return rm;
        if (code >= 0xc8 && code <= 0xcf)
            return bit_of(instruction.low_register());
        switch (code) {
        case 0x2c: case 0x2d: case 0x50: case 0xd7: case 0xc5: return reg;
        case 0x7e: return instruction.prefixes & Instruction::repe ? 0 : rm;
        case 0xa4: case 0xa5: case 0xab: case 0xac: case 0xad: case 0xb3: case 0xbb: return rm;
        case 0xba: return instruction.extension() == 4 ? 0 : rm;
        case 0xb0: case 0xb1: return rm | 1u << x86::rax;
        case 0xc0: case 0xc1: return rm | reg;
        case 0xc7: return 1u << x86::rax | 1u << x86::rdx;
        case 0xa2: return 1u << x86::rax | 1u << x86::rbx | 1u << x86::rcx | 1u << x86::rdx;
        case 0x31: return 1u << x86::rax | 1u << x86::rdx;
        default: return 0;
        }
    case Map::Three38:
        return code >= 0xf0 ? reg : 0;
    case Map::Three3A:
        return code >= 0x14 && code <= 0x17 ? rm : 0;
    }
    return 0;
}

uint8_t width_of(const Instruction& instruction)
{
    return instruction.is_wide ? 8 : instruction.prefixes & Instruction::operand_size ? 2 : 4;
}
int64_t constant_of(const Instruction& instruction, uint8_t width)
{
    return width >= 8 ? instruction.immediate : instruction.immediate & ((int64_t { 1 } << 8 * width) - 1);
}
uint8_t register_in_rm(const Instruction& instruction)
{
    return instruction.has_memory() ? no_register : static_cast<uint8_t>(instruction.rm);
}

Memory memory_of(const Instruction& instruction, uint32_t at)
{
    if (!instruction.has_memory())
        return {};
    Memory memory;
    memory.is_used = true;
    memory.base = instruction.base;
    memory.index = instruction.index;
    memory.scale = instruction.scale ? instruction.scale : 1;
    memory.width = static_cast<uint8_t>(x86::width_of_memory(instruction));
    memory.number = x86::number_of_memory_operand(instruction).value_or(no_register);
    memory.displacement = instruction.displacement;
    if (instruction.is_rip_relative) {
        memory.is_place = true;
        memory.base = no_register;
        memory.displacement = static_cast<int64_t>(instruction.address(at));
    }
    return memory;
}

// The opcodes behind 0F.
void read_two_bytes(const Instruction& instruction, Step& step)
{
    const uint8_t code = instruction.opcode;
    const bool has_memory = instruction.has_memory();
    if (instruction.is_conditional_jump()) {
        step.action = Action::ConditionalJump;
        step.condition = condition_of_x86(code & 15);
        step.value = static_cast<int64_t>(instruction.target(step.at));
    } else if ((code & 0xf0) == 0x40 || (code & 0xf0) == 0x90) { // cmov and set
        step.condition = condition_of_x86(code & 15);
    } else if (code == 0x0b) {
        step.action = Action::Trap;
    } else if (has_memory && (code == 0x11 || code == 0x29 || code == 0x7f || code == 0xd6
                   || (code == 0x7e && !(instruction.prefixes & Instruction::repe)))) {
        step.action = Action::Store; // of a vector register
    } else if (code == 0xb6 || code == 0xb7 || code == 0xbe || code == 0xbf) { // movzx and movsx
        step.action = has_memory ? Action::Load : Action::Move;
        step.to = instruction.reg;
        if (!has_memory)
            step.from = instruction.rm;
        step.width = 4;
    }
}

// Arithmetic of a register with a constant.
void read_arithmetic(const Instruction& instruction, unsigned operation, uint8_t to, Step& step)
{
    if (operation == 0 || operation == 5) {
        if (width_of(instruction) < 4)
            return;
        step.action = Action::Address;
        step.to = to;
        step.memory = { .base = to, .displacement = operation ? -instruction.immediate : instruction.immediate };
    } else if (operation == 1 || operation == 4) {
        step.action = operation == 1 ? Action::Or : Action::And;
        step.to = step.from = to;
    }
}

// The opcodes below 40: arithmetic in all its forms.
void read_arithmetic(const Instruction& instruction, Step& step)
{
    const uint8_t code = instruction.opcode;
    const bool has_memory = instruction.has_memory();
    const uint8_t general = width_of(instruction);
    const unsigned operation = code >> 3;
    const bool is_byte = !(code & 1);
    step.width = is_byte ? 1 : general;
    if ((code & 7) >= 4) { // with rax and a constant
        if (operation == 7) {
            step.action = Action::CompareConstant;
            step.to = x86::rax;
            step.value = constant_of(instruction, step.width);
            step.is_value_here = true;
        } else if (!is_byte)
            read_arithmetic(instruction, operation, x86::rax, step);
        return;
    }
    const bool is_load = code & 2;
    if (operation == 7) {
        step.action = Action::Compare;
        step.from = instruction.reg;
        step.to = register_in_rm(instruction);
        return;
    }
    if (!has_memory) {
        const uint8_t to = is_load ? instruction.reg : instruction.rm;
        const uint8_t from = is_load ? instruction.rm : instruction.reg;
        if ((operation == 6 || operation == 5) && to == from) {
            step.action = Action::Constant;
            step.to = to;
            step.value = 0;
        } else if (operation == 1 && !is_byte) {
            step.action = Action::Or;
            step.to = step.from = to;
            step.second = from;
        } else if (operation == 0 && general == 8) {
            step.action = Action::Address;
            step.to = to;
            step.memory = { .base = to, .index = from };
        }
    } else if (!is_load) {
        step.action = Action::Store;
    } else if ((operation == 0 || operation == 5) && !is_byte) {
        step.action = operation ? Action::SubtractMemory : Action::AddMemory;
        step.to = instruction.reg;
    }
}

void read_exchange_or_move(const Instruction& instruction, Step& step)
{
    const uint8_t code = instruction.opcode;
    const bool has_memory = instruction.has_memory();
    const uint8_t general = width_of(instruction);
    switch (code) {
    case 0x87:
        if (!has_memory && general == 8) {
            step.action = Action::Exchange;
            step.to = instruction.rm;
            step.from = instruction.reg;
        }
        break;
    case 0x91: case 0x92: case 0x93: case 0x94: case 0x95: case 0x96: case 0x97:
        if (general == 8) {
            step.action = Action::Exchange;
            step.to = x86::rax;
            step.from = instruction.low_register();
        }
        break;
    case 0x88: case 0x89:
        step.width = code == 0x88 ? 1 : general;
        if (has_memory) {
            step.action = Action::Store;
            step.from = instruction.reg;
        } else if (step.width >= 4) {
            step.action = Action::Move;
            step.to = instruction.rm;
            step.from = instruction.reg;
        }
        break;
    case 0x8b:
        if (general < 4)
            break;
        step.action = has_memory ? Action::Load : Action::Move;
        step.to = instruction.reg;
        step.from = register_in_rm(instruction);
        break;
    case 0x8d:
        if (general < 4)
            break;
        step.action = Action::Address;
        step.to = instruction.reg;
        break;
    case 0xb8: case 0xb9: case 0xba: case 0xbb: case 0xbc: case 0xbd: case 0xbe: case 0xbf:
        if (general < 4)
            break;
        step.action = Action::Constant;
        step.to = instruction.low_register();
        step.value = constant_of(instruction, step.width);
        step.is_value_here = true;
        break;
    case 0xc6: case 0xc7:
        step.width = code == 0xc6 ? 1 : general;
        step.value = constant_of(instruction, step.width);
        step.is_value_here = true;
        if (has_memory)
            step.action = Action::StoreConstant;
        else if (step.width >= 4) {
            step.action = Action::Constant;
            step.to = instruction.rm;
        }
        break;
    default:
        break;
    }
}

void read_jump_or_call(const Instruction& instruction, Step& step)
{
    const uint8_t code = instruction.opcode;
    const bool has_memory = instruction.has_memory();
    switch (code) {
    case 0xc2: case 0xc3:
        step.action = Action::Return;
        break;
    case 0xc9: // leave
        step.action = Action::Pop;
        step.to = step.from = x86::rbp;
        step.written = 1u << x86::rbp;
        break;
    case 0xcc: case 0xf4: case 0xd6:
        step.action = Action::Trap;
        break;
    case 0xe8: case 0xe9: case 0xeb:
        step.action = code == 0xe8 ? Action::Call : Action::Jump;
        step.value = static_cast<int64_t>(instruction.target(step.at));
        break;
    case 0xff:
        if (instruction.extension() == 2)
            step.action = Action::CallAway;
        else if (instruction.extension() == 4)
            step.action = Action::JumpAway;
        else if (instruction.extension() == 6)
            step.action = Action::Push;
        else if (instruction.extension() < 2 && has_memory)
            step.action = Action::Store;
        else if (instruction.extension() < 2 && width_of(instruction) >= 4) {
            step.action = Action::Address;
            step.to = instruction.rm;
            step.memory = { .base = instruction.rm, .displacement = instruction.extension() ? -1 : 1 };
            break;
        }
        if (step.action != Action::Other)
            step.from = register_in_rm(instruction);
        break;
    default:
        if (instruction.is_conditional_jump()) {
            step.action = Action::ConditionalJump;
            step.condition = condition_of_x86(code & 15);
            step.value = static_cast<int64_t>(instruction.target(step.at));
        }
        break;
    }
}

using Operation = arm64::Operation;
constexpr uint8_t arm64_zero = arm64::sp_or_zero;

// What a load or store adds to its base register, in the forms that write it.
int64_t change_of_base(uint32_t word, const arm64::Instruction& instruction)
{
    using arm64::detail::bits;
    using arm64::detail::signed_bits;
    if ((word & 0x3a000000) == 0x28000000)
        return bits(word, 23, 2) & 1 ? signed_bits(word, 15, 7) * instruction.size : 0;
    if ((word & 0x3b200000) == 0x38000000)
        return bits(word, 10, 2) & 1 ? signed_bits(word, 12, 9) : 0;
    return 0;
}

void compare_with(uint8_t first, int64_t value, Step& step)
{
    step.action = Action::CompareConstant;
    step.to = first;
    step.value = step.width == 4 ? value & 0xffffffff : value;
}

// Of one register of a load or store.
void set_register(Step& step, bool is_load, uint8_t reg)
{
    step.written = 0;
    if (reg == no_register || (is_load && reg == arm64_zero)) {
        step.action = is_load ? Action::Other : Action::Store;
        return;
    }
    step.action = is_load ? Action::Load : Action::Store;
    if (!is_load && reg == arm64_zero) {
        step.action = Action::StoreConstant;
        step.value = 0;
        return;
    }
    (is_load ? step.to : step.from) = reg;
    step.written = is_load ? bit_of(reg) : 0;
}

// Returns the number of steps.
unsigned read_load_or_store(uint32_t word, const arm64::Instruction& instruction, std::array<Step, 3>& steps)
{
    Step& step = steps[0];
    const bool is_load = instruction.operation == Operation::Load;
    step.width = instruction.size;
    if (instruction.first == no_register)
        return 1; // a prefetch
    step.memory = { .base = instruction.first,
        .index = instruction.index,
        .scale = static_cast<uint8_t>(1 << (instruction.shift & 7)),
        .width = instruction.size,
        .number = static_cast<uint8_t>(instruction.is_pair ? 2 : 1),
        .is_used = true,
        .displacement = instruction.immediate };
    const uint8_t base = instruction.first;
    const int64_t change = change_of_base(word, instruction);
    unsigned count = 1;
    const uint32_t others = instruction.is_pair ? 0 : instruction.written & ~(change ? bit_of(base) : 0);
    if (instruction.is_pair) {
        steps[1] = step;
        steps[1].memory.displacement += instruction.size;
        set_register(steps[1], is_load, instruction.second);
        count = 2;
    }
    set_register(step, is_load, instruction.destination);
    step.written |= others;
    if (change) {
        Step& move = steps[count++];
        move = {};
        move.at = step.at;
        move.next = step.next;
        move.action = Action::Address;
        move.to = base;
        move.written = bit_of(base);
        move.memory = { .base = base, .displacement = change };
    }
    return count;
}

void read_sum(const arm64::Instruction& instruction, Step& step)
{
    switch (instruction.operation) {
    case Operation::AddImmediate:
        if (instruction.is_comparison()) {
            compare_with(instruction.first, -instruction.immediate, step);
            step.is_value_here = true;
        } else {
            step.action = Action::Address;
            step.to = instruction.destination;
            step.memory = { .base = instruction.first, .number = 2, .displacement = instruction.immediate };
        }
        break;
    case Operation::Subtract:
        if (instruction.shift || instruction.has_extension)
            break;
        if (!instruction.is_comparison()) {
            step.action = Action::Subtract;
            step.to = instruction.destination;
            step.from = instruction.first;
            step.second = instruction.second;
            break;
        }
        if (instruction.second == arm64_zero) {
            compare_with(instruction.first, 0, step);
            break;
        }
        step.action = Action::Compare;
        step.to = instruction.first;
        step.from = instruction.second;
        break;
    case Operation::Add:
        if (instruction.sets_flags || !instruction.is_wide || instruction.shift > 3 || instruction.first == arm64_zero
            || instruction.second == arm64_zero)
            break;
        step.action = Action::Address;
        step.to = instruction.destination;
        step.memory = {
            .base = instruction.first, .index = instruction.second, .scale = static_cast<uint8_t>(1 << instruction.shift)
        };
        break;
    default:
        break;
    }
}

// What the decoder has no operation for.
void read_other(uint32_t word, const arm64::Instruction& instruction, Step& step)
{
    // lsr by 3 of 64 bits: what stores references in 32 bits.
    if ((word & 0xfffffc00) == 0xd343fc00) {
        step.action = Action::ShiftRight;
        step.to = instruction.destination;
        step.from = word >> 5 & 31;
        step.shift = 3;
        step.width = 8;
    } else if ((word & 0x7f800000) == 0x12000000 && instruction.immediate) { // and
        step.action = Action::And;
        step.to = instruction.destination;
        step.from = word >> 5 & 31;
        step.value = instruction.immediate;
    } else if ((word & 0x7fe00000) == 0x1a800000 || (word & 0x7fe00000) == 0x5a800000) { // csel and its relatives
        step.condition = condition_of_arm64(word >> 12 & 15);
    } else if ((word & 0xfffffc00) == 0x9e670000) { // fmov
        step.action = Action::ToDouble;
        step.from = word >> 5 & 31;
    }
}

} // namespace

Step from_x86(const x86::Instruction& instruction, uint32_t at)
{
    Step step;
    step.at = at;
    step.next = at + instruction.length;
    step.memory = memory_of(instruction, at);
    step.written = written_by(instruction);
    step.width = width_of(instruction);
    step.value = instruction.immediate;
    const uint8_t code = instruction.opcode;
    if (instruction.map == x86::Map::TwoByte && instruction.vector == Instruction::Vector::None) {
        read_two_bytes(instruction, step);
        return step;
    }
    if (instruction.map != x86::Map::OneByte)
        return step;
    if (code < 0x40 && (code & 7) < 6) {
        read_arithmetic(instruction, step);
        return step;
    }
    const bool has_memory = instruction.has_memory();
    const uint8_t general = step.width;
    switch (code) {
    case 0x50: case 0x51: case 0x52: case 0x53: case 0x54: case 0x55: case 0x56: case 0x57:
        step.action = Action::Push;
        step.from = instruction.low_register();
        step.width = 8;
        break;
    case 0x68: case 0x6a:
        step.action = Action::Push;
        break;
    case 0x58: case 0x59: case 0x5a: case 0x5b: case 0x5c: case 0x5d: case 0x5e: case 0x5f:
        step.action = Action::Pop;
        step.to = instruction.low_register();
        step.width = 8;
        break;
    case 0x80: case 0x81: case 0x83: {
        step.width = code == 0x80 ? 1 : general;
        const unsigned operation = instruction.extension();
        if (operation == 7) {
            step.action = Action::CompareConstant;
            step.to = register_in_rm(instruction);
            step.value = constant_of(instruction, step.width);
            step.is_value_here = true;
        } else if (has_memory)
            step.action = Action::Store;
        else if (code != 0x80)
            read_arithmetic(instruction, operation, instruction.rm, step);
        break;
    }
    case 0x84: case 0x85:
        step.is_bit_test = true;
        step.width = code == 0x84 ? 1 : general;
        if (has_memory) {
            // test memory, register: the register is the mask, often loaded with a constant before.
            step.action = Action::Compare;
            step.to = no_register;
            step.from = instruction.reg;
        } else if (instruction.reg == instruction.rm) {
            step.action = Action::CompareConstant;
            step.to = instruction.rm;
            step.value = 0;
        } else {
            step.action = Action::Compare;
            step.to = instruction.rm;
            step.from = instruction.reg;
        }
        break;
    case 0xa8: case 0xa9:
        step.action = Action::CompareConstant;
        step.width = code == 0xa8 ? 1 : general;
        step.to = x86::rax;
        step.value = constant_of(instruction, step.width);
        step.is_value_here = true;
        break;
    case 0xf6: case 0xf7: {
        if (instruction.extension() != 0)
            break;
        step.action = Action::CompareConstant;
        step.width = code == 0xf6 ? 1 : general;
        step.to = register_in_rm(instruction);
        step.value = constant_of(instruction, step.width);
        step.is_value_here = true;
        break;
    }
    case 0x63:
        if (has_memory) {
            step.action = Action::Load;
            step.to = instruction.reg;
            step.width = 4;
        } else {
            step.action = Action::Move;
            step.to = instruction.reg;
            step.from = instruction.rm;
            step.width = 4;
        }
        break;
    case 0x87:
    case 0x91: case 0x92: case 0x93: case 0x94: case 0x95: case 0x96: case 0x97:
    case 0x88: case 0x89:
    case 0x8b:
    case 0x8d:
    case 0xb8: case 0xb9: case 0xba: case 0xbb: case 0xbc: case 0xbd: case 0xbe: case 0xbf:
    case 0xc6: case 0xc7:
        read_exchange_or_move(instruction, step);
        break;
    case 0xc1: case 0xd1: {
        if (has_memory || general < 4)
            break;
        const unsigned operation = instruction.extension();
        if (operation != 4 && operation != 5)
            break;
        step.action = operation == 4 ? Action::ShiftLeft : Action::ShiftRight;
        step.to = step.from = instruction.rm;
        step.shift = code == 0xd1 ? 1 : static_cast<uint8_t>(instruction.immediate & 63);
        break;
    }
    default:
        read_jump_or_call(instruction, step);
        break;
    }
    return step;
}

unsigned from_arm64(uint32_t word, uint32_t at, uint64_t place_in_page, std::array<Step, 3>& steps)
{
    const arm64::Instruction instruction = arm64::decode(word);
    Step& step = steps[0];
    step = {};
    step.at = at;
    step.next = at + 4;
    step.written = instruction.written;
    step.width = instruction.is_wide ? 8 : 4;
    switch (instruction.operation) {
    case Operation::MoveConstant:
        step.action = Action::Constant;
        step.to = instruction.destination;
        step.value = instruction.immediate;
        step.is_value_here = true;
        break;
    case Operation::MoveKeep:
        step.action = Action::KeepBits;
        step.to = instruction.destination;
        step.value = instruction.immediate;
        step.shift = instruction.shift;
        break;
    case Operation::AddImmediate:
    case Operation::Subtract:
    case Operation::Add:
        read_sum(instruction, step);
        break;
    case Operation::And:
        if (instruction.is_comparison() && instruction.first == instruction.second && !instruction.shift)
            compare_with(instruction.first, 0, step);
        break;
    case Operation::Or:
        if (instruction.shift && (instruction.first == arm64_zero || instruction.second == arm64_zero))
            break;
        if (instruction.first == arm64_zero && instruction.second == arm64_zero) {
            step.action = Action::Constant;
            step.value = 0;
        } else if (instruction.first == arm64_zero) {
            step.action = Action::Move;
            step.from = instruction.second;
        } else {
            step.action = Action::Or;
            step.from = instruction.first;
            step.second = instruction.second;
            step.shift = instruction.shift;
        }
        step.to = instruction.destination;
        break;
    case Operation::ShiftLeft:
        step.action = Action::ShiftLeft;
        step.to = instruction.destination;
        step.from = instruction.first;
        step.shift = instruction.shift;
        break;
    case Operation::Address:
    case Operation::AddressOfPage:
        step.action = Action::Address;
        step.to = instruction.destination;
        step.memory.is_place = true;
        step.memory.displacement = instruction.immediate
            + (instruction.operation == Operation::Address ? int64_t { at }
                                                           : int64_t { at } - static_cast<int64_t>(place_in_page));
        break;
    case Operation::LoadLiteral:
        step.memory = { .width = instruction.size, .number = 1, .is_used = true, .is_place = true,
            .displacement = static_cast<int64_t>(instruction.target(at)) };
        if (instruction.destination != no_register) {
            step.action = Action::Load;
            step.to = instruction.destination;
        }
        break;
    case Operation::Load:
    case Operation::Store:
        return read_load_or_store(word, instruction, steps);
    case Operation::Jump:
    case Operation::Call:
        step.action = instruction.operation == Operation::Jump ? Action::Jump : Action::Call;
        step.value = static_cast<int64_t>(instruction.target(at));
        break;
    case Operation::ConditionalJump: {
        Step jump = step;
        jump.action = Action::ConditionalJump;
        jump.value = static_cast<int64_t>(instruction.target(at));
        if ((word & 0xff000010) == 0x54000000) {
            jump.condition = condition_of_arm64(word & 15);
        } else if ((word & 0x7e000000) == 0x34000000) {
            jump.condition = word >> 24 & 1 ? Condition::NotEqual : Condition::Equal;
            compare_with(instruction.first, 0, step);
            steps[1] = jump;
            return 2;
        }
        step = jump;
        break;
    }
    case Operation::JumpToRegister:
        step.action = Action::JumpAway;
        step.from = instruction.first;
        break;
    case Operation::CallRegister:
        step.action = Action::CallAway;
        step.from = instruction.first;
        break;
    case Operation::Return: step.action = Action::Return; break;
    case Operation::Trap: step.action = Action::Trap; break;
    case Operation::Other:
        read_other(word, instruction, step);
        break;
    default: break;
    }
    if (step.to == arm64_zero && step.action != Action::CompareConstant && step.action != Action::Compare
        && instruction.operation != Operation::AddImmediate)
        step.action = Action::Other;
    return 1;
}

unsigned Decoder::decode(uint32_t at, uint32_t end, std::array<Step, 3>& steps) const
{
    if (m_is_x86) {
        x86::Instruction instruction;
        if (at < end && x86::decode(m_code.subspan(at, std::min<uint32_t>(end - at, 16)), instruction)) {
            steps[0] = from_x86(instruction, at);
            return 1;
        }
        steps[0].next = at + 1;
        return 0;
    }
    if (at < end && end - at >= 4 && !(at % 4))
        return from_arm64(load_from<uint32_t>(m_code, at), at, (m_start + at) & 0xfff, steps);
    steps[0].next = at + 4 - at % 4;
    return 0;
}

void Tracker::enter()
{
    m_values.assign(2, {});
    m_values[unknown_computed].is_computed = true;
    m_has_shapes = false;
    state.slot_count = state.shape_count = state.next_slot = state.next_shape = 0;
    for (unsigned reg = 0; reg < most_registers; ++reg)
        state.registers[reg] = reg < m_registers ? add(Kind::Entry, reg) : 0;
    state.registers[m_instance] = add(Kind::Instance, 0);
    state.registers[m_cage] = add(Kind::Cage, 0);
    state.registers[m_stack] = add(Kind::Stack, 0);
    const uint32_t return_address = add(Kind::ReturnAddress, 0);
    if (m_stack == arm64_sp)
        state.registers[arm64::lr] = return_address;
    else
        store_in_slot(0, 8, return_address);
}

void Tracker::restart()
{
    for (unsigned reg = 0; reg < m_registers; ++reg) {
        if (reg != m_instance && reg != m_cage && reg != m_stack && reg != m_frame)
            state.registers[reg] = unknown;
    }
    state.slot_count = state.shape_count = state.next_slot = state.next_shape = 0;
}

uint32_t Tracker::object_of(const Memory& memory)
{
    if (memory.is_place || memory.base == no_register)
        return 0;
    if (memory.index == no_register)
        return in(memory.base).is(Kind::Cage) ? 0 : identity(memory.base);
    if (memory.scale == 8 && in(memory.base).is(Kind::Cage))
        return cell_of(identity(memory.index));
    return 0;
}

std::optional<int64_t> Tracker::place_in_instance(const Memory& memory) const
{
    if (memory.is_place || memory.base == no_register || memory.index != no_register
        || !in(memory.base).is(Kind::Instance))
        return std::nullopt;
    return in(memory.base).number + memory.displacement;
}

// The compiler can fold the slot offset into a load, add it to the table pointer
// first, or split it across several instructions. Index and pointer can occur in
// either order in an unscaled addition.
std::optional<uint32_t> Tracker::identifier_slot_offset(const Memory& memory) const
{
    if (!m_identifier_slots || memory.is_place || memory.base == no_register)
        return std::nullopt;
    const Value* base = &in(memory.base);
    const Value* index = &in(memory.index);
    if (memory.scale == 1 && base->is(Kind::Number) && memory.index != no_register)
        std::swap(base, index);
    int64_t offset = memory.displacement;
    if (base->is(Kind::IdentifierSlotAddress))
        offset += base->number;
    else if (!base->is(Kind::InstanceField) || base->number != *m_identifier_slots || base->width != 8)
        return std::nullopt;
    if (memory.index != no_register) {
        if (!index->is(Kind::Number) || static_cast<uint64_t>(index->number) > UINT32_MAX)
            return std::nullopt;
        offset += index->number * memory.scale;
    }
    return static_cast<uint64_t>(offset) <= UINT32_MAX ? std::optional(static_cast<uint32_t>(offset)) : std::nullopt;
}

std::optional<uint32_t> Tracker::compared_identifier(const Step& step) const
{
    if (!m_identifier_slots || step.action != Action::Compare || step.width != 8 || step.is_bit_test)
        return std::nullopt;
    // object/AOTCellFormat.cpp asserts that JSString::offsetOfValue() == 8.
    constexpr int64_t string_value = 8;
    auto can_be_cell = [&](const Value& base) {
        return base.is(Kind::Unknown) || base.is(Kind::Entry) || base.is(Kind::Loaded) || base.is(Kind::Property)
            || base.is(Kind::Object) || base.is(Kind::FreeCell)
            || (base.is(Kind::InstanceField) && base.width == 8 && base.number != *m_identifier_slots);
    };
    auto is_string_word = [&](const Value& value) {
        return value.is(Kind::Loaded) && value.width == 8 && !value.index && value.number == string_value
            && can_be_cell(this->value(value.of));
    };
    const Value& from = in(step.from);
    const Memory& memory = step.memory;
    if (memory.is_used) {
        if (from.is(Kind::IdentifierSlot) && !memory.is_place && memory.base != no_register
            && memory.displacement == string_value
            && (memory.index == no_register ? can_be_cell(in(memory.base)) : in(memory.base).is(Kind::Cage) && memory.scale == 8))
            return static_cast<uint32_t>(from.number);
        if (is_string_word(from)) {
            if (const auto offset = identifier_slot_offset(memory); offset && *offset % 8 == 0)
                return *offset / 8;
        }
    } else {
        const Value& to = in(step.to);
        if (from.is(Kind::IdentifierSlot) && is_string_word(to))
            return static_cast<uint32_t>(from.number);
        if (to.is(Kind::IdentifierSlot) && is_string_word(from))
            return static_cast<uint32_t>(to.number);
    }
    return std::nullopt;
}

uint32_t Tracker::cell_of(uint32_t identity)
{
    if (!identity)
        return 0;
    if (m_values[identity].is(Kind::Shifted))
        return m_values[identity].of;
    if (!m_values[identity].cell) {
        uint32_t cell = add_unknown();
        m_values[identity].cell = cell;
    }
    return m_values[identity].cell;
}

void Tracker::set_shape(State& where, uint32_t identity, uint32_t shape) const
{
    for (unsigned index = 0; index < where.shape_count; ++index) {
        if (where.shapes[index].value == identity) {
            where.shapes[index].shape = shape;
            return;
        }
    }
    if (where.shape_count < State::most_shapes)
        where.shapes[where.shape_count++] = { identity, shape };
    else {
        where.shapes[where.next_shape] = { identity, shape };
        where.next_shape = (where.next_shape + 1) % State::most_shapes;
    }
}

void Tracker::forget_registers(uint32_t kept)
{
    // What the callee gets the address of may be written.
    int64_t lowest = std::numeric_limits<int64_t>::max();
    for (unsigned reg = 0; reg < m_registers; ++reg) {
        if (m_arguments >> reg & 1 && m_values[state.registers[reg]].is(Kind::Stack))
            lowest = std::min(lowest, m_values[state.registers[reg]].number);
    }
    if (lowest != std::numeric_limits<int64_t>::max())
        erase_slots([&](const State::Slot& slot) { return slot.offset >= lowest && !is_saved(m_values[slot.value]); });
    for (unsigned reg = 0; reg < m_registers; ++reg) {
        if (!(kept >> reg & 1))
            state.registers[reg] = unknown;
    }
}

bool Tracker::unite(State& known, const State& other)
{
    bool has_changed = false;
    m_united.clear();
    // Different values that are the same kind of object are one of that kind afterwards.
    auto united = [&](uint32_t first, uint32_t second) {
        for (const United& pair : m_united) {
            if (pair.first == first && pair.second == second)
                return pair.result;
        }
        const uint32_t shape = shape_in(known, first);
        if (!shape || shape != shape_in(other, second))
            return uint32_t { 0 };
        const uint32_t result = add_unknown();
        if (m_values[first].shape == shape && m_values[second].shape == shape)
            m_values[result].shape = shape;
        m_united.push_back({ first, second, result, shape });
        return result;
    };
    for (unsigned reg = 0; reg < m_registers; ++reg) {
        uint32_t& first = known.registers[reg];
        const uint32_t second = other.registers[reg];
        if (first == second || m_values[first].same(m_values[second]))
            continue;
        has_changed |= !m_values[first].is(Kind::Unknown);
        const uint32_t result = united(first, second);
        first = result                                                         ? result
            : is_computed(m_values[first]) || is_computed(m_values[second]) ? unknown_computed
                                                                            : unknown;
    }
    for (unsigned index = 0; index < known.slot_count;) {
        State::Slot& slot = known.slots[index];
        const uint32_t second = value_of_slot(other, slot.offset);
        if (slot.value == second || (second && m_values[slot.value].same(m_values[second]))) {
            ++index;
            continue;
        }
        has_changed = true;
        if (const uint32_t result = second ? united(slot.value, second) : 0) {
            slot.value = result;
            ++index;
            continue;
        }
        slot = known.slots[--known.slot_count];
        known.next_slot = 0;
    }
    for (unsigned index = 0; index < known.shape_count;) {
        const State::Shape& fact = known.shapes[index];
        if (shape_in(other, fact.value) == fact.shape) {
            ++index;
            continue;
        }
        known.shapes[index] = known.shapes[--known.shape_count];
        known.next_shape = 0;
    }
    for (const United& pair : m_united) {
        if (!m_values[pair.result].shape)
            set_shape(known, pair.result, pair.shape);
    }
    return has_changed;
}

void Tracker::apply(const Step& step)
{
    if (step.action == Action::Exchange) {
        std::swap(state.registers[step.to], state.registers[step.from]);
        return;
    }
    const uint32_t result = result_of(step);
    for (uint32_t rest
        = step.written & ~bit_of(result ? step.to : no_register) & ((uint64_t { 1 } << m_registers) - 1);
        rest; rest &= rest - 1)
        state.registers[std::countr_zero(rest)] = step.action == Action::Load ? unknown : unknown_computed;
    if (result)
        set(step.to, result);
}

void Tracker::store_in_slot(int64_t offset, unsigned width, uint32_t value)
{
    if (offset != static_cast<int32_t>(offset))
        return;
    width = width ? width : 64;
    erase_slots([&](const State::Slot& slot) { return slot.offset < offset + width && slot.end() > offset; });
    if (!value || width != 8)
        return;
    const State::Slot slot { static_cast<int32_t>(offset), value };
    if (state.slot_count < State::most_slots)
        state.slots[state.slot_count++] = slot;
    else if (!m_values[value].is(Kind::Unknown)) {
        // What is known about a value is worth more than that it is the same as another one.
        auto place = std::ranges::find_if(
            state.slots, [&](const State::Slot& other) { return m_values[other.value].is(Kind::Unknown); });
        if (place == state.slots.end()) {
            place = state.slots.begin() + state.next_slot;
            state.next_slot = (state.next_slot + 1) % State::most_slots;
        }
        *place = slot;
    }
}

uint32_t Tracker::address(const Memory& memory, uint8_t width, uint32_t at)
{
    if (memory.is_place)
        return add(Kind::Place, memory.displacement, at);
    if (memory.base == no_register)
        return 0;
    if (width == 8 && m_identifier_slots) {
        if (const auto offset = identifier_slot_offset(memory))
            return add(Kind::IdentifierSlotAddress, *offset);
    }
    const uint32_t base = identity(memory.base);
    const Value origin = m_values[base];
    if (memory.index != no_register) {
        const uint32_t index = identity(memory.index);
        if (origin.is(Kind::Cage) && memory.scale == 8 && !memory.displacement && width == 8)
            return cell_of(index);
        if (origin.is(Kind::Number) && m_values[index].is(Kind::Number))
            return add_number(static_cast<uint64_t>(origin.number)
                    + static_cast<uint64_t>(m_values[index].number) * memory.scale
                    + static_cast<uint64_t>(memory.displacement),
                width, at);
        return 0;
    }
    switch (origin.kind) {
    case Kind::Cage:
        return width == 4 ? add_number(static_cast<uint64_t>(memory.displacement), 4, at) : 0;
    case Kind::Number:
        return add_number(static_cast<uint64_t>(origin.number) + static_cast<uint64_t>(memory.displacement), width, 0);
    case Kind::ClosureCell: {
        if (width != 4 || memory.displacement != 1 || origin.cell)
            return 0;
        const uint32_t closure = add(Kind::Closure, origin.number);
        const uint32_t reference = add(Kind::ClosureCell, origin.number);
        m_values[reference].cell = closure;
        return reference;
    }
    case Kind::Instance:
    case Kind::Stack:
    case Kind::Place:
        return width == 8 ? add(origin.kind, origin.number + memory.displacement, at) : 0;
    default:
        return !memory.displacement && width == 8 ? base : 0;
    }
}

uint32_t Tracker::load(const Step& step)
{
    const Memory& memory = step.memory;
    if (memory.is_place)
        return 0;
    if (memory.base == no_register)
        return 0;
    if (memory.width == 8 && m_identifier_slots) {
        if (const auto offset = identifier_slot_offset(memory); offset && *offset % 8 == 0)
            return add(Kind::IdentifierSlot, *offset / 8);
    }
    const uint32_t base = identity(memory.base);
    const Value origin = m_values[base];
    if (memory.index == no_register) {
        if (origin.is(Kind::Stack)) {
            const uint32_t kept = value_of_slot(state, origin.number + memory.displacement);
            if (!kept || memory.width == 8)
                return kept;
            const Value& value = m_values[kept];
            return memory.width != 4      ? 0
                : value.is(Kind::Number)  ? add_number(static_cast<uint64_t>(value.number), 4, 0)
                : value.is(Kind::Shifted) ? kept
                                          : 0;
        }
        if (origin.is(Kind::Instance)) {
            const uint32_t result = add(Kind::InstanceField, origin.number + memory.displacement, step.at);
            m_values[result].width = memory.width;
            return result;
        }
    }
    uint32_t object = base;
    uint32_t index = memory.index == no_register ? 0 : identity(memory.index);
    uint8_t scale = memory.index == no_register ? uint8_t { 1 } : memory.scale;
    if (origin.is(Kind::Cage)) {
        if (!index || scale != 8)
            return 0;
        object = cell_of(index);
        index = 0;
        scale = 1;
    }
    const uint32_t result = add(Kind::Loaded, memory.displacement, step.at);
    Value& value = m_values[result];
    value.of = object;
    value.index = index;
    value.scale = scale;
    value.width = memory.width;
    value.base = memory.base;
    return result;
}

uint32_t Tracker::move(const Step& step)
{
    const uint32_t from = identity(step.from);
    const Value& value = m_values[from];
    if (step.width == 8)
        return from;
    switch (value.kind) {
    case Kind::Number:
        return static_cast<uint64_t>(value.number) >> 32
            ? add_number(static_cast<uint64_t>(value.number), 4, value.at)
            : from;
    case Kind::Shifted: case Kind::Case: case Kind::ClosureCell: case Kind::PartOfEntry: return from;
    case Kind::Entry: return add(Kind::PartOfEntry, value.number);
    case Kind::Loaded: case Kind::InstanceField: return value.width && value.width <= 4 ? from : 0;
    default: return 0;
    }
}

uint32_t Tracker::unite_bits(const Step& step)
{
    const std::optional<uint64_t> first = number_in(step.from);
    const std::optional<uint64_t> second
        = step.second != no_register ? number_in(step.second) : std::optional(static_cast<uint64_t>(step.value));
    if (first && second)
        return add_number(*first | *second << step.shift, step.width, 0);
    // The upper half of the request for a function object can come from somewhere else.
    if (step.shift && step.shift < 32)
        return 0;
    const std::optional<uint64_t> low = first || step.shift ? first : second;
    return low && step.second != no_register && !(*low >> 32) && step.width == 8
        ? add(Kind::LowNumber, static_cast<int64_t>(*low))
        : 0;
}

uint32_t Tracker::shift_right(const Step& step)
{
    const uint32_t from = identity(step.from);
    if (m_values[from].is(Kind::Number))
        return add_number(static_cast<uint64_t>(m_values[from].number) >> step.shift, step.width, 0);
    if (step.shift != 3 || step.width != 8)
        return 0;
    const uint32_t result = add(Kind::Shifted, 0, 0);
    m_values[result].of = from;
    return result;
}

uint32_t Tracker::push(const Step& step)
{
    const Value& stack = in(m_stack);
    if (!stack.is(Kind::Stack))
        return 0;
    const int64_t top = stack.number - 8;
    const uint32_t pushed = step.from != no_register ? identity(step.from) : 0;
    state.registers[m_stack] = add(Kind::Stack, top);
    store_in_slot(top, 8, pushed);
    return 0;
}

uint32_t Tracker::pop(const Step& step)
{
    // `leave` starts at the frame pointer.
    const Value& stack = in(step.from != no_register ? step.from : m_stack);
    if (!stack.is(Kind::Stack)) {
        if (step.from != no_register)
            state.registers[m_stack] = unknown;
        return 0;
    }
    const int64_t top = stack.number;
    const uint32_t popped = value_of_slot(state, top);
    state.registers[m_stack] = add(Kind::Stack, top + 8);
    return popped;
}

uint32_t Tracker::result_of(const Step& step)
{
    switch (step.action) {
    case Action::Constant:
        return add_number(static_cast<uint64_t>(step.value), step.width, step.at);
    case Action::KeepBits: {
        const Value& old = in(step.to);
        if (!old.is(Kind::Number))
            return 0;
        const uint64_t mask = uint64_t { 0xffff } << step.shift;
        return add_number(
            (static_cast<uint64_t>(old.number) & ~mask) | (static_cast<uint64_t>(step.value) & mask), step.width, 0);
    }
    case Action::Move:
        return move(step);
    case Action::Address:
        return address(step.memory, step.width, step.at);
    case Action::Load:
        return load(step);
    case Action::Store:
    case Action::StoreConstant: {
        const Value base = in(step.memory.base); // a copy: the new number can move all values
        if (step.memory.base != no_register && step.memory.index == no_register && base.is(Kind::Stack))
            store_in_slot(base.number + step.memory.displacement, step.memory.width,
                step.action == Action::Store ? identity(step.from)
                                             : add_number(static_cast<uint64_t>(step.value), step.width, step.at));
        return 0;
    }
    case Action::Or:
        return unite_bits(step);
    case Action::And: {
        const Value value = in(step.from);
        if (value.is(Kind::Number))
            return add_number(static_cast<uint64_t>(value.number & step.value), step.width, 0);
        return value.is(Kind::Entry) || value.is(Kind::PartOfEntry) ? add(Kind::PartOfEntry, value.number) : 0;
    }
    case Action::AddMemory:
        // The first word of the instance is the address of the runtime table.
        return step.width == 8 && place_in_instance(step.memory) == 0 ? add(Kind::RuntimeEntry, 0) : 0;
    case Action::ShiftLeft: {
        const std::optional<uint64_t> number = number_in(step.from);
        return number ? add_number(*number << step.shift, step.width, 0) : 0;
    }
    case Action::ShiftRight:
        return shift_right(step);
    case Action::SubtractMemory: {
        const std::optional<int64_t> place = place_in_instance(step.memory);
        return place && step.width == 8 ? add(Kind::Distance, *place, step.at) : 0;
    }
    case Action::Subtract: {
        const Value& base = in(step.second);
        return base.is(Kind::InstanceField) && step.width == 8 ? add(Kind::Distance, base.number, step.at) : 0;
    }
    case Action::Push:
        return push(step);
    case Action::Pop:
        return pop(step);
    default:
        return 0;
    }
}

} // namespace bunaot::walk

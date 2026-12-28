#include "regexp_routines.hpp"

#include "character_class.hpp"
#include "code_walk.hpp"

namespace bunaot {

namespace {

using Unit = RegExpRoutine::Unit;

// yarr/YarrJITRegisters.h
struct Registers {
    std::string_view input, start, index, length, groups, result, sought;
    std::string_view address, end; // of the character to read, and of the input
    uint8_t input_number, result_number, sought_number;
};

constexpr Registers registers_of_x86 { "rdi", "rsi", "esi", "edx", "rcx", "eax", "r9", "r13", "r15", x86::rdi, x86::rax, x86::r9 };
constexpr Registers registers_of_arm64 { "X0", "X1", "W1", "W2", "X3", "W6", "X7", "X10", "X15", 0, 6, 7 };

constexpr int64_t surrogate_tags = 0xfc00fc00; // of both halves of a character above 0xffff

// What the instructions of a routine show, whatever the jumps between them do.
struct Traits {
    bool reads_pairs { false };
    bool reads_index { false };      // of the table of a class
    bool tests_bit { false };
    bool shuffles { false };
    bool carries { false };          // bytes from one vector to the next
    bool compares { false };
    bool intersects { false };
    bool stores { false };
    bool sets_result { false };      // from a condition
    bool takes_result { false };     // the register of the result is an input
    bool inverts { false };
    bool unites { false };
    bool moves_up { false };         // 64 bits into the upper half of a vector
    bool has_pointer { false };      // `sought` is the address of a table
    bool is_wide { false };
    bool jumps_away { false };
    uint32_t written { 0 };          // general registers
    uint32_t written_vectors { 0 };

    // The comparisons of a search for two characters. The vectors 0 and 1 hold copies of them, 2 the bit that differs
    // between the cases of a letter, or the other character that is as good.
    std::array<Unit, 2> units {};
    std::array<std::optional<uint32_t>, 2> places {};

    void begin_load(uint32_t place)
    {
        m_place = place;
        m_unit = Unit::One;
    }
    void unite_with(unsigned vector)
    {
        if (vector == 2)
            m_unit = Unit::BothCases;
    }
    void compare_with(unsigned vector)
    {
        compares = true;
        if (vector == 2)
            m_unit = Unit::OneOfTwo;
        else if (vector < 2 && !places[vector]) {
            places[vector] = m_place;
            units[vector] = m_unit;
        }
    }

private:
    uint32_t m_place { 0 };
    Unit m_unit { Unit::One };
};

uint32_t vectors_written_by(const x86::Instruction& instruction)
{
    using x86::Instruction;
    const uint8_t code = instruction.opcode;
    const uint32_t reg = 1u << (instruction.reg & 15);
    const uint32_t rm = instruction.mod == 3 ? 1u << (instruction.rm & 15) : 0;
    if (instruction.map == x86::Map::Three38)
        return code < 0xf0 && code != 0x17 ? reg : 0;
    if (instruction.map == x86::Map::Three3A)
        return code < 0x14 || code > 0x17 ? reg : 0;
    if (instruction.map != x86::Map::TwoByte)
        return 0;
    switch (code) {
    case 0x10: case 0x12: case 0x14: case 0x15: case 0x16: case 0x28: case 0x2a: return reg;
    case 0x11: case 0x13: case 0x17: case 0x29: case 0x7f: case 0xd6: return rm;
    case 0x71: case 0x72: case 0x73: return rm;
    case 0x7e: return instruction.prefixes & Instruction::repe ? reg : 0;
    case 0x50: case 0x77: case 0xc3: case 0xc5: case 0xc7: case 0xd7: case 0xe7: case 0xf7: return 0;
    default: return (code >= 0x51 && code <= 0x76) || code == 0xc2 || code == 0xc4 || code == 0xc6 || code >= 0xd0 ? reg : 0;
    }
}

Traits traits_of_x86(std::span<const uint8_t> code, uint32_t start)
{
    const Registers& registers = registers_of_x86;
    Traits result;
    x86::Instruction instruction;
    uint32_t pushed = 0;
    for (uint32_t at = start; at < code.size(); at += instruction.length) {
        if (!x86::decode(code.subspan(at), instruction))
            return {};
        const walk::Step step = walk::from_x86(instruction, at);
        const bool is_vector = instruction.prefixes & x86::Instruction::operand_size;
        const auto is_vector_operation = [&](uint8_t opcode) { return is_vector && instruction.is_two_byte(opcode); };

        result.reads_pairs
            |= instruction.map == x86::Map::OneByte && static_cast<uint32_t>(instruction.immediate) == surrogate_tags;
        result.reads_index |= instruction.is_two_byte(0xbf);                                  // movsx
        result.tests_bit |= instruction.is_two_byte(0xa3);                                    // bt
        result.shuffles |= instruction.map == x86::Map::Three38 && instruction.opcode == 0x00; // pshufb
        result.carries |= instruction.map == x86::Map::Three3A && instruction.opcode == 0x0f;  // palignr
        result.intersects |= is_vector_operation(0xdb);                                       // pand
        result.moves_up |= is_vector_operation(0x73) && instruction.extension() == 7;         // pslldq
        result.stores |= instruction.is_two_byte(0x11);                                       // movups
        result.sets_result |= instruction.is_two_byte(0x94);                                  // sete
        result.inverts |= instruction.is(0xf7) && instruction.extension() == 2;               // not
        result.takes_result |= is_vector_operation(0x6e) && instruction.mod == 3              // movd
            && instruction.rm == registers.result_number && !(result.written >> registers.result_number & 1);
        if (instruction.has_memory() && instruction.base == registers.input_number) {
            result.is_wide |= instruction.scale == 2;
            if (instruction.map == x86::Map::TwoByte && instruction.opcode == 0x6f)           // movdqu
                result.begin_load(static_cast<uint32_t>(instruction.displacement));
        }
        if (is_vector_operation(0xeb) && instruction.mod == 3)                                // por
            result.unite_with(instruction.rm);
        if ((is_vector_operation(0x74) || is_vector_operation(0x75)) && instruction.mod == 3) // pcmpeqb, pcmpeqw
            result.compare_with(instruction.rm);
        result.has_pointer |= step.memory.is_used && step.memory.base == registers.sought_number;
        result.jumps_away |= step.action == walk::Action::JumpAway;
        if (step.action == walk::Action::Push && step.from < walk::most_registers)
            pushed |= 1u << step.from;
        result.written |= step.written;
        result.written_vectors |= vectors_written_by(instruction);
    }
    // What it has saved it restores.
    result.written &= ~(pushed | 1u << x86::rsp);
    result.unites = !result.inverts;
    return result;
}

Traits traits_of_arm64(std::span<const uint8_t> code, uint32_t start)
{
    const Registers& registers = registers_of_arm64;
    constexpr uint8_t scratch = 17;
    Traits result;
    uint32_t displacement = 0; // of the input in `scratch`
    for (uint64_t at = start; at + 4 <= code.size(); at += 4) {
        const uint32_t word = load_from<uint32_t>(code, at);
        const arm64::Instruction instruction = arm64::decode(word);
        const unsigned second = word >> 16 & 31;

        result.reads_pairs |= instruction.immediate == surrogate_tags;
        result.reads_index |= (word & 0xffe0fc00) == 0x78e07800;   // ldrsh
        result.tests_bit |= (word & 0xbf20fc00) == 0x0e208c00;     // cmtst
        result.shuffles |= (word & 0xbfe08c00) == 0x0e000000;      // tbl
        result.carries |= (word & 0xbfe08400) == 0x2e000000;       // ext
        result.intersects |= (word & 0xffe0fc00) == 0x4e201c00;    // and
        result.moves_up |= (word & 0xfffffc00) == 0x4e181c00;      // ins into the upper half
        result.sets_result |= (word & 0x7fff0fe0) == 0x1a9f07e0;   // cset
        result.takes_result |= (word & 0xbfe0ffe0) == (0x0e000c00u | registers.result_number << 5) // dup
            && !(result.written >> registers.result_number & 1);
        if (instruction.operation == arm64::Operation::AddImmediate && instruction.first == registers.input_number
            && instruction.destination == scratch)
            displacement = static_cast<uint32_t>(instruction.immediate);
        if (instruction.operation == arm64::Operation::Load && instruction.index != arm64::no_register) {
            result.is_wide |= instruction.shift == 1;
            if (instruction.is_vector)
                result.begin_load(instruction.first == scratch ? displacement : 0);
        }
        if ((word & 0xffe0fc00) == 0x4ea01c00) {                   // orr
            result.unites |= second != 2;
            result.unite_with(second);
        }
        if ((word & 0xbf20fc00) == 0x2e208c00)                     // cmeq
            result.compare_with(second);
        result.has_pointer |= instruction.has_memory() && instruction.first == registers.sought_number;
        result.jumps_away |= instruction.operation == arm64::Operation::JumpToRegister;
        result.written |= instruction.written;

        const bool is_comparison = (word & 0xff203c00) == 0x1e202000;
        const bool is_operation = instruction.operation == arm64::Operation::Other && !instruction.written && !is_comparison;
        if (instruction.is_vector && (is_operation || instruction.operation == arm64::Operation::Load))
            result.written_vectors |= 1u << (word & 31);
    }
    result.written &= ~(1u << arm64::sp_or_zero);
    return result;
}

Traits traits_of(const Image& image, uint32_t start, uint32_t end)
{
    const std::span<const uint8_t> code = image.code().first(end);
    return image.is_x86() ? traits_of_x86(code, start) : traits_of_arm64(code, start);
}

RegExpRoutine::Kind kind_of(const Traits& traits, bool is_x86)
{
    using Kind = RegExpRoutine::Kind;
    if (traits.reads_index)
        return Kind::IsInClass;
    if (traits.tests_bit && traits.shuffles)
        return Kind::FindClass;
    if (traits.shuffles)
        return traits.carries ? Kind::FindPrefix : Kind::Unknown;
    if (traits.reads_pairs)
        return Kind::ReadCharacter;
    if (traits.compares)
        return traits.intersects ? Kind::FindPair : Kind::FindEither;
    if (traits.stores && is_x86)
        return Kind::ClearGroups;
    return traits.sets_result ? Kind::IsSameLetter : Kind::Unknown;
}

// The registers that a routine changes. Without this the decompiler takes it that a call destroys all that the ABI lets it,
// and the routines leave the callers' other values in place.
std::string convention_of(const Traits& traits, bool is_x86)
{
    static constexpr std::array names { "rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi" };
    std::string result;
    for (unsigned reg = 0; reg < 32; ++reg) {
        if (!(traits.written >> reg & 1))
            continue;
        result += result.empty() ? "" : ",";
        result += is_x86 && reg < names.size() ? names[reg] : std::format("{}{}", is_x86 ? "r" : "X", reg);
    }
    for (unsigned reg = 0; reg < 32; ++reg) {
        if (traits.written_vectors >> reg & 1)
            result += std::format("{}{}{}", result.empty() ? "" : ",", is_x86 ? "xmm" : "V", reg);
    }
    return std::format("__usercall __spoils<{}>", result);
}

std::string prototype_of(RegExpRoutine::Kind kind, const Traits& traits, bool is_x86)
{
    using Kind = RegExpRoutine::Kind;
    const Registers& at = is_x86 ? registers_of_x86 : registers_of_arm64;
    const std::string convention = convention_of(traits, is_x86);
    auto search = [&](std::string_view argument) {
        return std::format("int {} f@<{}>(const void *input@<{}>, unsigned __int64 start@<{}>, int length@<{}>, {}@<{}>",
            convention, at.index, at.input, at.start, at.length, argument, at.sought);
    };
    switch (kind) {
    case Kind::FindClass:
        return search(traits.has_pointer ? "const unsigned __int64 *members" : "unsigned __int64 members") + ')';
    case Kind::FindPrefix:
        return search("const void *prefixes") + ')';
    case Kind::FindEither:
        return search("unsigned __int64 characters") + ')';
    case Kind::FindPair:
        return search("unsigned __int64 characters")
            + (traits.takes_result ? std::format(", int alternative@<{}>)", at.result) : ")");
    case Kind::ReadCharacter:
        return std::format(
            "int {} f@<{}>(const void *input@<{}>, const unsigned __int16 *at@<{}>, const unsigned __int16 *end@<{}>)",
            convention, at.result, at.input, at.address, at.end);
    case Kind::ClearGroups:
        return std::format("void {} f(int *groups@<{}>, __int64 offset@<r11>, __int64 count@<rax>)", convention, at.groups);
    case Kind::IsSameLetter:
        return std::format(
            "int {} f@<{}>(int character@<{}>, int other@<{}>)", convention, at.result, at.result, is_x86 ? "r9d" : "W7");
    case Kind::IsInClass: // returns a flag and the character, and may move the index
    case Kind::Unknown:
        break;
    }
    return {};
}

void add_unit(CharacterClass& set, uint32_t unit)
{
    if (unit < 256)
        set.add(unit);
    else
        set.ranges.emplace_back(unit, unit);
}

} // namespace

std::string RegExpRoutine::name() const
{
    switch (kind) {
    case Kind::FindClass: return "find_class";
    case Kind::IsInClass: return "is_in_class";
    case Kind::FindPrefix: return "find_prefix";
    case Kind::ReadCharacter: return "read_character";
    case Kind::FindPair: return "find_pair";
    case Kind::FindEither: return "find_either";
    case Kind::ClearGroups: return "clear_groups";
    case Kind::IsSameLetter: return "is_same_letter";
    case Kind::Unknown: break;
    }
    return "shared";
}

std::string RegExpRoutine::comment() const
{
    switch (kind) {
    case Kind::FindClass: return "finds the next character that is in a class";
    case Kind::IsInClass: return "tests whether a character is in a class";
    case Kind::FindPrefix: return "finds the next place where one of two texts can start";
    case Kind::ReadCharacter: return "reads a character that can consist of two halves";
    case Kind::FindPair:
        return distance
            ? std::format("finds the next place with two given characters, the second {} behind the first", distance)
            : "finds the next place with two given characters";
    case Kind::FindEither: return "finds the next one of two characters";
    case Kind::ClearGroups: return "forgets what the groups have captured";
    case Kind::IsSameLetter: return "compares two characters without regard to case";
    case Kind::Unknown: break;
    }
    return {};
}

RegExpRoutine describe_regexp_routine(const Image& image, uint32_t start, uint32_t end)
{
    const Traits traits = traits_of(image, start, end);
    RegExpRoutine result { .kind = kind_of(traits, image.is_x86()), .is_wide = traits.is_wide };
    result.takes_address = traits.has_pointer;
    result.takes_upper_half = traits.moves_up;
    result.finds_all_above_ascii = traits.unites;
    if (result.kind == RegExpRoutine::Kind::FindPair && traits.places[0] && traits.places[1]
        && *traits.places[1] > *traits.places[0]) {
        result.units = traits.units;
        result.distance = (*traits.places[1] - *traits.places[0]) >> (traits.is_wide ? 1 : 0);
    }
    result.prototype = prototype_of(result.kind, traits, image.is_x86());
    return result;
}

std::string text_of_search(const RegExpRoutine& routine, const std::array<uint64_t, 2>& members)
{
    CharacterClass set;
    set.latin1 = { members[0], members[1] };
    set.is_latin1_only = !routine.is_wide;
    if (routine.finds_all_above_ascii) {
        set.latin1[2] = set.latin1[3] = ~uint64_t { 0 };
        if (routine.is_wide)
            set.ranges.emplace_back(0x100, 0x10ffff);
    }
    return text_of(set);
}

std::string text_of_search(const RegExpRoutine& routine, uint64_t sought, uint32_t alternative)
{
    const uint32_t mask = routine.is_wide ? 0xffff : 0xff;
    const std::array<uint32_t, 2> characters { static_cast<uint32_t>(sought) & mask,
        static_cast<uint32_t>(sought >> 32) & mask };
    switch (routine.kind) {
    case RegExpRoutine::Kind::FindClass:
        if (routine.takes_address)
            return {};
        return text_of_search(routine,
            routine.takes_upper_half ? std::array { uint64_t { 0 }, sought } : std::array { sought, uint64_t { 0 } });
    case RegExpRoutine::Kind::FindEither: {
        CharacterClass set;
        add_unit(set, std::min(characters[0], characters[1]));
        if (characters[0] != characters[1])
            add_unit(set, std::max(characters[0], characters[1]));
        return text_of(set);
    }
    case RegExpRoutine::Kind::FindPair: {
        if (!routine.distance)
            return {};
        std::array<std::string, 2> texts;
        for (size_t index = 0; index < texts.size(); ++index) {
            constexpr uint32_t case_bit = 0x20;
            CharacterClass set;
            std::array<uint32_t, 2> either { characters[index], characters[index] };
            if (routine.units[index] == Unit::BothCases)
                either[0] &= ~case_bit;
            else if (routine.units[index] == Unit::OneOfTwo)
                either = { std::min(characters[index], alternative & mask), std::max(characters[index], alternative & mask) };
            add_unit(set, either[0]);
            if (either[0] != either[1])
                add_unit(set, either[1]);
            texts[index] = text_of(set);
        }
        const uint32_t between = routine.distance - 1;
        return texts[0] + (between < 3 ? std::string(between, '.') : std::format(".{{{}}}", between)) + texts[1];
    }
    default:
        return {};
    }
}

// Functions reach it with a jump from a stub (stubs/AOTStubsRegExpLiterals.cpp). It returns a boolean, or goes on in the stub
// that notes the match for RegExp.lastMatch and the like.
std::string prototype_of_matcher(const Image& image, uint32_t start, uint32_t end)
{
    const bool is_x86 = image.is_x86();
    std::string result = is_x86
        ? "JSValue __usercall f@<rax>(const unsigned __int8 *characters@<rdi>, const unsigned __int8 *end@<rdx>"
        : "JSValue __usercall f@<X0>(const unsigned __int8 *characters@<X0>, const unsigned __int8 *end@<X2>";
    if (traits_of(image, start, end).jumps_away) {
        result += is_x86 ? ", JSCell *regExp@<rsi>, JSCell *string@<r12>, void *record@<r9>"
                         : ", JSCell *regExp@<X1>, JSCell *string@<X13>, void *record@<X5>";
    }
    return result + ')';
}

} // namespace bunaot

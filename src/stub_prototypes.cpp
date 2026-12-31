#include "stub_prototypes.hpp"

#include <bit>

namespace bunaot {

namespace {

// Registers of the calling convention of compiled code (stubs/AOTConvention.h).
struct CallRegisters {
    std::span<const uint8_t> arguments;
    uint8_t this_value;
    uint8_t callee;
    uint8_t count;
    uint8_t result;
};

const CallRegisters& call_registers(bool is_x86)
{
    static constexpr std::array<uint8_t, 4> x86_arguments { x86::rdi, x86::rsi, x86::rdx, x86::rcx };
    static constexpr std::array<uint8_t, 8> arm64_arguments { 0, 1, 2, 3, 4, 5, 6, 7 };
    static constexpr CallRegisters for_x86 { x86_arguments, x86::rax, x86::r8, x86::r10, x86::rax };
    static constexpr CallRegisters for_arm64 { arm64_arguments, 8, 10, 9, 0 };
    return is_x86 ? for_x86 : for_arm64;
}

std::string_view name_of(ImmediateKind kind)
{
    switch (kind) {
    case ImmediateKind::None: return "";
    case ImmediateKind::RuntimeTableOffset: return "operation";
    case ImmediateKind::Name: return "name";
    case ImmediateKind::SiteNumber: return "site";
    case ImmediateKind::FieldRecordOffset: return "field";
    case ImmediateKind::TextOffset: return "text";
    case ImmediateKind::StringID: return "text";
    case ImmediateKind::SlotKey: return "slot";
    case ImmediateKind::GlobalBindingNumber: return "variable";
    case ImmediateKind::FunctionID: return "closureNumber";
    case ImmediateKind::StringCellOrKeyCell: return "constant";
    case ImmediateKind::StringCell: return "constant";
    case ImmediateKind::RegExpNumber: return "regExpNumber";
    case ImmediateKind::PrivateField: return "field";
    case ImmediateKind::GlobalBindingOrBuiltinCell: return "variable";
    case ImmediateKind::DirectFunctionOffset: return "functionOffset";
    case ImmediateKind::ClassRank: return "classNumber";
    case ImmediateKind::BuiltinCellNumber: return "builtin";
    }
    return "";
}

// Operands of stubs that hold a value of the program, by the names that the generators of the stubs give them. The
// others are numbers, addresses or parts of values.
bool is_name_of_value(std::string_view name)
{
    static constexpr std::array<std::string_view, 59> names {
        "array", "awaited", "base", "callee", "capture0", "capture1", "capture2", "capture3", "cell",
        "classObject", "closure", "constructorOrPrototype", "element0", "element1", "element2", "element3",
        "first", "firstOperand", "function", "generator", "getterSetter", "handler", "holder", "home", "iterable",
        "iterated", "iterator", "key", "left", "list", "map", "newTarget", "object", "other", "owner", "promise",
        "prototype", "proxy", "receiver", "regExp", "regExpObject", "regExpOrString", "replacement", "right",
        "searchString", "searched", "second", "secondOperand", "sent", "set", "sought", "source", "string",
        "subject", "target", "third", "thisValue", "token", "value",
    };
    static_assert(std::ranges::is_sorted(names));
    return std::ranges::binary_search(names, name);
}

std::string_view c_name(ValueType type, Space space)
{
    switch (type) {
    case ValueType::Void: return "void";
    case ValueType::JSValue: return "JSValue";
    case ValueType::Cell: return "JSCell *";
    case ValueType::UInt32: return enum_of(space).empty() ? "unsigned int" : enum_of(space);
    case ValueType::Int32: return "int";
    case ValueType::UInt64: return "unsigned __int64";
    case ValueType::Int64: return "__int64";
    case ValueType::Double: return "double";
    case ValueType::Pair: return "unsigned __int128";
    case ValueType::Pointer: return "void *";
    case ValueType::Word: return "_QWORD";
    }
    return "void *";
}

ValueType type_of(uint8_t reg, std::string_view name, Space space, bool is_index)
{
    if (reg >= first_vector_register)
        return ValueType::Double;
    if (space == Space::JSValue || (space == Space::Unknown && is_name_of_value(name) && !is_index))
        return ValueType::JSValue;
    if ((space == Space::Unknown && name != "argumentCount") || space == Space::PackedText || space == Space::ThrowWord)
        return ValueType::UInt64;
    return ValueType::UInt32;
}

// The stubs that do what a short callback does in place of a method of arrays that calls it.
bool runs_callback(const StubFamily& family)
{
    static constexpr std::array<std::string_view, 10> names { "FilterArray", "FilterFieldPairs", "FoldArray", "FoldFieldPairs",
        "MapArrayToField", "MapArrayToNumber", "MapArrayToTest", "MapFieldPairs", "SearchArray", "SearchFieldPairs" };
    return std::ranges::contains(names, family.name);
}

// Whether the callback compares with a value or computes with one. The common part of the stubs passes the register on in
// any case.
bool has_operand_of_callback(const StubTables& tables, const StubFamily& family, StubKey key, bool is_form_known)
{
    if (family.name == "FoldArray" || family.name == "FoldFieldPairs" || family.name == "MapArrayToNumber")
        return true;
    if (family.name != "SearchArray" && family.name != "FilterArray" && family.name != "MapArrayToTest")
        return false;
    return is_form_known && !tables.names->forms[family.first_form + key.form()].ends_with("IsTrue");
}

// How many registers have arguments, where that is certain.
std::optional<size_t> count_of_arguments(const StubFamily& family, StubKey key, bool is_key_known, size_t registers)
{
    // The stubs with a count in a register are for calls with more arguments than registers (chooseStubThatCallsValue()
    // in codegen/AOTCallEmitter.cpp), and those that go on from a frame of arguments have the rest of them there.
    if (family.name == "CallValueWithCount" || family.name == "CallCellWithCount"
        || family.name.starts_with("CallFromArgumentListFrame"))
        return registers;
    // Any number in all cases, of which the first is new.target. More than these are rare.
    if (family.name == "ConstructValue")
        return std::min<size_t>(registers, 4);
    struct Count {
        std::string_view family;
        uint8_t count;
    };
    // The callback of the methods of arrays; what the others take are operands.
    static constexpr std::array<Count, 16> counts { {
        { "CallHostGetter", 0 }, { "CallMethodOfProvenTable", 0 }, { "CallMethodOfTable", 0 }, { "CallToStringAtSite", 0 },
        { "CallWithArray", 0 }, { "CallWithList", 0 }, { "FilterArray", 1 }, { "FilterFieldPairs", 1 }, { "FoldArray", 1 },
        { "FoldFieldPairs", 1 }, { "MapArrayToField", 1 }, { "MapArrayToNumber", 1 }, { "MapArrayToTest", 1 },
        { "MapFieldPairs", 1 }, { "SearchArray", 1 }, { "SearchFieldPairs", 1 },
    } };
    static_assert(std::ranges::is_sorted(counts, {}, &Count::family));
    if (const auto found = std::ranges::lower_bound(counts, family.name, {}, &Count::family);
        found != counts.end() && found->family == family.name)
        return found->count;
    if (!is_key_known || !(family.flags & StubFamily::counted) || key.count() > registers)
        return std::nullopt;
    return key.count();
}

// For a stub of which only the family is known: what those stubs of it have in common that agree with the code. Operands
// that the code does not read are left out: they are not there, or it is one of the stubs that do not need them.
std::optional<StubSignature> signature_that_fits(
    const StubTables& tables, unsigned family, const StubEffects& effects, bool is_x86)
{
    if (!effects.returns)
        return std::nullopt;
    constexpr unsigned register_in_key = 2; // of the axes
    auto bit = [](uint8_t reg) { return reg < 64 ? register_bit(reg) : 0; };
    std::optional<StubSignature> found;
    for (StubSignature one : std::ranges::equal_range(tables.signatures, family, {}, &StubSignature::family)) {
        const auto in_key = static_cast<uint8_t>(one.values[register_in_key]);
        std::ranges::replace(one.operands, StubSignature::key, in_key);
        std::ranges::replace(one.results, StubSignature::key, in_key);
        if (one.immediate == StubSignature::key)
            one.immediate = in_key;
        Registers operands = 0;
        for (uint8_t& reg : std::span(one.operands).first(one.operand_count)) {
            operands |= bit(reg);
            if (!(bit(reg) & (effects.taken | effects.passed)))
                reg = StubSignature::no;
        }
        if ((!one.has_calling_convention && effects.taken & registers_of_calls(is_x86) & ~operands & ~bit(one.immediate))
            || (bit(one.results[0]) | bit(one.results[1])) & ~effects.changed)
            continue;
        // How many there are is in the key, and a register that is only given on can hold anything.
        if (tables.names->families[family].flags & StubFamily::counted && operands & effects.passed & ~effects.taken)
            return std::nullopt;
        if (found && !found->is_like(one))
            return std::nullopt;
        found = one;
    }
    return found;
}

// Whether compiled code branches on the flags behind the call instead of testing the result: leavesTestOfResultInFlags
// in codegen/AOTRuntimeCallEmitter.cpp, for x86-64 only.
bool leaves_test_of_result(const StubTables& tables, StubKey key, bool is_form_known)
{
    // Stubs of format 6 return 1 with the zero flag of the test that found it.
    if (tables.names->format_version < 7)
        return false;
    const StubFamily& family = tables.family(key);
    const StubFamily& body = tables.names->families[tables.details[key.family()].body];
    if (family.name == "ToBoolean" || body.name == "StringsAreEqual")
        return true;
    if (!is_form_known || !family.form_count)
        return false;
    const std::string_view form = tables.names->forms[family.first_form + key.form()];
    return (family.name == "Equal" && form == "Strict")
        || (family.name == "BinaryOperation" && form == "BitAndAfterInt32Check");
}

// The engine states no operands for the stub that calls the C function of a native binding, since it only gives on what
// its caller has put in the registers for C. With the frame of a host function that is always the same:
// function(JSGlobalObject*, const JSValue* arguments, unsigned count, JSValue this, JSValue callee). In the other forms, it
// depends on the function.
std::vector<Argument> arguments_of_direct_call(
    const StubTables& tables, StubKey key, bool is_form_known, const StubEffects& effects, bool is_x86)
{
    const StubFamily& family = tables.family(key);
    if (!is_form_known || family.name != "CallDirectFunction" || !family.form_count
        || tables.names->forms[family.first_form + key.form()] != "WithHostFrame")
        return {};
    static constexpr std::array<uint8_t, 5> on_x86 { x86::rdi, x86::rsi, x86::rdx, x86::rcx, x86::r8 };
    static constexpr std::array<uint8_t, 5> on_arm64 { 0, 1, 2, 3, 4 };
    const std::array<uint8_t, 5>& registers = is_x86 ? on_x86 : on_arm64;
    // The function gets them as they are.
    if (std::ranges::any_of(registers, [&](uint8_t reg) { return !((effects.taken | effects.passed) >> reg & 1); }))
        return {};
    return {
        { registers[4], "callee", ValueType::JSValue, Space::JSValue, 0 },
        { registers[3], "thisValue", ValueType::JSValue, Space::JSValue, 0 },
        { registers[1], "arguments", ValueType::Pointer, Space::Unknown, 0, "const JSValue *" },
        { registers[2], "argumentCount", ValueType::UInt32, Space::Unknown, 0 },
        { registers[0], "globalObject", ValueType::Pointer, Space::Unknown, 0, "JSGlobalObject *" },
    };
}

} // namespace

std::string register_name(bool is_x86, unsigned index)
{
    static constexpr std::array<std::string_view, 16> x86_names {
        "rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi", "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15",
    };
    if (index >= first_vector_register)
        return std::format("{}{}", is_x86 ? "xmm" : "d", index - first_vector_register);
    if (is_x86 && index < x86_names.size())
        return std::string(x86_names[index]);
    return std::format("x{}", index);
}

std::optional<Signature> signature_of_operation(
    const Operations& operations, const SharedCodeReader::Head& head, bool is_x86, const MeaningOfRegister& meaning)
{
    const RuntimeOperation* operation = operations.operation(head.entry);
    if (!operation || operation->is_leaf == head.passes_instance)
        return std::nullopt;
    Signature result;
    operations.for_each_parameter(*operation, [&](uint8_t reg, const RuntimeOperation::Parameter& parameter) {
        const uint8_t source = reg < head.sources.size() ? head.sources[reg] : reg;
        if (source == Step::no)
            return; // the stub knows it
        const uint32_t detail = source < first_vector_register ? meaning(source).second : 0;
        result.arguments.push_back({ source, std::string(parameter.name), parameter.type, parameter.space, detail });
    });
    result.result = operation->result;
    if (result.result != ValueType::Void)
        result.results[0] = result.result == ValueType::Double ? first_vector_register : 0;
    // Each stub that calls one of these gives both on (OperationCall::Returns in stubs/AOTStubsOperations.h).
    if (result.result == ValueType::Pair) {
        result.results[1] = is_x86 ? static_cast<uint8_t>(x86::rdx) : uint8_t { 1 };
        result.record = "UGPRPair";
    }
    return result;
}

std::optional<Signature> signature_of_stub(const StubTables& tables, StubKey key, Certainty certainty,
    const StubEffects& effects, bool is_x86, const MeaningOfRegister& meaning)
{
    const bool is_family = certainty == Certainty::Family;
    const StubSignature* signature = is_family ? tables.signature_of_family(key.family()) : tables.signature(key);
    auto is_in_key = [](uint8_t reg) { return reg == StubSignature::key; };
    std::optional<StubSignature> fitting;
    if (is_family && (!signature || std::ranges::any_of(signature->operands, is_in_key)
            || std::ranges::any_of(signature->results, is_in_key))) {
        fitting = signature_that_fits(tables, key.family(), effects, is_x86);
        signature = fitting ? &*fitting : nullptr;
    }
    const StubDetails& details = tables.details[key.family()];
    const StubFamily& family = tables.family(key);
    // Which operation it is decides what these return and take.
    if (!signature || details.immediate == ImmediateKind::RuntimeTableOffset)
        return std::nullopt;

    Signature result { .arguments = arguments_of_direct_call(tables, key, !is_family, effects, is_x86) };
    if (signature->has_calling_convention) {
        const CallRegisters& registers = call_registers(is_x86);
        const std::optional<size_t> count = count_of_arguments(family, key, !is_family, registers.arguments.size());
        if (!count)
            return std::nullopt;
        auto takes = [&](uint8_t reg) { return effects.taken >> reg & 1; };
        auto is_operand = [&](uint8_t reg) {
            return std::ranges::contains(std::span(signature->operands).first(signature->operand_count), reg);
        };
        // Functions of the engine find them on the stack, where to put them is no use of them.
        const bool is_for_engine = family.name.starts_with("CallHost") || family.name.starts_with("CallInternal");
        // `this` is undefined for a constructor.
        const bool is_constructor = family.name == "ConstructValue";
        if (takes(registers.callee) && !is_operand(registers.callee))
            result.arguments.push_back({ registers.callee, "callee", ValueType::JSValue, Space::JSValue, 0 });
        if (!family.name.ends_with("WithoutThis") && !is_constructor && !is_operand(registers.this_value)
            && (takes(registers.this_value) || is_for_engine))
            result.arguments.push_back({ registers.this_value, "thisValue", ValueType::JSValue, Space::JSValue, 0 });
        for (size_t index = 0; index < *count; ++index)
            result.arguments.push_back({ registers.arguments[index],
                !is_constructor ? std::format("arg{}", index)
                    : index     ? std::format("arg{}", index - 1)
                                : "newTarget",
                ValueType::JSValue, Space::JSValue, 0 });
        // chooseCallbackStub() in codegen/AOTAccessEmitterArrayCallbacks.cpp.
        if (runs_callback(family)) {
            auto add_operand = [&](size_t index, std::string_view name, ValueType type, Space space) {
                if (takes(registers.arguments[index]))
                    result.arguments.push_back({ registers.arguments[index], std::string(name), type, space, 0 });
            };
            add_operand(1, "site", ValueType::UInt64, Space::Unknown);
            add_operand(2, "flags", ValueType::UInt64, Space::Unknown);
            if (has_operand_of_callback(tables, family, key, !is_family))
                add_operand(3, "operand", ValueType::JSValue, Space::JSValue);
        }
        // They go on to a function with the registers for its arguments (AOTCallReturns.cpp), of which these are the
        // last, or to a stub that calls a value, for which they are something else.
        if (is_x86 && family.name.starts_with("CallFromArgumentListFrame")) {
            result.arguments.push_back({ registers.callee, "arg4OrCallee", ValueType::JSValue, Space::JSValue, 0 });
            result.arguments.push_back({ x86::r9, "arg5", ValueType::JSValue, Space::JSValue, 0 });
            result.arguments.push_back({ registers.this_value, "arg6OrThis", ValueType::JSValue, Space::JSValue, 0 });
            result.arguments.push_back({ registers.count, "arg7OrCount", ValueType::UInt64, Space::Unknown, 0 });
        }
    }

    const auto key_register = static_cast<uint8_t>(key.operand_register_plus_one() - 1);
    auto real = [&](uint8_t reg) { return reg == StubSignature::key ? key_register : reg; };
    const bool is_index = family.name.contains("AtIndex") || family.name.contains("ByIndex");
    // Addresses of characters and bytes, and an integer.
    const bool is_raw = family.name == "FindText8" || family.name == "MoveFewBytes" || family.name == "IntegerToString";
    const bool has_list_in_memory = family.name.ends_with("CallWithList") || family.name == "CopyObjectAndDefineFrontEnd";
    auto is_number = [&](std::string_view name) {
        return is_raw || (name == "key" && is_index) || (name == "list" && has_list_in_memory);
    };
    auto add = [&](uint8_t given, std::string_view name) {
        const uint8_t reg = real(given);
        if (std::ranges::find(result.arguments, reg, &Argument::reg) != result.arguments.end())
            return;
        const auto [space, detail] = reg < first_vector_register ? meaning(reg) : std::pair(Space::Unknown, 0u);
        result.arguments.push_back(
            { reg, std::string(name), type_of(reg, name, space, is_number(name)), space, detail });
    };
    std::string_view names = details.operands;
    for (unsigned index = 0; index < signature->operand_count; ++index) {
        const size_t comma = names.find(',');
        const std::string_view name = names.substr(0, comma);
        names = comma == std::string_view::npos ? "" : names.substr(comma + 1);
        const uint8_t reg = signature->operands[index];
        if (reg == StubSignature::no)
            continue;
        const bool is_count = signature->has_calling_convention && real(reg) == call_registers(is_x86).count;
        // Callers leave the count out where the function that they go to does not read it.
        if (is_count && !(effects.taken >> real(reg) & 1))
            continue;
        // It has the array until its length is read.
        add(reg, is_count ? (family.name == "CallWithWordsAndArray" ? "array" : "argumentCount")
                : name == "this" ? "thisValue"
                : name.empty()   ? "operand"
                                 : name);
    }
    // A stub that has the number in its code does not look at the register.
    const bool has_immediate = is_family ? signature->immediate < 64 && !(effects.taken >> signature->immediate & 1)
                                         : key.has_immediate() || certainty == Certainty::AllButImmediate;
    if (signature->immediate != StubSignature::no && !has_immediate)
        add(signature->immediate, name_of(details.immediate));

    result.results = { real(signature->results[0]), real(signature->results[1]) };
    result.is_flag = signature->result == StubResult::Flags;
    result.is_true_if_not_zero = signature->is_true_if_not_zero;
    result.result = signature->result == StubResult::Value ? ValueType::JSValue
        : signature->result == StubResult::Double          ? ValueType::Double
        : signature->result == StubResult::Pair            ? ValueType::Pair
                                                           : ValueType::Void;
    // Of a new cell: IDA has _QWORD for what is of no known type, so that the cell gets the one of the record that is
    // stored to it. With any other type the names of the fields are lost.
    if (result.result == ValueType::JSValue && family.name.starts_with("Allocate"))
        result.result = ValueType::Word;
    if (result.result == ValueType::JSValue && is_x86 && leaves_test_of_result(tables, key, !is_family)) {
        result.has_zero = true;
        result.record = "AOTValueAndZero";
    }
    // The caller can go on with the value whose truth it asks for (readThatTestsResult() in the same file).
    if (family.name.starts_with("ReadTruthAtSite") && result.is_flag) {
        result.result = ValueType::JSValue;
        result.results[0] = call_registers(is_x86).result;
        result.record = "AOTValueAndTruth";
    }
    return result;
}

Registers registers_of_calls(bool is_x86)
{
    constexpr Registers for_x86 = register_bit(x86::rax) | register_bit(x86::rcx) | register_bit(x86::rdx)
        | register_bit(x86::rsi) | register_bit(x86::rdi) | 0xf00 | Registers { 0xffff } << first_vector_register;
    constexpr Registers for_arm64 = 0x3ffff | Registers { 0xffff00ff } << first_vector_register;
    return is_x86 ? for_x86 : for_arm64;
}

std::optional<Signature> signature_of_code(const StubEffects& effects, bool is_x86, const MeaningOfRegister& meaning)
{
    const Registers scratch = is_x86 ? register_bit(x86::r10) | register_bit(x86::r11) : 0x30000;
    const Registers of_calls = registers_of_calls(is_x86);
    const Registers all_vectors = of_calls >> first_vector_register << first_vector_register;
    const Registers general = of_calls & ~all_vectors;
    // If it gives something on that it does not look at, that can be an argument or not. If it uses all vector registers,
    // that is to save them.
    const Registers taken = effects.taken & of_calls;
    if (!effects.returns || effects.takes_stack || effects.passed & general & ~taken || taken & all_vectors)
        return std::nullopt;
    const Registers changed = effects.changed & of_calls & ~scratch;
    if (std::popcount(changed) > 1 || changed & all_vectors)
        return std::nullopt;
    Signature result;
    for (Registers rest = taken; rest; rest &= rest - 1) {
        const auto reg = static_cast<uint8_t>(std::countr_zero(rest));
        const auto [space, detail] = meaning(reg);
        result.arguments.push_back({ reg, "operand", type_of(reg, "operand", space, false), space, detail });
    }
    if (changed) {
        result.result = ValueType::UInt64;
        result.results[0] = static_cast<uint8_t>(std::countr_zero(changed));
    }
    return result;
}

bool move_arguments(Signature& signature, std::span<const MovedOperand> moved)
{
    std::vector<Argument> arguments;
    for (Argument& argument : signature.arguments) {
        const auto operand = std::ranges::find(moved, argument.reg, &MovedOperand::to);
        if (operand != moved.end()) {
            if (operand->source.kind == OperandSource::Kind::Unknown)
                return false;
            if (operand->source.kind != OperandSource::Kind::Register)
                continue;
            argument.reg = operand->source.reg;
        }
        // One register can be the source of several.
        if (std::ranges::find(arguments, argument.reg, &Argument::reg) == arguments.end())
            arguments.push_back(std::move(argument));
    }
    signature.arguments = std::move(arguments);
    // Moves into registers that the caller may keep something in.
    if (signature.changed) {
        for (const MovedOperand& operand : moved)
            *signature.changed |= register_bit(operand.to % 64);
    }
    return true;
}

std::string declaration(const Signature& signature, bool is_x86)
{
    auto place = [&](uint8_t reg, ValueType type) {
        const bool is_word = type == ValueType::UInt32 || type == ValueType::Int32;
        if (is_x86)
            return register_name(true, reg);
        return reg >= first_vector_register ? std::format("D{}", reg - first_vector_register)
                                            : std::format("{}{}", is_word ? 'W' : 'X', reg);
    };
    const bool has_flag = signature.is_flag || signature.has_zero;
    std::string result(!signature.record.empty() ? signature.record
            : !signature.is_flag                 ? c_name(signature.result, Space::Unknown)
            : signature.is_true_if_not_zero      ? "AOTTrueIfNotZero"
                                                 : "bool");
    if (signature.never_returns)
        result = "void __noreturn";
    result += result.ends_with('*') ? "__usercall " : " __usercall ";
    // What a call that never comes back changes is of no interest, and would only end what the caller keeps in registers.
    if (signature.changed || signature.never_returns) {
        result += "__spoils<";
        for (Registers rest = signature.never_returns ? 0 : *signature.changed; rest; rest &= rest - 1) {
            const auto reg = static_cast<uint8_t>(std::countr_zero(rest));
            result += (result.ends_with('<') ? "" : ",") + place(reg, ValueType::UInt64);
        }
        result += "> ";
    }
    result += 'f';
    const std::string_view zero = is_x86 ? "zf" : "ZF";
    const bool has_second = signature.results[1] != StubSignature::no;
    if (!signature.record.empty() && !signature.never_returns) {
        result += std::format("@<0:{}", place(signature.results[0], ValueType::UInt64));
        if (has_second)
            result += std::format(",8:{}", place(signature.results[1], ValueType::UInt64));
        if (has_flag)
            result += std::format(",{}:{}", has_second ? 16 : 8, zero);
        result += '>';
    } else if (signature.is_flag && !signature.never_returns)
        result += std::format("@<{}{}>", signature.is_true_if_not_zero ? "0:" : "", zero);
    else if (signature.result != ValueType::Void && !signature.never_returns)
        result += !has_second
            ? std::format("@<{}>", place(signature.results[0], signature.result))
            : std::format("@<{}:{}>", place(signature.results[1], ValueType::UInt64),
                  place(signature.results[0], ValueType::UInt64));
    result += '(';
    std::vector<std::string_view> names;
    bool is_first = true;
    for (const Argument& argument : signature.arguments) {
        std::string name = argument.name;
        if (std::ranges::find(names, argument.name) != names.end())
            name += register_name(is_x86, argument.reg);
        names.push_back(argument.name);
        const std::string_view type = !argument.c_type.empty() ? argument.c_type : c_name(argument.type, argument.space);
        result += std::format("{}{}{}{}@<{}>", is_first ? "" : ", ", type, type.ends_with('*') ? "" : " ", name,
            place(argument.reg, argument.type));
        is_first = false;
    }
    return result + ')';
}

} // namespace bunaot

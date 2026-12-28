// What the engine's sources say about the stubs that all functions share: keys, registers, results
// (stubs/AOTStubKey.h, stubs/AOTStubFamilies.def). Only the files for stubs need this.
#pragma once

#include "aot_image.hpp"
#include "engine.hpp"
#include "numbers.hpp"
#include "x86.hpp"

#include <algorithm>

namespace bunaot {

struct StubKey {
    uint64_t bits { 0 };

    constexpr unsigned field(unsigned shift, unsigned width) const
    {
        return static_cast<unsigned>(bits >> shift & ((1ull << width) - 1));
    }
    unsigned immediate() const { return static_cast<uint32_t>(bits); }
    bool has_immediate() const { return field(32, 1); }
    unsigned operand_register_plus_one() const { return field(33, 6); }
    unsigned caller_frame() const { return field(39, 3); }
    unsigned count() const { return field(42, 6); }
    unsigned form() const { return field(48, 7); }
    unsigned family_plus_one() const { return field(55, 9); }
    unsigned family() const { return family_plus_one() - 1; }
    StubKey without_immediate() const { return { bits & ~uint64_t { 0xffffffff } }; }
    StubKey with_family(unsigned family) const { return { (bits & ((1ull << 55) - 1)) | uint64_t { family + 1 } << 55 }; }
    StubKey with_form_and_count(unsigned form, unsigned count) const
    {
        return { (bits & ~(0x1fffull << 42)) | uint64_t { form } << 48 | uint64_t { count } << 42 };
    }
};

// What the number in the register of the immediate is.
enum class ImmediateKind : uint8_t {
    None, RuntimeTableOffset, Name, SiteNumber, FieldRecordOffset, TextOffset, StringID, SlotKey, GlobalBindingNumber,
    FunctionID, StringCellOrKeyCell, StringCell, RegExpNumber, PrivateField, GlobalBindingOrBuiltinCell,
    DirectFunctionOffset, ClassRank, BuiltinCellNumber,
};

enum class Linkage : uint8_t { CalledByCode, InternalEntry, EnteredByRuntime, FrontEnd, Handler };

struct StubDetails {
    std::string_view text;
    std::string_view operands; // names, separated by commas
    ImmediateKind immediate;
    Linkage linkage;
    bool binds_every_immediate; // there is a stub for each one that the program uses
    uint16_t body;              // family whose code this one is another entry of, or itself
};

enum class StubResult : uint8_t { Nothing, Value, Double, Pair, Flags };

// Registers of the stubs of one family, for those keys whose fields in `axes` have these values.
struct StubSignature {
    static constexpr uint8_t no = 0xff;
    static constexpr uint8_t key = 0xfe; // the register that the key names

    uint16_t family;
    uint8_t axes;                  // 1 form, 2 count, 4 register, 8 frame, 16 whether it has an immediate
    std::array<int8_t, 5> values;  // of the axes in this order
    uint8_t operand_count;
    std::array<uint8_t, 8> operands; // vector registers from 32
    uint8_t immediate;
    StubResult result;
    std::array<uint8_t, 2> results;
    bool is_true_if_not_zero; // for flags
    bool has_calling_convention;

    // Whether the stubs of both take and return the same.
    bool is_like(const StubSignature& other) const
    {
        return operand_count == other.operand_count && operands == other.operands && immediate == other.immediate
            && result == other.result && results == other.results && is_true_if_not_zero == other.is_true_if_not_zero
            && has_calling_convention == other.has_calling_convention;
    }
    bool matches(StubKey stub) const
    {
        const std::array<int, 5> given {
            static_cast<int>(stub.form()),
            static_cast<int>(stub.count()),
            static_cast<int>(stub.operand_register_plus_one()) - 1,
            static_cast<int>(stub.caller_frame()),
            stub.has_immediate(),
        };
        for (unsigned axis = 0; axis < values.size(); ++axis) {
            if (axes >> axis & 1 && values[axis] != given[axis])
                return false;
        }
        return stub.family() == family;
    }
};

// The code of only one stub calls this operation. Others may jump to that one.
struct OperationOfStub {
    static constexpr uint8_t any = 0xff; // of them can

    uint16_t entry; // of the runtime table
    uint16_t family;
    uint16_t first_jumper;
    uint8_t jumper_count;
};

struct EngineStubs {
    uint32_t format_version;
    std::span<const StubDetails> details; // by family
    std::span<const StubSignature> x86_64;
    std::span<const StubSignature> arm64;
    std::span<const OperationOfStub> operations; // ascending in entry
    std::span<const uint16_t> jumpers;           // families
};

// What is known about a key.
enum class Certainty : uint8_t { Family, AllButFrame, AllButImmediate, Exact };

// A stub that images need not list, by its code.
struct CodeOfStub {
    uint64_t code;   // see SharedCodeReader::for_each_fingerprint()
    uint64_t key;
    uint16_t length; // in instructions
    bool is_without_numbers;
    Certainty certainty { Certainty::Exact };
};

// Of one build of the engine, in the order of the code.
struct CodeOfStubs {
    uint32_t format_version;
    Architecture architecture;
    std::array<uint8_t, 16> identity;
    std::span<const CodeOfStub> stubs;
};

// A function behind the runtime table, without operationAOT in front of its name (ir/schema/*.def).
enum class ValueType : uint8_t { Void, JSValue, Cell, UInt32, Int32, UInt64, Int64, Double, Pair, Pointer, Word };

struct RuntimeOperation {
    struct Parameter {
        std::string_view name;
        ValueType type;
        Space space;
    };
    std::string_view name;
    ValueType result;
    bool is_leaf; // is not given the instance
    uint8_t parameter_count;
    std::array<Parameter, 6> parameters;
};

struct StubTables {
    const EngineTables* names { nullptr };
    std::span<const StubDetails> details {};
    std::span<const StubSignature> signatures {}; // of one processor, ascending in family
    std::span<const OperationOfStub> operations {};
    std::span<const uint16_t> jumpers {};

    explicit operator bool() const { return names; }

    const StubFamily& family(StubKey key) const { return names->families[key.family()]; }

    const StubSignature* signature(StubKey) const;
    // What all stubs of a family have in common; nullptr if they differ in more than their keys.
    const StubSignature* signature_of_family(unsigned family) const;
    // Whether all fields of a key are ones that its family has.
    bool is_consistent(StubKey) const;
};

// Without details if this loader has none for that version.
StubTables stub_tables(const EngineTables& names, Architecture);

std::span<const CodeOfStubs> codes_of_stubs();

// Name of an operation without operationAOT, which some entries of the runtime table do not have.
std::string_view short_name_of_entry(std::string_view name);
const RuntimeOperation* find_operation(std::string_view name_of_entry);

// The operations behind the entries of the runtime table, and what they are given in which registers.
class Operations {
public:
    static constexpr unsigned most_arguments = 8;

    Operations(const EngineTables*, bool is_x86);

    const RuntimeOperation* operation(uint32_t entry) const
    {
        return entry < m_operations.size() ? m_operations[entry] : nullptr;
    }

    // Calls visit(register, parameter); a double has the number of its vector register + 32.
    template<typename Visit> void for_each_parameter(const RuntimeOperation& operation, Visit&& visit) const
    {
        unsigned integers = operation.is_leaf ? 0 : 1;
        uint8_t doubles = 32;
        for (unsigned index = 0; index < operation.parameter_count; ++index) {
            const RuntimeOperation::Parameter& parameter = operation.parameters[index];
            if (parameter.type == ValueType::Double)
                visit(doubles++, parameter);
            else if (integers < m_registers.size())
                visit(m_registers[integers++], parameter);
        }
    }

    Space space(uint32_t entry, unsigned reg) const;

private:
    std::span<const uint8_t> m_registers;
    std::vector<const RuntimeOperation*> m_operations;
};

} // namespace bunaot

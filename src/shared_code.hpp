// The code that all functions share: stubs, the thunks that put operands in place for them, and which operand of
// each is a number of what (stubs/AOTStubKey.h, stubs/AOTStubFamilies.def).
#pragma once

#include "annotations.hpp"
#include "aot_image.hpp"
#include "engine.hpp"
#include "instance.hpp"
#include "numbers.hpp"

namespace bunaot {

struct SharedEntry {
    uint32_t code_start; // in the first copy
    uint32_t code_end;   // 0 if only the next entry limits it
    std::string name;    // unique; empty if unknown
    std::string comment;
    std::string prototype;
    std::string folder {};
    bool noreturn { false };
    bool is_thunk { false };
    bool is_jump { false }; // a thunk that moves nothing
    bool is_poll_at_prologue { false }; // goes back to the start of its caller, not behind the call
    uint32_t row { none };  // of StubAddresses
    uint32_t body { none }; // code offset of the stub that a thunk ends in
    // Registers that a stub uses what its caller had in, and that it changes: bit n, vector registers from bit 32.
    uint64_t taken { 0 };
    uint64_t changed { 0 };
    uint64_t undeclared { 0 }; // those of `taken` that calls use and that its prototype does not have
};

// What a function of the shared code does with a register that it is given.
struct Parameter {
    Space space { Space::Unknown };
    uint32_t detail { 0 };              // see Numbers
    std::optional<uint64_t> constant {}; // a thunk sets the operand itself
};

class SharedCode {
public:
    // Calibrates the fields of the instance on the way.
    SharedCode(const Image&, InstanceLayout&, const Numbers&);

    // The names that fit this image; nullptr if there are none.
    const EngineTables* engine() const { return m_engine; }

    // Ascending. All places that functions, stubs or the image itself refer to.
    const std::vector<SharedEntry>& entries() const { return m_entries; }
    const SharedEntry* entry(uint32_t code_offset) const;
    // The offset in the first copy of the shared code for a target of a call; `none` if it is elsewhere.
    uint32_t offset_in_first_copy(uint32_t code_offset) const;

    // The meaning of a word that follows a call of the entry as an operand; Unknown if there is none.
    Parameter word_behind_call(uint32_t entry) const;

    // All registers of an entry that have a meaning. A thunk can set a register to a constant and yet take another
    // operand in it; then it is here twice, first with the constant.
    struct Operand {
        uint8_t register_number;
        Parameter parameter;
    };
    std::span<const Operand> operands(uint32_t entry) const;

    void add_code(std::vector<CodeItem>&) const;
    void annotate(Annotations&) const;

    const std::vector<std::string>& warnings() const { return m_warnings; }

private:
    uint32_t index_of(uint32_t code_offset) const;
    std::optional<uint32_t> last_step_before(uint32_t end, uint32_t start) const;

    const Image& m_image;
    const EngineTables* m_engine { nullptr };
    std::vector<uint32_t> m_copies;
    std::vector<SharedEntry> m_entries;
    std::vector<uint32_t> m_entry_at;       // by offset, `none` where no entry is
    std::vector<uint32_t> m_first_operands; // by entry, and the end
    std::vector<Operand> m_operands;
    std::vector<std::pair<uint32_t, Parameter>> m_words; // ascending in entry
    std::vector<Comment> m_comments; // offsets in the first copy
    std::vector<std::string> m_warnings;
};

} // namespace bunaot

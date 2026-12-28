// What lies behind the executable code: pooled constants, tables of string switches, jump tables; also the code and
// data for native calls and WebAssembly, and texts that are only there coded.
#pragma once

#include "annotations.hpp"
#include "aot_image.hpp"

namespace bunaot {

class Constants {
public:
    // Walks over all functions, because only the instructions that use a constant say where it starts and what it is.
    explicit Constants(const Image&);

    // The texts of the cases of a string switch by their numbers, for the table at a code offset. Nothing if there
    // is no table (stubs/AOTStringSwitchTable.h). A number that no text leads to has "".
    std::optional<std::vector<std::string>> string_switch(uint32_t code_offset) const;
    // The text that a constant of 8 bytes is a piece of; nothing if it is something else.
    std::optional<std::string> text(uint32_t code_offset) const;
    // For a comment where the constant is used: "s-secure", 0.5, 12. Nothing if it is no text and no number for sure.
    std::optional<std::string> describe(uint32_t code_offset) const;

    // Invocation and callbacks of native functions, WebAssembly.
    void add_code(std::vector<CodeItem>&) const;
    void annotate(Annotations&) const;

    enum class Kind : uint8_t {
        Unknown,
        Text,         // 8 bytes of a text
        Double,
        Value,        // a boxed number
        ValueOrDouble, // the bits do not say which
        Word,         // 8 bytes of something else
        StringSwitch,
        JumpTable,
    };
    struct Constant {
        uint32_t start; // code offset
        uint32_t size;  // reaches to the next constant that is used
        Kind kind;
    };
    // Ascending; only those that code refers to.
    const std::vector<Constant>& constants() const { return m_constants; }

    const std::vector<std::string>& warnings() const { return m_warnings; }

private:
    struct NativeCalls;

    void find_constants();
    const Constant* find(uint32_t code_offset) const;
    std::optional<NativeCalls> read_native_calls() const;
    std::optional<uint32_t> target_of_jump(uint32_t start, uint32_t end) const;
    void add_native_calls(std::vector<CodeItem>&) const;
    void add_wasm(std::vector<CodeItem>&) const;
    void annotate_constants(Annotations&) const;
    void annotate_native_calls(Annotations&) const;
    void annotate_wasm(Annotations&) const;
    void annotate_coded_texts(
        Annotations&, Section, uint64_t start, uint32_t count, std::string_view what, uint64_t first_number) const;

    const Image& m_image;
    std::vector<Constant> m_constants;
    std::vector<std::string> m_warnings;
};

// The end of code in [start, end) without the breakpoints that fill the space up to the next part.
uint32_t end_without_padding(const Image&, uint32_t start, uint32_t end);

// An instruction that refers to a place relative to itself.
struct PlaceUse {
    enum : uint8_t {
        address = 1,  // takes the address
        number = 2,   // arithmetic on a double
        compared = 4, // cmp r64
        loaded = 8,   // mov r64
        word = 16,    // anything else with 8 bytes
    };

    uint32_t place; // code offset, like `at`
    uint32_t at;
    uint8_t use; // 0 for a use that says nothing about the size
};

// Where the code in [start, end) uses places in [first, last).
void collect_uses(const Image&, uint32_t start, uint32_t end, uint32_t first, uint32_t last, std::vector<PlaceUse>&);
// The same for all functions and the shared code in front of them, ascending by place.
std::vector<PlaceUse> uses_in_functions(const Image&, uint32_t first, uint32_t last);

// ARM64: the code offset that an adrp at `at` and the add behind it make; nothing if there is no such pair.
std::optional<uint32_t> address_of_pair(const Image&, uint32_t at);

} // namespace bunaot

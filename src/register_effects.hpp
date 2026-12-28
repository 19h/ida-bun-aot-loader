// What shared code does with the registers of its caller. No table of the image says it, only the code of the stubs.
#pragma once

#include "code_walk.hpp"
#include "stub_tables.hpp"

#include <functional>
#include <memory>
#include <unordered_map>

namespace bunaot {

constexpr uint32_t mask_of_closure_number = 0x3fffff; // in the request for a function object, and in its word

// What a call of shared code does to the registers of its caller.
struct Effect {
    uint32_t kept { 0 };
    uint8_t cell { walk::no_register }; // gets the object that a stub makes
    bool returns { true };
    bool has_word { false }; // an operand stands behind the call
    // The register with the number of the function that a stub makes an object of, or the number.
    uint8_t closure { walk::no_register };
    uint32_t closure_number { none };
    // Registers with a value that a function gets as an argument, or that a property gets.
    uint32_t arguments { 0 };
    uint32_t properties { 0 };
};

// Where calls have what (stubs/AOTConvention.h).
struct Convention {
    uint32_t functions;  // registers that calls of compiled functions leave alone
    uint32_t operations; // the same for operations of the runtime
    uint8_t result;
    uint8_t callee; // the function object that is called
    uint8_t count;  // of the arguments that a function object is called with
    std::span<const uint8_t> arguments;
    std::span<const uint8_t> parameters; // of the runtime behind the instance

    static Convention of(bool is_x86)
    {
        using namespace x86;
        static constexpr std::array<uint8_t, 4> on_x86 { rdi, rsi, rdx, rcx };
        static constexpr std::array<uint8_t, 5> of_runtime_on_x86 { rsi, rdx, rcx, r8, r9 };
        static constexpr std::array<uint8_t, 8> on_arm64 { 0, 1, 2, 3, 4, 5, 6, 7 };
        constexpr uint32_t common = 1u << rbx | 1u << rbp | 1u << rsp | 1u << r13 | 1u << r14 | 1u << r15;
        return is_x86 ? Convention { common, common | 1u << r12, rax, r8, r10, on_x86, of_runtime_on_x86 }
                      : Convention { 0xbff80000, 0xbff80000, 0, 10, 9, on_arm64, std::span(on_arm64).subspan(1) };
    }
};

// Follows all ways through a stub.
class EffectFinder {
public:
    // `known` gives the effect of what other code can call, or nullptr if it is not known yet.
    // `values` says which parameter becomes the value of a property, by entry of the runtime table.
    EffectFinder(const walk::Decoder& decoder, uint32_t size_of_shared_code, std::optional<int32_t> closure_words,
        std::vector<uint32_t> values, unsigned most_instructions, std::function<const Effect*(uint32_t start)> known)
        : m_decoder(decoder)
        , m_convention(Convention::of(decoder.is_x86()))
        , m_size(size_of_shared_code)
        , m_closure_words(closure_words)
        , m_values(std::move(values))
        , m_most_instructions(most_instructions)
        , m_find_known(std::move(known))
    {
    }

    Effect find(uint32_t start) { return find(start, 0); }

private:
    static constexpr unsigned deepest = 3;

    struct Answer {
        Effect effect;
        bool is_complete; // no call was too deep to follow
    };
    // That jumps lead to.
    struct Place {
        uint32_t at;
        walk::State state; // what they agree on
        uint8_t cell;      // the register with a new object on any of the ways
    };
    struct Level {
        explicit Level(bool is_x86)
            : tracker(is_x86)
        {
        }
        walk::Tracker tracker;
        std::vector<uint32_t> pending {};
        std::vector<Place> known {};
        Effect effect {}; // of the ways so far
        bool has_two_cells { false };
    };

    // Calls that are too deep to follow make an answer careful. It counts for its depth only, and what is complete counts
    // for what is less deep as well: like this, the order in which the stubs are looked at makes no difference.
    Effect find(uint32_t start, unsigned depth);

    // The start of a list of free cells (heap/FreeList.h), which is a new object.
    static bool is_free_cell(const walk::Value& value);
    static uint8_t register_of_cell(const walk::Tracker& tracker);
    static void arrive(Level& level, uint32_t at);

    Effect follow(uint32_t start, Level& level, unsigned depth);
    // One step on a way. False if that ends there.
    bool take(const walk::Step& step, Level& level, uint32_t start, unsigned depth);
    // `mask` are the registers that what comes behind the stub leaves alone.
    static void leave(Level& level, uint32_t mask);

    // What another stub does after a jump to it.
    static void note_rest(const walk::Tracker& tracker, const Effect& rest, Effect& effect);
    // Marks the register that a value was in at the start of the stub.
    static void mark(const walk::Value& value, uint32_t& registers)
    {
        if (value.is(walk::Value::Kind::Entry))
            registers |= walk::bit_of(static_cast<uint8_t>(value.number));
    }
    static void note_uses(const walk::Tracker& tracker, const Effect& callee, Effect& effect);
    void note_call(const walk::Tracker& tracker, const walk::Step& step, Effect& effect) const;
    static void note_closure(const walk::Value& number, Effect& effect);
    // The word of a closure is read with the number that the stub was given.
    void note_closure(const walk::Tracker& tracker, const walk::Memory& memory, Effect& effect) const;

    // Elsewhere, the return address is no longer there or the stack is another one: that is the way to a handler of
    // exceptions.
    static bool is_call_in_tail_position(const walk::Tracker& tracker);

    // Through the runtime table, whose address is the first word of the instance.
    static bool calls_operation(const walk::Tracker& tracker, const walk::Step& step);

    const walk::Decoder& m_decoder;
    Convention m_convention;
    uint32_t m_size;
    std::optional<int32_t> m_closure_words; // field of the instance
    std::vector<uint32_t> m_values;
    unsigned m_most_instructions; // to follow for one stub
    std::function<const Effect*(uint32_t)> m_find_known;
    std::vector<std::unique_ptr<Level>> m_levels;
    std::array<std::unordered_map<uint32_t, Answer>, deepest> m_known; // by depth and start
    bool m_is_complete { true }; // the same for the answer that is being looked for
};

// The number of the function that a stub makes an object of, if it reads it from a register itself.
std::optional<uint32_t> closure_made_by(const Effect& effect, const walk::Tracker& tracker);

// By entry of the runtime table: which parameter becomes the value of a property. `none` if there is none.
std::vector<uint32_t> values_of_properties(const EngineTables* engine);

} // namespace bunaot

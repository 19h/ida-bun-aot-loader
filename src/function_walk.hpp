// The way through the code of the functions, with what is known about calls and comparisons on it.
#pragma once

#include "constants.hpp"
#include "functions.hpp"
#include "instance.hpp"
#include "objects.hpp"
#include "register_effects.hpp"
#include "shared_code.hpp"

#include <functional>
#include <unordered_map>

namespace bunaot {

constexpr uint64_t bit_of(Space space) { return uint64_t { 1 } << static_cast<unsigned>(space); }

// object/AOTCellFormat.h
constexpr int64_t offset_of_type = 5;
constexpr int64_t offset_of_shape_word = 0xc;
constexpr int64_t offset_of_first_field = 0x10;
constexpr int64_t offset_of_closure_word = 0x20; // of function objects that are not slim; the upper half is compared
constexpr uint32_t is_shape_with_known_keys = 0x80000000;
constexpr uint32_t is_not_marked = 0x00800000; // bit of a shape word that both variants of a shape differ in
constexpr uint32_t is_closure_number = 0x40000000;
constexpr uint64_t undefined_value = 10;
constexpr uint8_t boxed_slot = 0; // object/AOTSlotRepresentation.h
constexpr uint8_t slot_of_optional_bool = 13;
// Marks facts about the part of an object that has its fields out of line.
constexpr uint32_t is_extension = 0x80000000;

// What an instruction compares: a constant with a value that may just come from memory.
struct Comparison {
    uint32_t object { 0 }; // 0 if the value is not from memory
    uint32_t index { 0 };
    uint8_t base { walk::no_register };
    uint8_t scale { 1 };
    uint8_t width { 0 };
    int64_t displacement { 0 };
    uint32_t value { 0 };                // 0 if the instruction itself reads the memory
    std::optional<uint64_t> constant {};
    std::optional<uint32_t> place {};    // of a constant in the code
    walk::Condition condition { walk::Condition::Other }; // that the next instruction asks for
};

// The shape that an object has if a comparison finds equality.
std::optional<uint32_t> shape_tested_by(const Comparison& comparison, const Objects& objects);

// A comparison of 64 bits whose value no instruction in sight computes, with a constant below 64. In code for JavaScript
// that is a boxed value: null, false, true, undefined, or a test for one of the last two.
std::optional<uint32_t> small_value_tested_by(
    const walk::Step& step, const Comparison& comparison, const walk::Step* jump, const walk::Tracker& tracker);
// 0 can also be what marks an integer, without one.
inline bool is_boxed_integer(uint64_t number) { return number >> 32 == 0xfffe0000 && static_cast<uint32_t>(number); }
inline bool is_boxed_constant(uint64_t number)
{
    return number == 2 || number == 6 || number == 7 || number == undefined_value;
}

// Everything that both walks need and that does not depend on a function.
struct CodeFacts {
    CodeFacts(const Image& image, const InstanceLayout& instance, const SharedCode& shared, const Constants& constants)
        : image(image)
        , shared(shared)
        , constants(constants)
        , code(image.code())
        , decoder(image)
        , convention(Convention::of(image.is_x86()))
        , size_of_shared_code(image.header().shared_code_size)
        , closure_words(instance.field("closureWords"))
        , closure_cells(instance.field("closureCells"))
        , identifier_slots(image.header().format_version >= 10 ? instance.field("image.identifierSlots") : std::nullopt)
    {
        read_effects();
    }

    void read_effects();

    // What entries do with the values that they are given, by entry. It can take far more code to see that than to see
    // which registers they change.
    std::unordered_map<uint32_t, Effect> find_uses(std::vector<uint32_t> entries) const;

    // Which function objects are only made once and kept (object/AOTFunctionData.h: SparseNumberTable).
    void read_closure_cells();

    // Places in functions that something else goes to than a direct jump: handlers, resumption, tables of jumps.
    void read_other_labels();

    // The entry that throws because a variable has no value yet, if that is what the code at a place calls; else `none`.
    uint32_t error_thrown_at(uint32_t at) const;

    // Index of the entry of the shared code that a call goes to; `none` if it goes elsewhere.
    uint32_t entry_at(int64_t target) const;

    // The element of a table that a step loads, if a field of the instance has the address of the table.
    static std::optional<uint64_t> element_loaded_by(
        const walk::Step& step, const walk::Tracker& tracker, std::optional<int32_t> field, unsigned size);
    std::optional<uint32_t> closure_cell_loaded_by(const walk::Step& step, const walk::Tracker& tracker) const;

    const Image& image;
    const SharedCode& shared;
    const Constants& constants;
    std::span<const uint8_t> code;
    walk::Decoder decoder;
    Convention convention;
    uint32_t size_of_shared_code;
    // Fields of the instance.
    std::optional<int32_t> closure_words;
    std::optional<int32_t> closure_cells;
    std::optional<int32_t> identifier_slots;
    std::vector<uint32_t> closure_of_cell; // by its number in the table of function objects
    std::vector<Effect> effects; // by entry
    std::vector<bool> reads_property; // by entry: gives back the value of the property that it has the name of
    std::unordered_map<uint32_t, std::string> uninitialized; // by entry that throws: the variable that has no value yet
    std::vector<uint32_t> outside_entries; // ascending, like the next ones
    std::vector<uint32_t> table_targets;
};

// Gets every step in front of its effect, and calls and comparisons with what is known about them; not in the order of
// the addresses.
class CodeVisitor {
public:
    virtual ~CodeVisitor() = default;

    virtual void step(const walk::Step&, walk::Tracker&) = 0;
    // Of shared code. Returns the key that the call has as an operand, or 0.
    virtual uint32_t call(const walk::Step&, uint32_t index, walk::Tracker&) = 0;
    virtual void call_function(const walk::Step&, const walk::Tracker&) = 0;
    // Behind a call, before other code comes together with it.
    virtual void after_call(walk::Tracker&) { }
    // `jump` is the conditional jump behind it, or nullptr.
    virtual void compare(const walk::Step&, const Comparison&, const walk::Step* jump, walk::Tracker&) = 0;
    virtual bool is_string_switch(uint32_t place) const = 0;
    // At the end of each function.
    virtual void finish() = 0;
};

// The way through one function after the other.
//
// A block of code comes behind all blocks that lead to it, so that what all of them agree on is known at its start. In
// loops that is not possible: at the head of one, everything is unknown that changes anywhere in it.
class FunctionWalk {
public:
    FunctionWalk(const CodeFacts& code, const Objects& objects, CodeVisitor& visitor)
        : m_code(code)
        , m_objects(objects)
        , m_visitor(visitor)
        , m_tracker(code.decoder.is_x86(), code.identifier_slots)
    {
    }

    // In bytes. Larger ones are passed over: a walk takes up to 40 times the size of the code in memory, for each worker,
    // and the largest function seen has 0.9 MB.
    static constexpr uint32_t largest_function = 8 << 20;
    void walk(uint32_t start, uint32_t end);

private:
    struct Block {
        uint32_t at;             // code offset; `none` for the one that stands for all tables of jumps
        uint32_t first { 0 };    // steps
        uint32_t last { 0 };
        uint32_t first_edge { 0 };
        uint32_t last_edge { 0 };
        uint32_t written { 0 };  // registers
        uint32_t computed { 0 }; // those of them that an instruction computes
        uint32_t stack_stores { 0 };
        uint32_t state { none }; // what all blocks agree on that led here so far
        uint32_t end_of_loop { 0 }; // of the head of a loop: where the loop ends in m_order
        bool is_from_outside { false }; // something else can go here, with registers that nothing is known about
        bool is_table_target { false };
        bool falls_through { false };
        bool is_done { false };
    };

    bool is_inside(const walk::Step& step, uint32_t start, uint32_t end) const;
    bool returns(const walk::Step& call) const;

    void decode(uint32_t start, uint32_t end);

    // The jump behind a comparison is often the target of the one that skips the comparison. That one gets the place
    // where it really goes, so that the second jump belongs to the comparison alone. If a jump follows a conditional
    // one, `next` of the latter is where that leads.
    void skip_second_jumps(uint32_t start, uint32_t end);

    void find_blocks(uint32_t start, uint32_t end);

    uint32_t block_at(uint32_t at) const;

    // Loops become ranges of m_order that start with their head (Bourdoncle's weak topological order): the strongly
    // connected parts of the graph in the order of its edges, then the same for each part without its head.
    void order_blocks();

    struct Mark {
        uint32_t stamp { 0 };  // of the range that the block is in
        uint32_t number { 0 }; // order of the search, 0 if it was not there yet
        uint32_t low { 0 };
        uint32_t edge { 0 };   // to follow next
        bool is_open { false };
    };

    // Tarjan's search. It finds the parts from the last one on.
    void sort_parts(uint32_t first, uint32_t last, uint32_t stamp);

    // At the head of a loop: everything that a block of it changes.
    void forget_what_changes(uint32_t first, uint32_t last);

    void forget_slots_changed_by(const walk::Step& step, const walk::Value& stack, const walk::Value& frame);

    void walk_block(const Block& block, uint32_t start, uint32_t end);
    // Everything but jumps, calls and comparisons.
    void compute(const walk::Step& step, bool has_many_slots);

    bool is_in_frame(const walk::Memory& memory) const;

    // Code of modules stores more values in its frame than the tracker has room for, and then makes large objects of
    // them, all in one block. These functions know the slots of one such block.
    std::optional<int64_t> offset_in_frame(const walk::Memory& memory) const;
    void remember_slot(const walk::Step& step);
    uint32_t stored_in_slot(const walk::Memory& memory) const;

    // Slots in the frame that only one instruction writes have its value wherever they are read. This finds what
    // was stored in one; nullptr for others.
    uint32_t* single_slot(const walk::Memory& memory);
    static uint64_t key_of_slot(const walk::Memory& memory);

    void find_single_slots();

    // The state to another block, unless it is one that is already done: the head of a loop.
    void send(uint32_t target, std::optional<walk::State::Shape> fact = std::nullopt);

    // Of shared code or a function.
    void call(const walk::Step& step, bool returns);

    Comparison resolve(const walk::Step& step);

    // What to note about the register that a step loads with the reference to the fields out of line; 0 if it does not.
    uint32_t extension_loaded_by(const walk::Step& step);

    const CodeFacts& m_code;
    const Objects& m_objects;
    CodeVisitor& m_visitor;
    walk::Tracker m_tracker;
    std::vector<walk::Step> m_steps;
    std::vector<std::pair<uint32_t, uint8_t>> m_labels;
    std::vector<Block> m_blocks;  // in the order of the code
    std::vector<uint32_t> m_edges;
    std::vector<uint32_t> m_order; // in which the blocks are looked at
    std::vector<walk::State> m_states;
    std::vector<uint32_t> m_free_states;
    std::vector<std::pair<uint64_t, uint32_t>> m_single_slots; // place in the frame and value, ascending
    std::vector<uint64_t> m_addresses; // places in the frame whose address is taken
    std::unordered_map<int64_t, uint32_t> m_stored; // by offset in the frame: value of the slot
    // For order_blocks().
    std::vector<Mark> m_marks;
    std::vector<std::pair<uint32_t, uint32_t>> m_ranges;
    std::vector<uint32_t> m_nodes;
    std::vector<uint32_t> m_open;
    std::vector<uint32_t> m_path;
};

// Shares out the units so that each worker gets as much code as the others.
void for_all_units(
    const std::vector<Unit>& units, const std::function<void(size_t first, size_t last, unsigned worker)>& step);

} // namespace bunaot

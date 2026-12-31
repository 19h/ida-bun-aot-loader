// What stubs do to the registers of their callers, for their prototypes. The sources give the operands of a stub, but not
// always what it changes.
#pragma once

#include "register_use.hpp"
#include "shared_reader.hpp"

#include <atomic>

namespace bunaot {

struct StubEffects {
    Registers taken { 0 };   // what the caller has in them matters; to save a register is no use of it
    Registers changed { 0 }; // not the same when the stub returns
    Registers passed { 0 };  // still what the caller had in them at a call of something that is not known
    bool takes_stack { false }; // reads what the caller pushed
    // False also for a stub that ends in another way, as those that the runtime enters do; nothing is known of these.
    bool returns { false };

    bool operator==(const StubEffects&) const = default;
};

class StubEffectsFinder {
public:
    // `returning` says for each place whether it can return. `taken_by_operations` is by entry of the runtime table;
    // nothing for those that are not known.
    // `handlers` is the place of the tables of the handlers for slots in the instance.
    StubEffectsFinder(const Image&, const SharedCodeReader&, std::span<const uint32_t> entries,
        const std::vector<bool>& returning, std::span<const std::optional<Registers>> taken_by_operations,
        std::optional<int32_t> handlers);

    // These two keep all vector registers in the frame of the stub that calls them.
    void set_pair_for_vectors(uint32_t save, uint32_t restore)
    {
        m_save = save;
        m_restore = restore;
    }

    // Place in the instance of the address of the table with the functions of native bindings, which keep the same registers
    // as the operations of the runtime do.
    void set_table_of_native_functions(std::optional<int32_t> place) { m_place_of_native_functions = place; }

    // Of an operation that keeps almost everything for its caller, by entry of the runtime table; 0 for the others.
    void set_changed_by_operations(std::vector<Registers> changed) { m_changed_by_operations = std::move(changed); }

    // In the order of the entries.
    const std::vector<StubEffects>& run();
    // Of code that goes to these entries. After run().
    StubEffects of(uint32_t at) const;
    // Whether there was more to follow than any program needs. Then the most that code can do stands for all effects.
    bool has_given_up() const { return m_work > m_most_work; }

private:
    static constexpr uint32_t slot_tables = 22;
    static constexpr uint32_t slot_kinds = 28;

    struct Value;
    struct State;
    class Walk;

    // All walks together, in values of states that are copied or compared. Images of the compiler need less than 300 for each
    // byte of the stubs.
    static constexpr uint64_t work_for_byte = 1000;
    static constexpr uint64_t work_of_step = 64;

    uint32_t index_of(uint32_t at) const;
    std::span<const uint32_t> handlers_at(int64_t place) const;

    const Image& m_image;
    const SharedCodeReader& m_reader;
    const RegisterConvention& m_convention;
    std::span<const uint32_t> m_entries;
    const std::vector<bool>& m_returning;
    std::span<const std::optional<Registers>> m_taken_by_operations;
    std::vector<Registers> m_changed_by_operations;
    std::optional<int32_t> m_place_of_handlers;
    std::optional<int32_t> m_place_of_native_functions {};
    std::vector<uint32_t> m_handlers; // indices of entries, table after table
    uint32_t m_save { none };
    uint32_t m_restore { none };
    std::vector<StubEffects> m_effects;
    uint64_t m_most_work;
    mutable std::atomic<uint64_t> m_work { 0 };
};

} // namespace bunaot

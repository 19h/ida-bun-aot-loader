// Takes the code that all functions share apart: where something starts, which pieces only move operands, which
// registers are numbers, what never returns. It knows no names. Only the files for stubs need this.
#pragma once

#include "aot_image.hpp"
#include "stub_trace.hpp"

#include <limits>

namespace bunaot {

// Where a thunk takes the operand of a stub from.
struct OperandSource {
    enum class Kind : uint8_t { Register, Constant, Frame, Stack, Unknown };
    Kind kind { Kind::Unknown };
    uint8_t reg { 0 };           // that the caller has it in
    int32_t displacement { 0 };  // from the frame or stack pointer of the caller
    uint64_t constant { 0 };

    bool operator==(const OperandSource&) const = default;
};

struct MovedOperand {
    uint8_t to;
    OperandSource source;
};

// A piece of code that moves operands and jumps to a stub (stubs/AOTStubArgumentThunks.cpp), with everything that the
// other pieces do that it jumps through.
struct Thunk {
    uint32_t start;
    uint32_t end;
    uint32_t next; // where it jumps to
    uint32_t body; // the stub that this ends in
    uint32_t first_operand;
    uint32_t operand_count;
    bool has_fast_path; // answers itself where it can
    bool moves_nothing;
};

// What functions do with a place in the shared code.
struct TargetUse {
    uint32_t at;
    uint32_t calls { 0 };
    uint32_t jumps { 0 };
    uint32_t words { 0 };     // calls that a word follows as an operand
    uint32_t dead_ends { 0 }; // calls with a trap, a label or the end of the function behind them
    uint32_t constants { 0 }; // registers that hold a constant at one of them at least

    void add(const TargetUse& other)
    {
        calls += other.calls;
        jumps += other.jumps;
        words += other.words;
        dead_ends += other.dead_ends;
        constants |= other.constants;
    }
};

// The constants that functions give to a stub in one register.
struct GivenNumbers {
    uint32_t at;
    uint8_t reg;
    uint32_t count { 0 };
    uint64_t least { std::numeric_limits<uint64_t>::max() };
    uint64_t greatest { 0 };

    void add(uint64_t number, uint32_t times = 1)
    {
        count += times;
        least = std::min(least, number);
        greatest = std::max(greatest, number);
    }
    void add(const GivenNumbers& other)
    {
        count += other.count;
        least = std::min(least, other.least);
        greatest = std::max(greatest, other.greatest);
    }
};

class SharedCodeReader {
public:
    enum Mark : uint8_t {
        is_instruction = 1,
        is_behind_end = 2, // the code in front of it does not continue here
        is_branch_target = 4,
        is_thunk = 8,
        is_entry = 16,
        is_front = 32,    // saves the first operand in another register and runs into the entry behind it
        is_possible = 64, // an entry if its code is known, else the rest of something
    };

    SharedCodeReader(const Image& image, uint32_t runtime_entries, std::span<const uint32_t> copies)
        : m_image(image)
        , m_reader(
              image.code().first(std::min<uint64_t>(image.header().shared_code_size, image.code().size())), image.is_x86())
        , m_runtime_entries(runtime_entries)
        , m_copies(copies)
        , m_marks(m_reader.size())
    {
        decode();
    }

    const CodeReader& code() const { return m_reader; }
    uint32_t size() const { return m_reader.size(); }
    uint32_t runtime_entries() const { return m_runtime_entries; }

    // Thunks start here at the earliest. `last_stub` is the last place that the image has a key for.
    void read_thunks(uint32_t last_stub);
    void scan_functions();
    // Adds everything that the code itself shows to be an entry to the places that the caller knows.
    void find_entries(std::span<const uint32_t> known);

    uint32_t start_of_thunks() const { return m_start_of_thunks; }
    const std::vector<Thunk>& thunks() const { return m_thunks; } // ascending
    std::span<const MovedOperand> operands(const Thunk& thunk) const
    {
        return std::span(m_operands).subspan(thunk.first_operand, thunk.operand_count);
    }
    const Thunk* thunk(uint32_t at) const { return find_in(m_thunks, at, &Thunk::start); }
    const std::vector<TargetUse>& uses() const { return m_uses; } // ascending
    const TargetUse* use(uint32_t at) const { return find_in(m_uses, at, &TargetUse::at); }
    const std::vector<GivenNumbers>& numbers() const { return m_numbers; } // ascending

    bool has(uint32_t at, uint8_t marks) const { return at < m_marks.size() && (m_marks[at] & marks) == marks; }
    // For a place where there is an instruction.
    void add_entry(uint32_t at);
    void add_possible_entry(uint32_t at) { m_marks[at] |= has(at, is_entry) ? 0 : is_possible; }
    // If the code starts with moves that can be other entries of what follows them, that can be an entry too.
    void add_possible_entries_behind(uint32_t at);
    // Ascending; those that are only possible included.
    std::vector<uint32_t> entries_of_stubs() const;

    struct RuntimeCall {
        uint32_t at;
        uint32_t entry; // of the runtime table
    };
    const std::vector<RuntimeCall>& runtime_calls() const { return m_runtime_calls; } // ascending
    // The entry of the runtime table that this place does nothing but call or jump to.
    struct Head {
        uint32_t entry;
        bool passes_instance;
        bool is_jump;
        // The register of the caller that each one holds the value of there, Step::no if it is something else.
        std::array<uint8_t, 32> sources { registers_themselves() };

        static constexpr std::array<uint8_t, 32> registers_themselves()
        {
            std::array<uint8_t, 32> sources {};
            for (uint8_t reg = 0; reg < sources.size(); ++reg)
                sources[reg] = reg;
            return sources;
        }
    };
    std::optional<Head> head(uint32_t at) const { return head(at, Step::no, 0); }
    // The same for a register that holds a number.
    std::optional<Head> head(uint32_t at, uint8_t reg, uint32_t number) const;
    // A number that is set last in front of a jump that ends the code from here on, and where that jump goes.
    struct Tail {
        uint8_t reg;
        uint32_t number;
        uint32_t target;
        bool is_all;   // nothing else happens in front of the jump
        bool is_short; // a few instructions without a call do, for the most frequent case
        bool has_moves_behind; // between it and the jump
    };
    std::optional<Tail> tail(uint32_t at) const;
    // Where the word behind the call is in a register: the place behind the load of it, and the register.
    std::optional<std::pair<uint32_t, uint8_t>> word_of_call(uint32_t at) const;
    // The only constant that the length of a string is compared with.
    uint32_t compared_length(uint32_t at) const;
    void hash_code();
    // Hashes of the code from a place on, for each length at which an instruction ends: without the distances in it,
    // and also without the numbers that it loads or compares. Calls visit(count of instructions, end, hash, hash without
    // numbers). After hash_code().
    template<typename Visit> void for_each_fingerprint(uint32_t at, uint32_t end, uint32_t most, Visit&&) const;

    // Which places can return, if these never do. By offset.
    std::vector<bool> returning(std::span<const uint32_t> never) const;
    // Entries of the runtime table that the code of a stub calls, and that of places it jumps to if they are no entries.
    struct Operation {
        uint32_t entry;
        bool is_in_line; // no jump leads there, so that it is not in the code of another stub
    };
    std::vector<Operation> operations_called_by(uint32_t at) const;

private:
    struct Flow {
        uint32_t at;
        uint32_t target;
        Step::Kind kind;
        uint8_t length;
        bool is_padding;
        bool is_return;
    };

    template<typename T> static const T* find_in(const std::vector<T>& list, uint32_t at, uint32_t T::* member)
    {
        auto found = std::ranges::lower_bound(list, at, {}, member);
        return found != list.end() && (*found).*member == at ? &*found : nullptr;
    }
    static bool ends_flow(Step::Kind kind)
    {
        return kind == Step::Kind::Jump || kind == Step::Kind::JumpIndirect || kind == Step::Kind::End;
    }

    class FunctionScan;
    class MeetingPaths;
    using Sources = std::array<OperandSource, 32>;
    static Sources untouched()
    {
        Sources sources;
        for (uint8_t reg = 0; reg < sources.size(); ++reg)
            sources[reg] = { .kind = OperandSource::Kind::Register, .reg = reg };
        return sources;
    }

    // FNV-1a (tools/gen_stub_names.py).
    static constexpr uint64_t fnv_start = 0xcbf29ce484222325;
    static constexpr uint64_t fnv_prime = 0x100000001b3;
    struct CodeHash {
        uint64_t code; // without what depends on where it is
        uint64_t code_without_numbers;
    };
    CodeHash hash_of(uint32_t at) const;

    void decode();
    bool parse_piece(uint32_t at, Sources&, uint32_t& end, uint32_t& target, bool& has_fast_path) const;
    bool parse_piece(uint32_t at, Sources&, uint32_t& end, uint32_t& target, bool& has_fast_path, MeetingPaths&) const;
    bool add_thunk(uint32_t at);
    void drop_stubs_among_thunks();
    size_t flow_at(uint32_t at) const
    {
        return static_cast<size_t>(std::ranges::lower_bound(m_flow, at, {}, &Flow::at) - m_flow.begin());
    }
    // The moves that end right in front of a place and are entries themselves (stubs/AOTStubAssembler.cpp): one that saves
    // the first operand of the stub, and maybe a second one that gives it another. Places in m_flow, from the last.
    std::vector<size_t> fronts_of(size_t index) const;
    // A move between whole registers that something follows, by place in m_flow.
    std::optional<Step> move_at(size_t index) const;
    void mark_fronts(size_t index);

    const Image& m_image;
    CodeReader m_reader;
    uint32_t m_runtime_entries;
    std::span<const uint32_t> m_copies;
    std::vector<uint8_t> m_marks;
    std::vector<Flow> m_flow;
    std::vector<CodeHash> m_hashes; // of each in m_flow
    std::vector<RuntimeCall> m_runtime_calls;
    uint32_t m_start_of_thunks { 0 };
    std::vector<Thunk> m_thunks;
    std::vector<MovedOperand> m_operands;
    std::vector<TargetUse> m_uses;
    std::vector<GivenNumbers> m_numbers;
};

template<typename Visit>
void SharedCodeReader::for_each_fingerprint(uint32_t at, uint32_t end, uint32_t most, Visit&& visit) const
{
    uint64_t hash = fnv_start;
    uint64_t hash_without_numbers = fnv_start;
    size_t index = flow_at(at);
    for (uint32_t count = 1; count <= most && index < m_hashes.size(); ++count, ++index) {
        const Flow& flow = m_flow[index];
        if (flow.at != at || flow.length > end - at)
            break;
        at += flow.length;
        hash = (hash ^ m_hashes[index].code) * fnv_prime;
        hash_without_numbers = (hash_without_numbers ^ m_hashes[index].code_without_numbers) * fnv_prime;
        visit(count, at, hash, hash_without_numbers);
    }
}

} // namespace bunaot

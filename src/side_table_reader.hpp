// What the engine knows about the call sites of each function: handlers of exceptions, functions that were compiled
// in place, frames (image/AOTSideTableCodes.h, image/AOTCallSiteTable.h).
#pragma once

#include "aot_image.hpp"
#include "prefix_code.hpp"

namespace bunaot {

// ir/schema/image-tables.def
enum class CallSiteKind : uint8_t {
    Plain, Construct, TailCall, TailConstruct, FirstRead, InsideBuiltin, InsideCallee, InsideBuiltinCallee,
    ConstructInsideBuiltin, ConstructInsideBuiltinCallee, AwaitedCall,
};

enum class HandlerType : uint8_t { Catch, Finally, SynthesizedCatch, SynthesizedFinally };

// A place that code can throw at or that a stack trace can show. Sites are numbered: 0 is the function itself, then come
// the ones without code (suspension points, then one for each inline frame), then the others in the order of the code.
struct CallSite {
    uint32_t return_offset; // in the unit; what a call returns to, 5 behind the start of an access that can fault
    uint32_t number;
    uint32_t inline_frame;  // 0: the unit itself
    CallSiteKind kind;
    uint16_t builtin;       // that the code of the site belongs to; 0xffff if it has none
};

// A function that was compiled into another one.
struct InlineFrame {
    uint32_t parent;   // number of the frame around it, less than its own; they count from 1
    uint32_t function; // FunctionID; behind these, numbers of built-ins
    bool is_tail_call;
    bool is_construct;
};

// The sites [first_site, end_site) are in a `try` block.
struct HandlerRow {
    uint32_t first_site;
    uint32_t end_site;
    uint32_t target; // offset of the handler in the unit
    HandlerType type;
};

struct SideTable {
    enum Flag : uint8_t {
        HasInlineFrames = 1, HasHandlers = 2, HasFrameMaps = 4, HasCallSites = 8, HasPositions = 16,
        SpillsArgumentRegisters = 32, HasConstructedCallees = 128,
    };
    struct PrologueCheck {
        uint32_t call;   // of the poll, which returns to `resume` on x86-64
        uint32_t resume;
    };

    uint8_t flags { 0 };
    uint32_t frame { none };                       // row of section Frames
    std::vector<uint32_t> frame_changes {};        // where a frame begins or ends to exist
    uint32_t first_frame_map { 0 };                // words of section FrameMaps
    uint32_t frame_map_words { 0 };
    std::vector<std::pair<uint32_t, uint32_t>> constructed_callees {}; // site and FunctionID
    std::vector<PrologueCheck> prologue_checks {}; // for a stack overflow
    uint32_t sites_without_code { 0 };
    std::vector<InlineFrame> inline_frames {};     // from number 1 on
    std::vector<HandlerRow> handlers {};
    std::vector<CallSite> sites {};
    uint64_t end { 0 };                            // of the stream

    void clear();
};

// ImageFrame (image/AOTImageFormat.h): a row of section Frames.
struct FrameRow {
    uint32_t saved_registers;
    uint16_t start;
    uint16_t size; // in 16 bytes
};

// Throws if the table has none.
FrameRow frame_of(const Image&, const SideTable&);

// Section SideTables: one coded stream for each unit. Equal ones are there once.
class SideTableReader {
public:
    explicit SideTableReader(const Image&);

    uint32_t count() const { return static_cast<uint32_t>(m_places.size()); }
    uint32_t place(uint32_t unit) const { return m_places[unit]; }
    // Of these numbers and above, InlineFrame::function is a built-in.
    uint32_t function_count() const { return m_function_count; }

    enum class Parts : uint8_t { Head, All }; // Head: up to frame_map_words
    // Uses the room that the table already has.
    void read(uint32_t unit, SideTable&, Parts = Parts::All) const;

private:
    struct Stream;

    void read_places(const Image&);

    std::span<const uint8_t> m_section;
    std::span<const uint32_t> m_starts;
    PrefixCodes m_codes;
    std::vector<uint32_t> m_places;
    uint32_t m_function_count { 0 };
    uint32_t m_frame_count { 0 };
    uint64_t m_frame_map_words { 0 };
    uint32_t m_unit_of_offsets { 1 };
};

} // namespace bunaot

// Follows the ways through the code of one function, for what the tables of the image leave open.
#pragma once

#include "aot_image.hpp"
#include "shared_code.hpp"

namespace bunaot {

// Code offsets of one function.
struct CodeRange {
    uint32_t start;
    uint32_t end;

    bool contains(uint64_t offset) const { return offset >= start && offset < end; }
};

// A way that no jump shows, such as from a call that throws to the handler.
struct FlowEdge {
    uint32_t from; // start of an instruction
    uint32_t to;
};

// For each of `places`, whether the code can come back to it. They are starts of instructions, ascending.
std::vector<bool> find_loops(const Image&, CodeRange, std::span<const FlowEdge>, std::span<const uint32_t> places);

// The jump out of the function that the code at an offset comes to in any case, which is a tail call; `none` if there is
// a choice or a call in front of it.
uint32_t find_tail_call(const Image&, CodeRange, uint32_t from);

// Tells `finally` from `catch` where the engine gives both the same type, in functions that suspend
// (codegen/AOTExceptionEmitter.cpp). An exception that comes out of a `finally` is thrown on by ThrowAfterCleanup.
class CaughtExceptions {
public:
    enum class Kind : uint8_t { Unclear, Catch, Finally };

    CaughtExceptions(const Image& image, const SharedCode& shared)
        : m_image(image)
        , m_shared(shared)
    {
    }

    // For the handlers of one function, by their code offsets. The frame is what lies between the frame pointer and the
    // stack pointer.
    std::vector<Kind> classify(CodeRange, uint32_t frame_size, std::span<const uint32_t> handlers) const;

private:
    const Image& m_image;
    const SharedCode& m_shared;
};

} // namespace bunaot

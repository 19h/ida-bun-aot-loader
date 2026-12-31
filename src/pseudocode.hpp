// What only a decompiler needs.
#pragma once

#include "annotations.hpp"
#include "aot_image.hpp"

#include <span>

namespace bunaot {

// The polls (stubs/AOTStubsPolls.cpp) save all registers, also those that the caller has a value in. This says so for those
// whose type does not: a decompiler loses these values otherwise.
void complete_prototypes(const Image&, std::span<CodeItem>);

// A decompiler shows no comment of the disassembly, and little room is left behind a statement. So only calls get one,
// and only a short one.
struct PseudocodeComment {
    uint32_t function;    // code offsets: of the function that shows it, as CodeParts divides units,
    uint32_t code_offset; // and of the call, or of the place outside of the function where a jump goes
    std::string text;
};

// From the comments of the disassembly, before Annotations::finish() joins those at one address. Ascending by function,
// then by place.
std::vector<PseudocodeComment> comments_for_pseudocode(const Image&, std::span<const CodeItem>, std::span<const CodeTail>,
    std::span<const CodeExit>, std::span<const Comment>, std::span<const Line>);

// One array for all calls that use the same place, as long as the longest one, and none that overlap. Only of calls that are
// in the function itself and not in a piece that CodeParts makes another one of. Ascending.
std::vector<StackArray> arrays_for_pseudocode(
    std::span<const CodeItem>, std::span<const CodeTail>, std::vector<StackArray>);

} // namespace bunaot

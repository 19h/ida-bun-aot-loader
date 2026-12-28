// What functions take, and in which registers: the image states it only for the entries that functions are called
// through as values (Types::prototype), not for the bodies that compiled code calls directly.
#pragma once

#include "annotations.hpp"
#include "register_use.hpp"

namespace bunaot {

class Functions;
class SharedCode;

struct CompletedPrototypes {
    std::vector<std::string> declarations; // of the types that they use
    std::vector<std::string> warnings;
};

// Gives bodies the registers that their code reads before it writes to them, takes out of the prototypes of the entries
// what their code does not look at, and names parameters as the source does. `code` ascends.
CompletedPrototypes complete_prototypes(std::vector<CodeItem>& code, const Image&, const Functions&, const SharedCode&);

} // namespace bunaot

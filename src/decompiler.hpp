// Gives the decompiler of IDA what it does not take from the disassembly: names of registers, and comments.
#pragma once

#include "analysis.hpp"

#include <ida.hpp>
#include <pro.h>

#include <functional>

namespace bunaot {

// To be called behind every `done` of `count` functions.
using Progress = std::function<void(size_t done, size_t count)>;

// The decompiler is not there yet while a file is loaded. False if there is none, or one that this SDK cannot talk to,
// such as that of IDA 9.3.
bool start_decompiler(bool is_x86);

// All code finds the instance, the start of the cage and on ARM64 two constants in fixed registers. Prototypes have them
// as arguments, if functions got theirs; elsewhere they are variables, which get a name and a type here. `code` is where
// the code starts in the database.
void name_registers(ea_t code, const Image&, const Analysis&, bool has_prototypes, const Progress&);

void write_pseudocode_comments(ea_t code, const Analysis&, const Progress&);

} // namespace bunaot

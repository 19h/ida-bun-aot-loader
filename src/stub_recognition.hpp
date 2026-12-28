// Finds out which stubs the places are that an image has no key for: by their code, which the loader knows for some
// builds of the engine (tools/gen_stub_names.py), and by their order, which is that of the keys.
#pragma once

#include "shared_reader.hpp"
#include "stub_tables.hpp"

#include <map>

namespace bunaot {

struct KnownStub {
    StubKey key;
    Certainty certainty;
};

// The place of a stub among all others (stubs/AOTStubBlob.cpp): those with a bound immediate last, else by key.
std::pair<bool, uint64_t> order_of(const StubTables&, StubKey);

// Adds the stubs that it recognises to those that the image lists, by offset, and marks them as entries.
void recognise_stubs(const Image&, const StubTables&, SharedCodeReader&, std::map<uint32_t, KnownStub>&);

} // namespace bunaot

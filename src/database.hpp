// Writes what the analysis found into the database of IDA.
#pragma once

#include "analysis.hpp"
#include "options.hpp"

#include <ida.hpp>
#include <idp.hpp>
#include <diskio.hpp>

namespace bunaot {

// `offset` is where the image starts in the input file, `base` the address it is loaded at.
void write_database(linput_t*, uint64_t offset, ea_t base, const Image&, const Analysis&, const Options&);

// Corrects the absolute addresses that the image contains, after it was moved by `delta` to `base`. False if there is no
// image at this address.
bool move_addresses(ea_t base, adiff_t delta);

} // namespace bunaot

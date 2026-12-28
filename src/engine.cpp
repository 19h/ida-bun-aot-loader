#include "engine.hpp"

namespace bunaot {

namespace generated {
#include "aot_tables.inc"
}

std::span<const EngineTables> engine_tables() { return generated::engine_tables; }

} // namespace bunaot

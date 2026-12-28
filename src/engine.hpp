// Names of enumerators that images store by value; see tools/gen_tables.py.
#pragma once

#include <cstdint>
#include <span>
#include <string_view>

namespace bunaot {

struct StubFamily {
    enum : uint8_t { counted = 1, noreturn = 2, takes_immediate = 4, immediate_is_operation = 8 };

    std::string_view name;
    uint16_t first_form;
    uint8_t form_count;
    uint8_t min_count;
    uint8_t max_count;
    uint8_t flags;
};

struct EngineTables {
    uint32_t format_version;
    std::span<const StubFamily> families;
    std::span<const std::string_view> forms;
    std::span<const std::string_view> entries;        // of the runtime table
    std::span<const std::string_view> program_tables; // in the order of ProgramTables
};

std::span<const EngineTables> engine_tables();

} // namespace bunaot

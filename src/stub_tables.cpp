#include "stub_tables.hpp"

#include <algorithm>

namespace bunaot {

namespace generated {
inline constexpr uint8_t no = StubSignature::no;
inline constexpr uint8_t key = StubSignature::key;
#include "aot_operations.inc"
#include "aot_stub_names.inc"
#include "aot_stubs.inc"
} // namespace generated

std::span<const CodeOfStubs> codes_of_stubs()
{
    return generated::codes_of_stubs;
}

Operations::Operations(const EngineTables* tables, bool is_x86)
{
    static constexpr std::array<uint8_t, 6> x86_registers { x86::rdi, x86::rsi, x86::rdx, x86::rcx, x86::r8, x86::r9 };
    static constexpr std::array<uint8_t, most_arguments> arm64_registers { 0, 1, 2, 3, 4, 5, 6, 7 };
    m_registers = is_x86 ? std::span<const uint8_t>(x86_registers) : arm64_registers;
    if (!tables)
        return;
    m_operations.reserve(tables->entries.size());
    for (std::string_view name : tables->entries)
        m_operations.push_back(find_operation(name));
}

Space Operations::space(uint32_t entry, unsigned reg) const
{
    Space result = Space::Unknown;
    if (const RuntimeOperation* found = operation(entry)) {
        for_each_parameter(*found, [&](uint8_t given, const RuntimeOperation::Parameter& parameter) {
            result = given == reg ? parameter.space : result;
        });
    }
    return result;
}

const StubSignature* StubTables::signature(StubKey key) const
{
    for (const StubSignature& one : std::ranges::equal_range(signatures, key.family(), {}, &StubSignature::family)) {
        if (one.matches(key))
            return &one;
    }
    return nullptr;
}

const StubSignature* StubTables::signature_of_family(unsigned family) const
{
    const auto rows = std::ranges::equal_range(signatures, family, {}, &StubSignature::family);
    if (rows.empty() || !std::ranges::all_of(rows, [&](const StubSignature& one) { return one.is_like(rows.front()); }))
        return nullptr;
    return &rows.front();
}

bool StubTables::is_consistent(StubKey key) const
{
    constexpr unsigned caller_frames = 4;
    if (key.family() >= names->families.size())
        return false;
    const StubFamily& one = family(key);
    if (key.has_immediate()) {
        if (!(one.flags & StubFamily::takes_immediate))
            return false;
        if (one.flags & StubFamily::immediate_is_operation && key.immediate() / 8 >= names->entries.size())
            return false;
    }
    return key.form() < std::max<unsigned>(one.form_count, 1) && key.count() >= one.min_count
        && key.count() <= one.max_count && key.caller_frame() < caller_frames;
}

StubTables stub_tables(const EngineTables& names, Architecture architecture)
{
    StubTables tables { .names = &names };
    for (const EngineStubs& stubs : generated::engine_stubs) {
        if (stubs.format_version == names.format_version && stubs.details.size() == names.families.size()) {
            tables.details = stubs.details;
            tables.operations = stubs.operations;
            tables.jumpers = stubs.jumpers;
            tables.signatures = architecture == Architecture::X86_64 ? stubs.x86_64 : stubs.arm64;
        }
    }
    return tables;
}

std::string_view short_name_of_entry(std::string_view name)
{
    constexpr std::string_view prefix = "operationAOT";
    return name.starts_with(prefix) ? name.substr(prefix.size()) : name;
}

const RuntimeOperation* find_operation(std::string_view name_of_entry)
{
    const std::string_view name = short_name_of_entry(name_of_entry);
    const RuntimeOperation* found =
        std::ranges::lower_bound(generated::runtime_operations, name, {}, &RuntimeOperation::name);
    return found != std::end(generated::runtime_operations) && found->name == name ? found : nullptr;
}

} // namespace bunaot

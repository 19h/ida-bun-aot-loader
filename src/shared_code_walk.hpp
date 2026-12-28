// Instructions of the shared code one after the other, for searches that need no control flow.
#pragma once

#include "aot_image.hpp"
#include "arm64.hpp"
#include "x86.hpp"

#include <algorithm>

namespace bunaot {

// Offsets in the code where the shared code has a stub, with its start and its end. Between two of them there is
// nothing but code and padding.
inline std::vector<uint32_t> starts_of_shared_code(const Image& image)
{
    constexpr uint64_t size_of_stub_address = 16;
    const Header& header = image.header();
    std::vector<uint32_t> starts { 0, header.shared_code_size };
    const uint64_t count = header.section(Section::StubAddresses).size / size_of_stub_address;
    for (uint64_t index = 0; index < count; ++index) {
        uint64_t place = image.section_offset(Section::StubAddresses, index * size_of_stub_address + 8, 4);
        uint32_t offset = image.load<uint32_t>(place);
        if (offset < header.shared_code_size)
            starts.push_back(offset);
    }
    std::ranges::sort(starts);
    auto repeated = std::ranges::unique(starts);
    starts.erase(repeated.begin(), repeated.end());
    return starts;
}

// Calls step(offset, instruction) for the code between two offsets. What cannot be decoded is passed over.
template<typename Step>
void for_each_x86(std::span<const uint8_t> code, uint32_t first, uint32_t last, Step&& step)
{
    x86::Instruction instruction;
    for (uint32_t at = first; at < last;) {
        if (!x86::decode(code.subspan(at, last - at), instruction)) {
            ++at;
            continue;
        }
        step(at, instruction);
        at += instruction.length;
    }
}

template<typename Step>
void for_each_arm64(std::span<const uint8_t> code, uint32_t first, uint32_t last, Step&& step)
{
    for (uint32_t at = first & ~3u; at < last && last - at >= 4; at += 4)
        step(at, arm64::decode(load_from<uint32_t>(code, at)));
}

} // namespace bunaot

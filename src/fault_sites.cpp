#include "fault_sites.hpp"

#include "prefix_code.hpp"
#include "x86.hpp"

#include <algorithm>

namespace bunaot {

namespace {

enum Code : unsigned {
    StepStart, StepContinuation, NumberStart, NumberContinuation, LaterWordsCode, ShortWordLow, ShortWordHigh, LaterWordsVarint,
    code_count,
};

constexpr unsigned sites_in_block = 64;
constexpr size_t most_repeated_words = 61;

// The parts of section FaultSites.
struct Parts {
    std::span<const uint8_t> section;
    uint32_t count { load_from<uint32_t>(section, 0) };
    uint32_t first_word_count { load_from<uint32_t>(section, 4) };
    uint32_t default_second_word { load_from<uint32_t>(section, 8) };
    uint64_t blocks { (uint64_t { count } + sites_in_block - 1) / sites_in_block };
    uint64_t checkpoints { 16 }; // two words for each block: the offset in the code in front of it, and its place in `steps`
    uint64_t first_words { checkpoints + blocks * 8 };
    PrefixCodes codes {};
    std::span<const uint8_t> steps {};
};

Parts find_parts(std::span<const uint8_t> section)
{
    Parts parts { section };
    const uint64_t place_of_codes = parts.first_words + uint64_t { parts.first_word_count } * 4;
    const uint64_t place_of_steps = place_of_codes + load_from<uint32_t>(section, 12);
    if (place_of_codes > place_of_steps || place_of_steps > section.size()
        || parts.count > (section.size() - place_of_steps) * 8)
        fail("{} sites do not fit into {} bytes", parts.count, section.size());
    parts.codes = PrefixCodes(section.subspan(place_of_codes, place_of_steps - place_of_codes), code_count);
    if (parts.codes.size() != place_of_steps - place_of_codes)
        fail("the codes of the fault sites have {} bytes", parts.codes.size());
    parts.steps = section.subspan(place_of_steps);
    return parts;
}

// Second words are often those of a site shortly before. `repeated`: the ones of this block that can be referred to.
uint32_t read_second_word(const Parts& parts, PrefixReader& reader, std::vector<uint32_t>& repeated)
{
    const uint8_t code = reader.byte(LaterWordsCode);
    if (!code)
        return parts.default_second_word;
    if (code <= most_repeated_words) {
        if (code > repeated.size())
            fail("a fault site repeats word {} of {}", code, repeated.size());
        return repeated[code - 1];
    }
    uint32_t word;
    if (code == 63) { // the only one with a third word
        word = reader.number32(LaterWordsVarint, LaterWordsVarint);
        reader.number32(LaterWordsVarint, LaterWordsVarint);
        return word;
    }
    if (code == 62)
        word = reader.number32(LaterWordsVarint, LaterWordsVarint);
    else {
        const uint32_t low = reader.byte(ShortWordLow);
        word = (code - 64u) << 16 | uint32_t { reader.byte(ShortWordHigh) } << 8 | low;
    }
    if (repeated.size() < most_repeated_words)
        repeated.push_back(word);
    return word;
}

void read_block(
    const Parts& parts, size_t block, uint32_t functions_end, std::vector<uint32_t>& repeated, std::vector<FaultSite>& sites)
{
    auto checkpoint = [&](uint64_t number) { return load_from<uint32_t>(parts.section, parts.checkpoints + number * 4); };
    const bool is_last = block + 1 == parts.blocks;
    const uint64_t end = is_last ? parts.steps.size() : checkpoint(block * 2 + 3);
    uint64_t offset = checkpoint(block * 2);
    PrefixReader reader(parts.codes, parts.steps, checkpoint(block * 2 + 1), end);
    repeated.clear();
    const size_t first_site = block * sites_in_block;
    const size_t end_site = std::min<size_t>(first_site + sites_in_block, parts.count);
    for (size_t number = first_site; number < end_site; ++number) {
        const uint64_t step = reader.number(StepStart, StepContinuation);
        offset += step >> 2;
        if (!(step >> 2) || offset >= functions_end)
            fail("fault site {} is at 0x{:x}", number, offset);
        FaultSite& site = sites[number];
        site = { static_cast<uint32_t>(offset), (step & 1) != 0, (step & 2) != 0 };
        if (site.is_loop_poll)
            continue;
        const uint64_t word = reader.number(NumberStart, NumberContinuation);
        if (word >> 1 >= parts.first_word_count)
            fail("fault site {} has word {} of {}", number, word >> 1, parts.first_word_count);
        site.word = load_from<uint32_t>(parts.section, parts.first_words + (word >> 1) * 4);
        if ((word & 1) != (site.word >> 12 & 1))
            fail("fault site {} contradicts its word", number);
        if (word & 1)
            site.second_word = read_second_word(parts, reader, repeated);
    }
    reader.align();
    if (is_last ? reader.end() - reader.place() > 3 : reader.place() != end || offset != checkpoint(block * 2 + 2))
        fail("block {} of the fault sites does not end where it should", block);
}

} // namespace

std::vector<FaultSite> read_fault_sites(const Image& image)
{
    const std::span<const uint8_t> section = image.section(Section::FaultSites);
    if (section.empty())
        return {};
    const Parts parts = find_parts(section);
    std::vector<FaultSite> sites(parts.count);
    parallel_for(parts.blocks, [&](size_t first, size_t last, unsigned) {
        std::vector<uint32_t> repeated;
        for (size_t block = first; block < last; ++block)
            read_block(parts, block, image.header().functions_end, repeated, sites);
    });
    return sites;
}

SiteInstructions::SiteInstructions(const Image& image, std::span<const FaultSite> faults)
    : m_code(image.code())
    , m_faults(faults)
    , m_end(image.header().functions_end)
    , m_is_x86(image.is_x86())
{
}

const FaultSite* SiteInstructions::fault_at(uint32_t offset) const
{
    auto found = std::ranges::lower_bound(m_faults, offset, {}, &FaultSite::offset);
    return found != m_faults.end() && found->offset == offset ? &*found : nullptr;
}

std::optional<SiteInstructions::Place> SiteInstructions::find(uint32_t return_address) const
{
    constexpr uint32_t size_of_call = 5;
    constexpr uint32_t size_of_poll = 7;
    constexpr uint32_t longest_call = 8;
    if (return_address > m_code.size())
        return std::nullopt;
    if (!m_is_x86) {
        if (return_address < 4 || return_address % 4)
            return std::nullopt;
        const Place place { return_address - 4, return_address };
        const uint32_t word = load_from<uint32_t>(m_code, place.start);
        const bool is_bl = word >> 26 == 0x25;
        const bool is_blr = (word & 0xfffffc1f) == 0xd63f0000;
        return is_bl || is_blr || fault_at(place.start) ? std::optional(place) : std::nullopt;
    }

    x86::Instruction instruction;
    if (return_address >= size_of_poll) {
        const FaultSite* poll = fault_at(return_address - size_of_poll);
        if (poll && poll->is_loop_poll)
            return Place { return_address - size_of_poll, return_address };
    }
    if (return_address >= size_of_call) {
        // Nothing returns from a check for null; its address is as far in front as if it were a call.
        const uint32_t start = return_address - size_of_call;
        const FaultSite* fault = fault_at(start);
        if (fault && !fault->is_loop_poll && !fault->is_call()) {
            if (!x86::decode(m_code.subspan(start), instruction))
                return std::nullopt;
            return Place { start, start + instruction.length };
        }
        if (x86::decode(m_code.subspan(start), instruction) && instruction.is_call() && instruction.target(start) < m_end)
            return Place { start, return_address };
    }
    // The longest one that ends here has its prefix.
    std::optional<Place> found;
    for (uint32_t length = 2; length <= std::min(longest_call, return_address); ++length) {
        const uint32_t start = return_address - length;
        if (x86::decode(m_code.subspan(start), instruction) && instruction.length == length && instruction.is_indirect_call()
            && (length != 3 || m_code[start] >> 4 == 4))
            found = Place { start, return_address };
        if (found && length == 3)
            break;
    }
    return found;
}

} // namespace bunaot

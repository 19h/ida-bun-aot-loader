// Instructions at which a fault means something, and the instructions in front of return addresses
// (image/AOTFaultTable.cpp, image/AOTCodeSites.h).
#pragma once

#include "aot_image.hpp"

namespace bunaot {

// An instruction at which a fault means something: a check for null, or a loop that is asked to pause. Calls that throw
// if there is nothing to call are listed as well (image/AOTFaultTable.cpp).
struct FaultSite {
    uint32_t offset; // in the code
    bool has_no_frame;
    bool is_loop_poll;
    uint32_t word { 0 }; // ThrowSiteWord, if it is no loop poll
    uint32_t second_word { 0 };

    bool is_call() const { return !is_loop_poll && (word >> 5 & 7) == 5; }
};

// Section FaultSites, ascending. Throws if any of it does not fit.
std::vector<FaultSite> read_fault_sites(const Image&);

// Finds the instructions of call sites. The tables only say what they return to.
class SiteInstructions {
public:
    // The section can be read by somebody else as well; it must live as long as this.
    SiteInstructions(const Image&, std::span<const FaultSite>);

    struct Place {
        uint32_t start; // offsets in the code
        uint32_t end;
    };
    // Nothing if there is no call, check for null or loop poll for a return address.
    std::optional<Place> find(uint32_t return_address) const;

private:
    const FaultSite* fault_at(uint32_t offset) const;

    std::span<const uint8_t> m_code;
    std::span<const FaultSite> m_faults;
    uint32_t m_end;
    bool m_is_x86;
};

} // namespace bunaot

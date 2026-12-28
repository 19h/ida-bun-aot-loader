// Tables that the runtime looks addresses up in: accesses that can fault and what to throw then, suspended coroutines,
// returns out of stubs, handlers of slots, tables of methods (image/AOTFaultTable.cpp and others).
#pragma once

#include "annotations.hpp"
#include "aot_image.hpp"
#include "builtins.hpp"
#include "functions.hpp"
#include "instance.hpp"
#include "method_table.hpp"
#include "objects.hpp"
#include "side_tables.hpp"
#include "suspensions.hpp"

namespace bunaot {

// What goes wrong where a ThrowSiteWord is thrown, such as "d.slice is not a function", in words of this loader and not
// of the engine; nothing if the word makes no sense.
// The second word is only there if the first says so.
std::optional<std::string> text_of_throw(const Image&, uint32_t word, uint32_t second_word = 0);

class RuntimeMaps {
public:
    RuntimeMaps(const Image&, const InstanceLayout&, const Functions&, const Objects&);

    // Lines for the comment of a function: where it awaits or yields.
    std::string describe(uint32_t unit) const;
    void annotate(Annotations&) const;

    const std::vector<std::string>& warnings() const { return m_warnings; }

private:
    struct SlotJump {
        uint32_t at; // code offset
        uint32_t table;
    };

    void find_slot_jumps();

    void annotate_faults(Annotations&) const;
    void annotate_suspensions(Annotations&) const;
    void annotate_return_sites(Annotations&) const;
    void annotate_slot_handlers(Annotations&) const;

    const Image& m_image;
    const InstanceLayout& m_instance;
    std::vector<FaultSite> m_faults;
    std::optional<Suspensions> m_suspensions;
    std::optional<MethodTable> m_methods;
    std::vector<SlotJump> m_slot_jumps;
    std::vector<std::string> m_warnings;
};

} // namespace bunaot

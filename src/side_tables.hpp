// Comments on the call sites of each function: the source, handlers of exceptions, what was compiled in place.
#pragma once

#include "annotations.hpp"
#include "aot_image.hpp"
#include "builtins.hpp"
#include "control_flow.hpp"
#include "fault_sites.hpp"
#include "functions.hpp"
#include "modules.hpp"
#include "shared_code.hpp"
#include "side_table_reader.hpp"
#include "source_positions.hpp"

#include <map>
#include <unordered_map>

namespace bunaot {

class SideTables {
public:
    SideTables(const Image&, const Modules&, const Functions&, const Builtins&, const SharedCode&);

    // Lines for the comment of a function: its handlers, what was compiled into it, its frame.
    std::string describe(uint32_t unit) const;
    void annotate(Annotations&) const;

    const std::vector<std::string>& warnings() const { return m_warnings; }

private:
    struct Unit;
    struct Handler;
    struct Failures;

    std::string describe(const Unit&) const;
    std::string describe_inlined(const Unit&) const;
    std::string describe_frame(const SideTable&) const;
    std::vector<Handler> handlers_of(const Unit&) const;
    std::string_view name_of(const Unit&, const Handler&, bool is_in_finally) const;
    uint32_t start_of_body(const Unit&, const Handler&) const;
    bool throws_at_once(uint32_t handler) const;
    bool suspends(uint32_t unit) const;
    void find_cleanups();
    void describe_functions();
    void annotate_handlers(const Unit&, Annotations&) const;
    std::map<uint32_t, uint32_t> annotate_polls(const Unit&, Annotations&) const;
    void annotate_sites(const Unit&, const std::map<uint32_t, uint32_t>& tail_calls, Annotations&) const;
    std::string text_of_call(CallSiteKind, uint32_t start, uint32_t constructed) const;
    // Of InlineFrame::function; "" if nothing is known but its number.
    std::string name_of(uint32_t function) const;
    std::string text_of_unnamed(const Unit&, uint32_t function) const; // arrow at main.ts:12, for one that was inlined
    std::string text_of(const SourcePosition&) const; // main.ts:12:5
    // By the code offset of a call; `none` if it goes elsewhere.
    uint32_t unit_called_at(uint32_t code_offset) const;
    std::string_view shared_code_called_at(uint32_t code_offset) const; // name of the entry, or ""

    const Image& m_image;
    const Functions& m_functions;
    const Builtins& m_builtins;
    const SharedCode& m_shared;
    std::optional<SideTableReader> m_tables;
    std::optional<PositionReader> m_positions;
    std::optional<QuotedSources> m_quotes;
    std::vector<FaultSite> m_faults;
    std::optional<SiteInstructions> m_instructions;
    std::unordered_map<uint32_t, CaughtExceptions::Kind> m_caught; // by the code offsets of handlers of async functions
    std::vector<std::string> m_modules;      // names of the files for positions
    std::vector<std::string> m_descriptions; // by unit
    bool m_knows_instructions { false };     // nearly all sites have a call in front of them
    std::vector<std::string> m_warnings;
};

} // namespace bunaot

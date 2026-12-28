// Calls of a method that depend on the class of an object: which methods an instruction can call
// (image/AOTMethodTable.cpp, codegen/AOTCallEmitterDirect.cpp).
#pragma once

#include "annotations.hpp"
#include "aot_image.hpp"
#include "functions.hpp"
#include "instance.hpp"
#include "objects.hpp"

#include <map>
#include <set>

namespace bunaot {

class CodeSteps;

// Entry `origin` - shape of the object leads to the method. Many methods share the table, each has its own origin.
class MethodTable {
public:
    MethodTable(const Image&, const InstanceLayout&, const Functions&, const Objects&); // throws FormatError

    void annotate(Annotations&) const;

    const std::vector<std::string>& warnings() const { return m_warnings; }

private:
    struct Selector {
        uint32_t key;                    // StringID
        uint32_t lookup;                 // index of the unit that looks the method up, in the second part of the section
        std::vector<uint32_t> places {}; // in the first part
        uint32_t origin { none };        // place + shape, the same for all of them
    };
    struct Dispatch {
        uint32_t call; // code offset
        uint32_t origin;
    };
    struct Target {
        std::set<std::string> names;
        std::set<uint32_t> methods; // code offsets
    };
    // Of the guards that a method stands on: which classes they are for, and the name.
    using ClassesOfGuard = std::unordered_map<uint32_t, std::vector<std::pair<uint32_t, uint32_t>>>;

    uint32_t method_at(uint32_t place) const; // code offset; `none` for an empty place
    uint32_t key_in_lookup(uint32_t start, uint32_t end) const;
    uint32_t key_of_site(uint64_t site) const;
    const std::string& name_of(uint32_t key);
    std::map<uint32_t, uint32_t> read_selectors(); // number of the selector by lookup
    void read_places(const std::map<uint32_t, uint32_t>& selector_of_lookup);
    ClassesOfGuard read_guards(std::vector<bool>& is_class) const;
    void find_origins();
    std::optional<Dispatch> dispatch_at(CodeSteps&, uint32_t at, uint32_t end) const;
    void find_dispatches();
    void find_targets(const Functions&, const Objects&);

    const Image& m_image;
    const InstanceLayout& m_instance;
    const uint32_t m_table_words; // of the first part of the section
    const int64_t m_start;        // of the table, from the instance register
    const uint32_t m_shapes;      // those of layouts are below
    std::vector<Selector> m_selectors;
    std::unordered_map<uint32_t, uint32_t> m_guards;   // by place
    std::map<uint32_t, uint32_t> m_key_of_place;       // of those without a guard
    std::unordered_map<uint32_t, std::string> m_names; // by key, of all that annotate() needs
    std::vector<Dispatch> m_dispatches;
    std::unordered_map<uint32_t, Target> m_targets; // by origin; selectors can share one if no class has both
    std::vector<std::string> m_warnings;
};

} // namespace bunaot

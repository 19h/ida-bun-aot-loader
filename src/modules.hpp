// The modules of the program and what belongs to them: exports, variables in the statics, requests and literals
// (runtime/AOTModuleData.h, runtime/AOTOperationData.h).
#pragma once

#include "annotations.hpp"
#include "aot_image.hpp"
#include "builtins.hpp"
#include "instance.hpp"
#include "operation_data.hpp"

#include <map>
#include <unordered_map>

namespace bunaot {

class Objects;

enum class ModuleKind : uint8_t { SourceText, CommonJs, Data, RuntimeSource, Runtime, External };

struct Module {
    std::string path; // that the program finds it by, with its directories; "#12" for a module that has none
    ModuleKind kind;
    uint16_t flags;
    uint32_t body { none };        // FunctionID that the table states
    uint32_t body_source { none }; // source function of the body
    bool is_entry_point { false }; // of the program
    uint32_t value { none };       // offset in the statics of its namespace, or of module.exports
    uint32_t wrapped { none };     // the CommonJS module that this one only makes importable
    std::string file {};           // its path without what all have in common; "#12" if nothing gives it away
    std::string title {};          // the same for texts, and not the same as that of another module

    // Source of the engine's library that is compiled as parts of the program, and is no module of its own.
    bool is_library_file() const { return kind == ModuleKind::SourceText && (flags >> 13 & 3) == 2; }
    bool has_code() const { return kind <= ModuleKind::RuntimeSource && !is_library_file(); }
};

struct ModuleExport {
    uint32_t module;
    std::string name;
    uint32_t function { none }; // closure entry, if it is held as one
    uint32_t slot { none };     // offset in the statics otherwise
    uint32_t target { none };   // the module whose namespace it is, or that it comes from under some name
    uint8_t representation { 0 };
    bool is_synthetic { false }; // a property of module.exports or of a module of the engine
    uint64_t at { 0 };           // place of its row in the image
};

// A place in the statics (InstanceLayout, Area::Statics).
struct StaticVariable {
    std::string name;
    uint32_t module { none };
    uint8_t representation; // object/AOTSlotRepresentation.h
};

// Parts of the statics that hold elements of one kind (image/AOTStaticsLayout.cpp).
struct StaticRegion {
    uint32_t start;
    uint32_t end;
    uint32_t element; // size of one
    std::string_view what;
};

class Modules {
public:
    Modules(const Image&, const Builtins&, const InstanceLayout&);

    // In the order of the table, whose first rows are what the program was built from.
    const std::vector<Module>& modules() const { return m_modules; }
    // For comments: its path from where the program was built or in its package; "" for `none`.
    std::string label(uint32_t module) const;
    // The end of its path: chunk-5e8rh2dq, fs for node:fs, 12 for #12, types for @smithy/types/dist/index.js.
    std::string base_name(uint32_t module) const;
    const std::vector<ModuleExport>& exports() const { return m_exports; }

    // The module that a source function is written in; `none` where the image leaves it open. That is so for the
    // functions of library files, and for all if the bodies of the modules are not known.
    uint32_t module_of(uint32_t source) const;

    // Lines for the comment of its body: what it is, imports and exports.
    std::string describe(uint32_t module) const;

    // Names and owners of variables: what the image states, and what is added by set_variable().
    std::optional<StaticVariable> variable(uint32_t offset) const;
    void set_variable(uint32_t offset, StaticVariable variable) { m_variables.try_emplace(offset, std::move(variable)); }

    // Ascending, without overlaps. What is between them only the code tells.
    const std::vector<StaticRegion>& regions() const { return m_regions; }
    // For a comment on an access to the statics: the name of a variable, the literal that is kept there, or what kind
    // of place it is; "" if nothing says so.
    std::string describe_static(uint32_t offset, const Objects&) const;


    // Names that the image states for functions, FunctionID and name (table namedVariables). Empty if it was obfuscated.
    const std::vector<std::pair<uint32_t, std::string>>& named_functions() const { return m_named_functions; }

    // What the arguments of runtime operations mean: byte offsets in the tables `requests` and `data`. "" for an offset
    // where nothing starts.
    std::string request(uint32_t offset, const Objects& objects) const { return m_operation_data->request(offset, objects); }
    std::string data_literal(uint32_t offset, const Objects&) const { return m_operation_data->literal(offset); }
    // Name of a row of table globalBindings.
    std::string global_binding(uint32_t index) const;

    // Texts for the rows of the tables that belong here.
    void annotate(Annotations&) const;

    const std::vector<std::string>& warnings() const { return m_warnings; }

private:
    // The function around all others of a module.
    struct Body {
        uint32_t source;
        uint32_t module;
        uint32_t owner;       // the module of the functions behind it, up to the next body
        bool library_follows; // they can be of library files
    };

    template<typename Step> void attempt(std::string_view what, Step&&);

    void read_modules();
    void read_titles();
    void read_bodies();
    void read_exports();
    void read_named_variables();
    std::vector<std::pair<uint32_t, uint32_t>> pairs_of(std::string_view table) const;
    void read_regions();

    const Image& m_image;
    const Builtins& m_builtins;
    uint32_t m_size_of_statics;
    Table m_table;
    std::vector<Module> m_modules;
    std::vector<Body> m_bodies; // ascending
    std::unordered_map<uint32_t, uint32_t> m_stated_owners; // of source functions in table namedVariables
    std::vector<ModuleExport> m_exports;
    std::map<uint32_t, StaticVariable> m_variables;
    std::vector<StaticRegion> m_regions;
    std::vector<std::pair<uint32_t, std::string>> m_named_functions;
    std::optional<OperationData> m_operation_data; // made behind the modules, whose number it needs
    std::vector<std::string> m_warnings;
};

} // namespace bunaot

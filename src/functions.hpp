// The compiled functions: what each is, whose it is, and what to call it (object/AOTFunctionData.h).
#pragma once

#include "annotations.hpp"
#include "aot_image.hpp"
#include "builtins.hpp"
#include "modules.hpp"
#include "objects.hpp"
#include "source_text.hpp"

#include <unordered_map>
#include <unordered_set>

namespace bunaot {

class SharedCode;

// ir CodeRole. The image does not state it; it follows from the order of the FunctionIDs.
enum class Role : uint8_t {
    Body, CallEntry, ConstructEntry, AllocatingConstructEntry, CoroutineBody, ModuleStart, SlowBody, ParameterGuard,
    TableEntry, TableLookup,
    Other, // behind the closure entries, and the order of the FunctionIDs makes no sense
};

// Where the name of a function comes from, the most trustworthy first.
enum class NameSource : uint8_t {
    Module,      // it is the body of one
    Stated,      // functionNames, namedVariables
    Builtin,     // it implements one of the engine
    Member,      // of a class
    Field,       // of an object whose layout names the function
    Export,      // of a module
    Constructor, // of a class with a name
    Stored,      // code stores it under this name when it makes it
    Put,         // code passes it to an operation that defines a property
    Callback,    // code passes it to a call of this name
    Parent,      // only the function around it has a name
    Number,      // nothing but the module and the FunctionID
    None,
};

// One compiled function. A source function has several: its body, entries for calls, and so on.
struct Unit {
    uint32_t code_start;
    uint32_t code_end;
    uint32_t function { none }; // FunctionID
    uint32_t source { none };   // FunctionID of the source function
    uint32_t module { none };   // that the source function is from
    Role role { Role::Body };
    FunctionKind kind {};
    FunctionTrace trace {};
};

// A function value: runtime/AOTClosureWord.h and closureFacts.
struct Closure {
    uint32_t number;
    uint32_t function;   // FunctionID of the closure entry
    uint32_t code_start; // that calls go to
    uint8_t parameters;  // that the code expects
    bool takes_new_target;
    bool needs_new;      // a class constructor: not callable without `new`
    bool is_slim;        // captures are at +10h of the function object instead of +28h
    FunctionKind kind;
    uint32_t length;     // the property of the function object
    uint32_t captures;
};

class Functions {
public:
    Functions(const Image&, const Builtins&, const Modules&, const Objects&);

    // In the order of the code and of the image's numbers.
    const std::vector<Unit>& units() const { return m_units; }
    // The unit that contains a code offset; `none` if there is none.
    uint32_t unit_at(uint32_t code_offset) const;
    // Units of a source function, in the order of their FunctionIDs.
    std::span<const uint32_t> units_of(uint32_t source) const;

    // Nothing for a number that is not in the table or whose word makes no sense.
    std::optional<Closure> closure(uint32_t number) const;
    uint32_t closure_count() const;

    // Names that only the code gives away, for source functions. The best source wins, then the first one.
    void suggest_name(uint32_t source, NameSource, std::string name);
    // Code of `parent`, or what was inlined in it, makes a function of `source`.
    void suggest_parent(uint32_t source, uint32_t parent);
    // It may be code of `other` that makes it instead. Then nothing is said unless the numbers tell.
    void doubt_parent(uint32_t source, uint32_t other);
    // To be called behind the last suggestion and in front of everything below.
    void finish_names();

    // For comments: what the program calls the function, "get Foo.size", "module /a/b.js", "callback of map", or where
    // it is, "inside render"; "" if only its number is known.
    std::string label(uint32_t function) const;
    // The same, but "function #51939 of chunk-5e8rh2dq.js" instead of nothing.
    std::string mention(uint32_t function) const;
    NameSource source_of_name(uint32_t function) const;
    // The module that a function is written in; `none` if the image leaves it open.
    uint32_t module_of(uint32_t function) const;
    // What the program calls a captured variable, by the number of its slot in the function object; "" if the image does
    // not state it.
    std::string capture_name(uint32_t closure, uint32_t slot) const;
    // Identifiers for the parameters in the order of the source; "" for patterns and rest arrays. Nothing without a source.
    std::vector<std::string> parameter_names(uint32_t closure) const;
    // The function that contains the text of another one, as far as suggest_parent() gives it away; `none` otherwise.
    uint32_t parent_of(uint32_t source) const;
    // Unique identifiers, by unit.
    const std::string& name(uint32_t unit) const { return m_names[unit]; }

    // The functions with names, comments and folders.
    void add_code(std::vector<CodeItem>&, const SharedCode&) const;
    // "fn 12, id 988 of 37, entry for calls": the last line of a comment, for who looks something up in the tables.
    std::string numbers_of(uint32_t unit) const;
    void annotate(Annotations&) const;

    struct EntryPoint {
        uint32_t unit;
        std::string module;
    };
    const std::vector<EntryPoint>& entry_points() const { return m_entry_points; }

    const std::vector<std::string>& warnings() const { return m_warnings; }

private:
    struct Name {
        NameSource source { NameSource::None };
        std::string label;
        std::string identifier; // with the prefix, but not unique
    };
    struct Capture {
        uint32_t slot;
        uint32_t name; // StringID
    };
    struct SourceText {
        uint32_t closure;
        uint64_t start; // in the image
        uint64_t end;
    };

    template<typename Step> void attempt(std::string_view what, Step&&);

    void read_records();
    void read_roles();
    void read_owners();
    void read_owners_from_positions();
    void read_owners_in_runtime();
    void read_closures();
    void read_captures();
    void read_source_texts();
    std::vector<SourceText> texts_by_place() const;
    void read_facts();
    void read_names();

    uint32_t source_of(uint32_t function) const;
    FunctionKind kind_of(uint32_t source) const;
    std::span<const uint32_t> closures_of(uint32_t source) const;
    void set_name(uint32_t source, NameSource, std::string_view text);
    void set_member_name(uint32_t source, std::string_view text);
    bool can_be_around(uint32_t parent, uint32_t source) const;
    void choose_parents();
    void name_by_surroundings();
    std::string suffix(const Unit&) const;
    std::string name_of_virtual_call(uint32_t source) const;
    void find_entry_points();

    struct Details;

    std::string describe(uint32_t unit, const Details&) const;
    std::string describe_heading(uint32_t unit, const Details&) const;
    std::string describe_place(uint32_t unit, const Details&) const;
    std::string describe_parent(uint32_t parent) const;
    std::optional<std::vector<SourceParameter>> written_parameters(const Closure&) const;
    std::string describe_parameters(const Closure&, const Details&) const;
    std::string describe_captures(const Closure&) const;
    bool is_unused_entry(const Unit&, const SharedCode&) const;
    const SourceText* text_of(uint32_t closure) const;
    std::string_view source_text(const Closure&) const;
    std::string excerpt(const Closure&) const;
    std::string folder(uint32_t module) const;

    const Image& m_image;
    const Builtins& m_builtins;
    const Modules& m_modules;
    const Objects& m_objects;
    std::vector<Unit> m_units;
    std::vector<uint32_t> m_units_by_source; // by source function, then by FunctionID
    std::vector<uint32_t> m_sources;         // of the functions from the first closure entry on
    std::vector<Role> m_roles;               // of the same
    std::vector<uint32_t> m_closures_by_source;
    uint64_t m_closure_words { 0 };          // place of the word of closure 0
    uint32_t m_closure_count { 0 };
    Table m_fact_numbers;
    Table m_facts;
    Table m_large_counts;
    std::unordered_map<uint32_t, uint32_t> m_stated_modules; // of functions that Modules leaves open
    std::vector<std::vector<Capture>> m_capture_lists;
    std::unordered_map<uint32_t, uint32_t> m_captures; // from closure to list
    std::vector<SourceText> m_source_texts;            // ascending by closure
    std::unordered_map<uint32_t, uint32_t> m_class_of_constructor; // source function to layout index
    std::unordered_map<uint32_t, uint32_t> m_class_around; // source function to constructor: the text of the class has it
    std::unordered_map<uint32_t, uint32_t> m_field_of_getter;      // source function to key
    std::unordered_set<uint32_t> m_without_await;                  // source functions
    std::vector<Name> m_known;                         // by source function
    std::vector<std::pair<uint32_t, uint32_t>> m_parent_candidates; // source functions, and those that can be around them
    std::vector<std::pair<uint32_t, uint32_t>> m_parent_doubts;     // the same, but not found at the place itself
    std::unordered_map<uint32_t, uint32_t> m_parents;               // by source function
    std::vector<std::string> m_names;                  // by unit
    std::vector<EntryPoint> m_entry_points;
    std::vector<std::string> m_warnings;
};

} // namespace bunaot

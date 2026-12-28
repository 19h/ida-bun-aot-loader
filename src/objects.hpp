// Shapes of the objects that compiled code makes: layouts, classes and allocation sites (object/AOTLayoutData.h).
#pragma once

#include "annotations.hpp"
#include "aot_image.hpp"
#include "instance.hpp"
#include "modules.hpp"
#include "slots.hpp"

#include <map>
#include <unordered_map>
#include <unordered_set>

namespace bunaot {

enum class NameSource : uint8_t;

struct Field {
    std::string name;       // of the key, unique in its layout and fit for C
    uint32_t key { 0 };     // StringID; 0 if it has none
    uint32_t offset;        // in the object, or in its extension if is_out_of_line
    uint8_t representation; // slot::Representation
    bool is_out_of_line { false };
    uint32_t closure { none }; // number of the function that a field of representation DeferredClosure makes
    uint16_t flags { 0 };      // fieldIsOptional and its neighbours
    uint32_t type { 0 };       // place of its type in the program tables, for Objects::type_text()
    uint32_t held { none };    // number of the function that the field has in all objects of the layout

    bool is_optional() const { return flags & 1; }
    bool is_private() const { return flags >> 6 & 1; }
    bool is_brand() const { return flags >> 7 & 1; } // no property: marks the objects of a class with private names
};

struct Layout {
    enum class Kind : uint8_t { Record, Instance, Container, Environment, Closure, CoroutineFrame, BuiltinResult, ModuleNamespace };

    uint32_t shape { 0 };
    uint32_t index { none }; // layout index
    Kind kind { Kind::Record };
    uint32_t size { 0 };
    std::vector<Field> fields {};
    uint64_t at { 0 };              // place of its record in the image
    uint32_t extension { 0 };       // offset of the reference to the extension, which has the fields out of line; 0 if there is none
    uint32_t extension_size { 0 };
    uint32_t extra_properties { 0 }; // offset of the reference to properties that the layout does not know; 0 if there is none
    uint8_t reference { 0 };         // representation of both

    // The field whose slot starts there.
    const Field* field_at(uint32_t offset, bool is_out_of_line = false) const;
};

struct ClassMember {
    enum class Kind : uint8_t { Method, Getter, Setter };

    uint32_t key;      // StringID; 0 if the program computes it
    uint32_t function; // FunctionID of the closure entry; `none` if there is none
    Kind kind;
    bool is_static;
};

struct Class {
    uint32_t index;           // layout index
    uint32_t shape { 0 };     // 0 if no code makes instances
    std::string name {};      // empty if nothing gives it away
    bool is_named_like_objects { false }; // the name is what its constructor calls its objects: this.name = "NotFound"
    uint32_t constructor { none }; // FunctionID
    uint32_t parent { none }; // index of the class that the compiler expects to be extended
    std::vector<ClassMember> members {};
    std::vector<Field> static_fields {}; // offsets are in the statics
    uint64_t at { 0 };        // place of its record in the image
};

struct Allocation {
    uint32_t shape;
    uint32_t size;        // in bytes
    uint32_t constructor; // FunctionID of the constructor that it is made for; `none` for a literal
};

// Words that the parser of IDA has a meaning for.
bool is_reserved_in_c(std::string_view name);

class Objects {
public:
    Objects(const Image&, const InstanceLayout&, const Modules&);

    // Nothing for a number without a layout.
    // The same without a copy: nullptr for a number without a layout.
    const Layout* find_layout(uint32_t shape) const;
    // By ascending shape.
    const std::vector<Layout>& layouts() const { return m_layouts; }
    // For comments: the name of the class, or {a, b, c}.
    std::string label(uint32_t shape) const;
    std::string class_label(uint32_t layout_index) const;
    // The shape of a row of table allocationRows; `none` if there is no such row.
    uint32_t shape_of_allocation(uint32_t row) const;
    std::optional<Allocation> allocation(uint32_t row) const;
    // For comments: the name of the class, or {a, b, c} with the keys that the object is born with in their order.
    // The names of a run of properties (table propertyRuns), "a, b", by the number that code gives for it: 1 is the
    // first run. "" for 0, which is no run, and for a number that is not in the table.
    std::string property_run(uint32_t number) const;
    // What is known about the type of a field, "string | undefined"; "" if nothing is worth saying.
    std::string type_text(uint32_t type) const;

    // By ascending layout index.
    const std::vector<Class>& classes() const { return m_classes; }
    const Class* find_class(uint32_t layout_index) const;
    // Layout index of the class with a rank, which counts the classes; `none` if there is no such class.
    uint32_t class_of_rank(uint32_t rank) const { return rank < m_classes.size() ? m_classes[rank].index : none; }
    // What the program calls a member: "area", "get label", "static create".
    std::string member_label(const ClassMember&) const;

    // The type of an object of a shape among types(); "" if it has none.
    std::string_view type_of(uint32_t shape) const;
    // The same for its extension.
    std::string_view extension_type_of(uint32_t shape) const;
    const std::vector<StructType>& types() const { return m_types; }
    // The C types that types() uses and Types does not declare, in terms of JSCell.
    static std::vector<std::string> declarations();

    // What the tables say about names of functions: members of classes, constructors, fields.
    struct FunctionName {
        uint32_t function;
        NameSource source;
        std::string name; // Class.method
    };
    std::vector<FunctionName> function_names() const;

    // Places in the statics that belong to classes: where code keeps the class itself, and its static fields. For
    // Modules::set_variable(). Ascending.
    const std::map<uint32_t, StaticVariable>& static_variables() const { return m_static_variables; }

    void annotate(Annotations&) const;

    const std::vector<std::string>& warnings() const { return m_warnings; }

private:
    struct Record;

    Record read_record(uint64_t place) const;
    Record read_environment(uint64_t place) const;
    std::vector<Field> read_fields(uint64_t place, uint32_t count) const;
    void read_layout(const Record&, Layout&) const;
    void read_class(const Record&, Class&) const;
    std::string text_of_key(uint32_t key) const;
    std::string read_type(uint32_t type) const;
    std::string text_of_range(uint64_t offset) const;
    std::string text_of_test(uint8_t test, uint32_t operand) const;
    std::optional<Allocation> read_allocation(uint32_t row) const;
    std::string name_of_key(uint32_t key) const;
    uint32_t function_held_by(uint32_t type) const;
    static std::vector<const Field*> properties_of(const Layout&);
    std::string list_of_keys(std::span<const Field* const>, size_t count, bool with_types) const;
    std::vector<FunctionName> names_of_members(std::unordered_set<uint32_t>& named) const;
    std::string describe(const Layout&) const;
    std::string describe(const Class&) const;

    void read_layouts();
    void read_classes();
    void name_classes();
    void name_places_of_classes();
    void make_labels();
    std::vector<uint32_t> count_shape_tests() const;
    std::string words_of(std::span<const uint32_t> keys, size_t most) const;
    std::vector<std::string> identifiers_of_classes() const;
    void make_types();
    bool make_type(size_t place, const std::string& name);

    template<typename Step> void attempt(std::string_view what, Step&&);

    const Image& m_image;
    const Modules& m_modules;
    std::vector<Layout> m_layouts;
    std::vector<std::string> m_labels; // {a, b, c}, by the place in m_layouts
    std::vector<Class> m_classes;
    std::map<uint32_t, uint32_t> m_class_of_variable; // layout index by offset in the statics
    std::unordered_map<uint32_t, std::string> m_stored_name_of_class; // by layout index: code stores the class under it
    std::unordered_map<uint32_t, std::string> m_name_of_objects; // by layout index: see ClassPlaces
    std::map<uint32_t, StaticVariable> m_static_variables;
    std::vector<StructType> m_types;
    std::vector<uint32_t> m_type_of_layout; // by the place in m_layouts; `none` if it has none
    std::vector<uint32_t> m_extension_type_of_layout;
    std::vector<std::string> m_warnings;
};

} // namespace bunaot

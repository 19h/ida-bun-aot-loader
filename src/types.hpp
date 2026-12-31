// C types for a decompiler: the image, the instance and its runtime table, cells, and the calling conventions.
#pragma once

#include "annotations.hpp"

#include <span>
#include "aot_image.hpp"
#include "constants.hpp"
#include "engine_instance.hpp"
#include "functions.hpp"
#include "instance.hpp"
#include "numbers.hpp"
#include "shared_code.hpp"

namespace bunaot {

class Types {
public:
    Types(const Image&, const EngineInstance&, const InstanceLayout&, const SharedCode&, const Numbers&, const Constants&);

    // To be parsed in this order. A text that fails to parse leaves the others usable.
    const std::vector<std::string>& declarations() const { return m_declarations; }

    // Names for numbers in code, such as AOTKey for property keys, so that a decompiler can show them. To be made
    // behind the declarations; prototypes can use them.
    const std::vector<EnumType>& enums() const { return m_enums; }

    // C declaration of a function called `f` for the code that a closure names; "" if nothing certain is known.
    std::string prototype(const Closure&, Role) const;

    // Types of the header, the sections and the program tables, and of operands in the shared code.
    void annotate(Annotations&) const;
    // Operands with types in the code of functions, handlers and pieces; code offsets as in CodeItem.
    void annotate_function_code(Annotations&, std::span<const CodeItem>) const;

    // The words that say which shape an object has, for code that compares them.
    static EnumType enum_of_shapes(const Objects&);

    const std::vector<std::string>& warnings() const { return m_warnings; }

private:
    void declare_named_places();
    void declare_image();
    void declare_engine(const Constants&);
    void declare_operations();
    void make_enums();
    void make_enum_of_keys();
    EnumType enum_of_space(Space, std::string_view prefix) const;
    void annotate_data(Annotations&) const;
    void annotate_shared_code(Annotations&) const;

    const Image& m_image;
    const InstanceLayout& m_instance;
    const SharedCode& m_shared;
    const Numbers& m_numbers;
    const EngineInstance& m_engine_instance;
    std::vector<std::string> m_declarations;
    std::vector<EnumType> m_enums;
    std::vector<std::string> m_warnings;
};

} // namespace bunaot

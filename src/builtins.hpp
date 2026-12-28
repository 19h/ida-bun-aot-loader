// Names of the built-in functions and objects of the engine. An image has only their numbers (BuiltinID), and those
// belong to one build of the engine: the lists come from its executable, see tools/gen_builtins.py.
#pragma once

#include "aot_image.hpp"

namespace bunaot {

class Builtins {
public:
    explicit Builtins(const Image&);

    // A list was found whose kinds agree with everything that the image says about its numbers.
    bool is_known() const { return !m_names.empty(); }
    // Array.prototype.slice; "builtin #12" without a list.
    std::string name(uint32_t id) const;

    // Rows of table builtinCells: the cells that compiled code refers to by number.
    uint32_t cell_count() const { return m_cells.count; }
    std::string cell(uint32_t index) const;
    // Of a word of that table: kind << 24 | BuiltinID.
    std::string cell_key(uint32_t key) const;

    const std::vector<std::string>& warnings() const { return m_warnings; }

private:
    enum class Kind : uint8_t {
        Namespace, Constructor, Function, Prototype, Method, Accessor, DataProperty, Constant, NativeBinding,
    };

    struct Entry {
        Kind kind;
        std::string path;
    };

    bool fits_image() const;

    const Image& m_image;
    Table m_cells;
    std::vector<Entry> m_names;
    std::vector<std::string> m_warnings;
};

} // namespace bunaot

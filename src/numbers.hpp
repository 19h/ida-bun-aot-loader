// Constants in code are numbers of something: a property key, a string, a regular expression. This turns them into text.
#pragma once

#include "aot_image.hpp"
#include "builtins.hpp"
#include "functions.hpp"
#include "instance.hpp"
#include "modules.hpp"
#include "objects.hpp"
#include "regexps.hpp"

namespace bunaot {

// What a number counts. Which one an operand is follows from the function that it is passed to; see SharedCode.
enum class Space : uint8_t {
    Unknown,
    SiteCache,        // distance from the instance register to the answer of a site: siteAnswerIndices + 2 * site
    Name,             // property key
    StringCell,       // row of StringConstants
    KeyCell,          // row of keyCellIdentifiers
    String,           // StringID
    PackedText,       // up to 8 characters; the detail is their number
    TextOffset,       // offset in section Text; the detail is the length
    Character,        // UTF-16 unit
    RegExp,           // row of RegExps
    RegExpFlags,      // bits in the order dgimsuvy, bit 31 if matches are counted
    GlobalBinding,    // row of globalBindings
    BuiltinCell,      // row of builtinCells
    BuiltinCellKey,   // element of builtinCells
    BuiltinID,
    NativeResult,     // WrittenNativeResult, with a BuiltinID in it
    ThrowWord,        // ThrowSiteWord, and the second one in the upper half
    ErrorKind,
    RuntimeErrorKind,
    Allocation,       // row of allocationRows
    ClassLayout,      // layout index of a class
    ClassRank,
    PropertyRun,
    Slot,             // place of a field: its offset, bit 15 if it is out of line
    Closure,          // closure number
    FunctionID,
    DefinedMethod,    // which member of a class definition
    Module,
    Request,          // offset in table requests
    DataOffset,       // offset in table data
    StaticsOffset,
    JSValue,          // boxed value
    BigInt,           // row of bigIntConstants
    Type,
    RuntimeEntry,     // offset in the runtime table
    LinkTimeConstant,
    NativeBinding,
    DirectFunction,
    JSType,           // runtime/JSType.h
    TypedArrayType,   // runtime/TypedArrayType.h
};

// The enum that Types makes for the numbers of a space, as the type of an argument; "" if there is none.
std::string_view enum_of(Space);

// As JavaScript writes a number.
std::string text_of_double(double);
// Of a boxed value (JSCJSValue.h): undefined, true, 12, 0.5; nothing if it is a cell or no value.
std::optional<std::string> text_of_value(uint64_t);

// Letters, digits, _ and $ of a text with one _ for everything between them; x and the bytes as numbers if it has none
// of them.
std::string part_of_name(std::string_view text);

class Numbers {
public:
    Numbers(const Image&, const InstanceLayout&, const Builtins&, const Modules&, const Objects&, const Functions&, const RegExps&);

    // The number of things in a space, so that all its numbers are below; nothing if it has no such limit.
    std::optional<uint64_t> limit(Space) const;
    // Whether a number can be one of the space. This is what tells a wrong guess about an operand.
    bool is_valid(Space, uint64_t number, uint32_t detail = 0) const;

    // For a comment: .length, "text", /re/g, undefined, new {a, b}. Nothing if it is not valid or has no text. Safe on
    // several threads, like everything here.
    std::optional<std::string> text(Space, uint64_t number, uint32_t detail = 0) const;
    // The same without punctuation, for a part of a name: length. It consists of letters, digits, _ and $.
    std::optional<std::string> name(Space, uint64_t number, uint32_t detail = 0) const;

    // Property key of a site; 0 if it has none.
    uint32_t key_of_site(uint32_t site) const;
    // The value of a row of StringConstants; nothing for a row that does not exist or cannot be read.
    std::optional<std::string> string_constant(uint32_t row) const;
    // Where the characters of a string constant are in the image. None of them is coded, but most lie within a longer
    // text, such as the source of a module; a reference to one that starts at an item of Image::texts() shows in IDA.
    std::optional<uint64_t> place_of_string_constant(uint32_t row) const;

private:
    bool is_class(uint32_t layout_index) const;
    uint32_t class_of_rank(uint32_t rank) const;
    std::optional<std::string> describe(Space, uint64_t number, uint32_t detail) const;
    std::optional<std::string> plain(Space, uint64_t number, uint32_t detail) const;

    const Image& m_image;
    const InstanceLayout& m_instance;
    const Builtins& m_builtins;
    const Modules& m_modules;
    const Objects& m_objects;
    const Functions& m_functions;
    const RegExps& m_regexps;
    Table m_key_cells;
    Table m_bindings;
    Table m_big_ints;
    Table m_classes;
    uint32_t m_layout_indices { 0 };
    uint32_t m_class_groups { 0 }; // words in front of the rows of `classes`
    uint32_t m_property_runs { 0 };
    std::array<std::optional<uint64_t>, 64> m_limits {};
};

} // namespace bunaot

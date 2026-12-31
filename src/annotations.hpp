// What the analysis of an image found, in terms that do not depend on IDA. Places are offsets in the image.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace bunaot {

// Handler and Part: pieces of a function that CodeParts makes functions of their own. A handler of exceptions runs in the
// frame of its function.
enum class ItemKind : uint8_t { Function, Stub, Thunk, RegExp, FFI, WebAssembly, Handler, Part };

// Code that becomes a function. `code_*` count from the start of the code.
struct CodeItem {
    uint32_t code_start;
    uint32_t code_end; // 0 if nothing says where it ends; then it ends before the next one at the latest
    uint32_t index;    // of the unit, row of StubAddresses, regular expression; `none` if it has no number
    ItemKind kind;
    bool noreturn { false };
    bool is_jump { false };  // does nothing but jump to another function, with all operands in place
    uint8_t handler_kind { 0 }; // CodeParts::HandlerKind for a Handler: 1 catch, 2 finally, 0 unclear
    std::string name {};     // unique; empty if there is none
    std::string comment {};  // lines
    std::string prototype {}; // C declaration of a function called `f`; empty if unknown
    std::string folder {};   // path in the list of functions, separated by '/'
    uint64_t undeclared { 0 }; // registers that a stub reads though its prototype does not have them; see SharedEntry
};

// A jump that a decompiler does not follow, since it goes to a place in another function, or to a byte that is no
// instruction and stands where the compiler knows that nothing gets.
struct CodeExit {
    uint32_t from;
    uint32_t to;
    bool is_unreachable;
    auto operator<=>(const CodeExit&) const = default;
};

// A further piece of the function that starts at `function`, away from its first one.
struct CodeTail {
    uint32_t code_start;
    uint32_t code_end;
    uint32_t function;
};

// Values on the stack that a call is given the address of: the arguments of a native function.
struct StackArray {
    uint32_t function; // code offsets: of its start,
    uint32_t call;     // and of the call
    uint32_t offset;   // from the lowest place that the stack pointer has in the function
    uint32_t count;
    auto operator<=>(const StackArray&) const = default;
};

// What a comment is about. Several at one address are joined in this order.
enum class Topic : uint8_t {
    Source,   // text of the program: d.slice()
    Property, // key that is read, written or called: .slice
    Argument, // other constants in readable form: "text", /re/, new {a, b}
    Call,     // what is called or run in place
    Control,  // exceptions, awaits, polls, cases of a switch
    Data,     // meaning of a memory operand
    Note,
};

struct Comment {
    uint64_t at;
    Topic topic;
    std::string text; // one line
};

// A line of its own in front of an address.
struct Line {
    uint64_t at;
    std::string text;
};

struct DataName {
    uint64_t at;
    std::string name;
};

enum class ReferenceKind : uint8_t { Call, Jump, Data };

struct Reference {
    uint64_t from; // start of an instruction or data item
    uint64_t to;
    ReferenceKind kind;
};

// Elements of one type behind each other. The type is one that Types declares, or byte, word, dword, qword, double.
struct DataItem {
    uint64_t at;
    std::string_view type;
    uint32_t count;
};

enum class OperandKind : uint8_t {
    Member,   // [register + x]: member of the struct `type` at x + delta
    Constant, // enumerator of the enum `type`
    Callee,   // the function that an indirect call goes to has the type `type`
};

struct Operand {
    uint64_t at; // start of the instruction
    uint8_t number;
    OperandKind kind;
    std::string_view type;
    int32_t delta { 0 };
};

// For the types of a database: members ascend and do not overlap; what is between them is padding.
struct StructMember {
    std::string name;
    std::string type; // C, declared by Types or built in
    uint32_t offset;
    uint32_t count { 1 }; // of elements, of an array if it is not 1
    std::string comment {};
};

struct StructType {
    std::string name;
    uint32_t size;
    std::vector<StructMember> members;
    std::string comment;
};

struct Enumerator {
    std::string name; // unique among all enumerators of the image
    uint64_t value;
};

struct EnumType {
    std::string name;
    uint8_t size; // in bytes
    std::vector<Enumerator> values;
};

struct Annotations {
    std::vector<Comment> comments;
    std::vector<Line> lines;
    std::vector<DataName> names;
    std::vector<Reference> references;
    std::vector<DataItem> data;
    std::vector<Operand> operands;

    void comment(uint64_t at, Topic topic, std::string text) { comments.push_back({ at, topic, std::move(text) }); }

    // For the types of `data` and `operands`: text that lives as long as this. Give string literals directly.
    std::string_view intern(std::string_view text)
    {
        auto known = m_texts.find(std::string(text));
        return known != m_texts.end() ? *known : *m_texts.emplace(text);
    }

    void append(Annotations&&);

    // Sorts everything by address, removes repetitions, and leaves one comment for each address.
    void finish();

private:
    std::unordered_multiset<std::string> m_texts; // of equal ones all stay when two are united, since views may refer to each
};

} // namespace bunaot

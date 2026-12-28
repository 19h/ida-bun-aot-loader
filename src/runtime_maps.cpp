#include "runtime_maps.hpp"

#include "arm64.hpp"
#include "x86.hpp"

#include <algorithm>

namespace bunaot {

// ---- ThrowSiteWord (runtime/AOTOperationData.h) ----------------------------------

namespace {

enum class ThrowKind : uint8_t {
    NullishRead, NullishWrite, NullishIterate, NullishSpread, UninitializedBinding, NotAFunction, ErrorWithMessage,
    NullishUpdate,
};

struct ThrowSiteWord {
    uint32_t bits;
    uint32_t second;

    static constexpr unsigned representation_of_runtime_error = 11;

    unsigned register_number() const { return bits & 31; }
    ThrowKind kind() const { return static_cast<ThrowKind>(bits >> 5 & 7); }
    unsigned representation() const { return bits >> 8 & 15; }
    bool is_wide() const { return bits >> 12 & 1; }
    bool callee_is_read_from_receiver() const { return bits >> 14 & 1; }

    bool throws_runtime_error() const
    {
        return kind() == ThrowKind::ErrorWithMessage && representation() == representation_of_runtime_error;
    }
    // The compiler proved a type. If it was wrong, the process stops.
    bool stops_at_false_proof() const
    {
        return kind() == ThrowKind::ErrorWithMessage && !throws_runtime_error() && callee_is_read_from_receiver();
    }

    // StringID, or the word about a false proof; `none` if there is none.
    uint32_t argument() const
    {
        constexpr uint32_t narrow_none = 0x1ffff;
        if (is_wide())
            return second;
        if (kind() == ThrowKind::UninitializedBinding && callee_is_read_from_receiver())
            return register_number() << 17 | bits >> 15;
        return bits >> 15 == narrow_none ? none : bits >> 15;
    }
};

// ir/schema/program-records.def
constexpr std::string_view error_kinds[] {
    "Error", "EvalError", "RangeError", "ReferenceError", "SyntaxError", "TypeError", "URIError", "AggregateError",
};

// RuntimeErrorKind. {} is the name if there is one.
struct RuntimeErrorText {
    std::string_view with_name;
    std::string_view without_name;
};
constexpr RuntimeErrorText runtime_errors[] {
    { "cannot access {} before initialization", "cannot access a variable before initialization" },
    { "", "assignment to a constant" },
    { "", "super() must be called before this is used" },
    { "", "super() was called twice" },
    { "", "cannot delete a property of super" },
    { "{} is not defined", "a variable is not defined" },
    { "", "assignment to an import" },
    { "cannot destructure .{} of null or undefined", "cannot destructure null or undefined" },
    { "the constructor of {} returned no object", "a derived constructor returned no object" },
    { "", "a static member cannot be called prototype" },
    { "", "the result of an iterator is no object" },
    { "", "the iterator of yield* has no throw method" },
    { "", "an iterator is no object" },
    { "", "read of a private field that the object does not have" },
    { "", "write of a private field that the object does not have" },
    { "", "a private member of another class" },
    { "", "a private field exists already" },
    { "", "assignment to a private method" },
    { "", "a private accessor has no getter" },
    { "", "a private accessor has no setter" },
    { "", "#x in a value that is no object" },
    { "", "the result of a spread is no object" },
    { "{} was left out of the executable", "a function was left out of the executable" },
    { "{} was not compiled into the executable", "a function was not compiled into the executable" },
    { "", "a value of an async iteration has no iterator" },
    { "", "an iterator of an async iteration is no object" },
    { "", "a value of `using` is no object" },
    { "", "a value of `using` has no dispose method" },
    { "", "the dispose method of a value of `using` is not callable" },
};

// ProofSource (ir/schema/code-operations.def), by what the program calls it.
constexpr std::string_view proof_sources[] {
    "parameter", "result of a call", "field", "variable", "captured variable", "variable", "element", "result of a call",
    "value", "value", "value", "result of a call", "value",
};

// FalseProofWord and KindsOfProof: which value has which type; nothing if there is no such source.
struct Proof {
    std::string_view source;
    std::string type;
};

std::optional<Proof> proof_of(ThrowSiteWord word)
{
    static constexpr std::string_view types[] {
        "undefined", "null", "false", "true", "an integer", "a number", "a number", "a string", "a symbol", "a bigint", "an object",
        "a string", "a symbol",
    };
    uint32_t argument = word.argument();
    uint32_t source = word.is_wide() ? argument >> 17 : argument & 15;
    uint32_t type = word.is_wide() ? (argument & 0x3ff) | (argument >> 16 & 1) << 10 : argument >> 4;
    if (source >= std::size(proof_sources) || type >> std::size(types))
        return std::nullopt;
    Proof proof { proof_sources[source], {} };
    std::string_view last;
    auto add = [&](std::string_view name) {
        if (name != last)
            (proof.type += proof.type.empty() ? "" : " or ") += name;
        last = name;
    };
    constexpr uint32_t booleans = 3 << 2;
    constexpr uint32_t integer = 1 << 4;
    constexpr uint32_t other_numbers = 3 << 5;
    for (uint32_t bit = 0; bit < std::size(types); ++bit) {
        if (!(type >> bit & 1) || (1u << bit == integer && type & other_numbers))
            continue;
        if (1u << bit & booleans && (type & booleans) == booleans)
            add("a boolean");
        else
            add(types[bit]);
    }
    return proof;
}

} // namespace

std::optional<std::string> text_of_throw(const Image& image, uint32_t bits, uint32_t second_word)
{
    const ThrowSiteWord word { bits, second_word };
    if (word.stops_at_false_proof()) {
        std::optional<Proof> proof = proof_of(word);
        if (!proof)
            return std::nullopt;
        if (proof->type.empty())
            return std::format("type check failed: {}", proof->source);
        return std::format("type check failed: {} is not {}", proof->source, proof->type);
    }
    std::optional<std::string> name;
    if (uint32_t id = word.argument(); id != none) {
        name = image.string(id);
        if (!name)
            return std::nullopt;
        name = printable(*name, 160);
    }
    auto of_member = [&](std::string_view what) {
        if (!name)
            return std::format("cannot {} a property of null or undefined", what);
        return is_identifier(*name) ? std::format("cannot {} .{} of null or undefined", what, *name)
                                    : std::format("cannot {} [{}] of null or undefined", what, quoted(*name));
    };
    switch (word.kind()) {
    case ThrowKind::NullishRead: return of_member("read");
    case ThrowKind::NullishWrite: return of_member("write");
    case ThrowKind::NullishIterate: return "null or undefined is not iterable";
    case ThrowKind::NullishSpread: return "cannot spread null or undefined";
    case ThrowKind::NullishUpdate: return "cannot update a property of null or undefined";
    case ThrowKind::UninitializedBinding:
        return std::format("cannot access {} before initialization", name.value_or("a variable"));
    case ThrowKind::NotAFunction: return std::format("{} is not a function", name && !name->empty() ? *name : "the callee");
    case ThrowKind::ErrorWithMessage: break;
    }
    if (!word.throws_runtime_error()) {
        if (word.register_number() >= std::size(error_kinds))
            return std::nullopt;
        return name && !name->empty() ? std::format("{}: {}", error_kinds[word.register_number()], *name)
                                      : std::string(error_kinds[word.register_number()]);
    }
    if (word.register_number() >= std::size(runtime_errors))
        return std::nullopt;
    const RuntimeErrorText& text = runtime_errors[word.register_number()];
    if (!name || name->empty() || text.with_name.empty())
        return std::string(text.without_name);
    return std::vformat(text.with_name, std::make_format_args(*name));
}

RuntimeMaps::RuntimeMaps(
    const Image& image, const InstanceLayout& instance, const Functions& functions, const Objects& objects)
    : m_image(image)
    , m_instance(instance)
{
    auto attempt = [&](std::string_view what, auto&& work) {
        try {
            work();
            return true;
        } catch (const FormatError& error) {
            m_warnings.push_back(std::format("cannot read the {}: {}", what, error.what()));
            return false;
        }
    };
    attempt("instructions that can fault", [&] { m_faults = read_fault_sites(image); });
    attempt("suspension points", [&] { m_suspensions.emplace(image, functions); });
    attempt("jumps to handlers of slots", [&] { find_slot_jumps(); });
    attempt("table of methods", [&] { m_methods.emplace(image, instance, functions, objects); });
    if (m_suspensions)
        m_warnings.insert(m_warnings.end(), m_suspensions->warnings().begin(), m_suspensions->warnings().end());
    if (m_methods)
        m_warnings.insert(m_warnings.end(), m_methods->warnings().begin(), m_methods->warnings().end());
}

std::string RuntimeMaps::describe(uint32_t unit) const { return m_suspensions ? m_suspensions->describe(unit) : ""; }

void RuntimeMaps::annotate_suspensions(Annotations& notes) const
{
    if (m_suspensions)
        m_suspensions->annotate(notes);
}

// ---- Handlers of slots (runtime/AOTPropertyCachesWords.h, stubs/AOTStubsPropertyProbes.cpp) -----------------------

namespace {

constexpr uint32_t slot_kinds = 28;
constexpr std::array<std::string_view, 22> slot_tables {
    "ReadById", "ReadByIdPacked", "ReadByIdInStubFrame", "ReadByIdPackedInStubFrame", "ReadByVal", "StoreStrictById",
    "StoreStrictByIdPacked", "StoreStrictByVal", "StoreSloppyById", "StoreSloppyByIdPacked", "StoreSloppyByVal", "DefineById",
    "DefineByIdPacked", "DefineByVal", "Read", "ReadOfTruth", "ReadOfFurtherAnswer", "ReadOfTruthOfFurtherAnswer",
    "ReadUnderNameOfField", "ReadOfTruthUnderNameOfField", "ReadOfFurtherAnswerUnderNameOfField",
    "ReadOfTruthOfFurtherAnswerUnderNameOfField",
};
constexpr uint32_t tables_by_kind = 14; // the others are by the form of an answer
constexpr std::array<std::string_view, slot_kinds> names_of_slot_kinds {
    "Empty", "Value", "FarValue", "Absent", "Getter", "Setter", "CustomGetter", "CustomSetter", "Field", "FieldGetter",
    "FieldCreation", "FieldOrInherited", "FieldOrInheritedAccessor", "InheritedField", "FieldOrInheritedField", "Variable",
    "ExtraProperty", "ExtraGetter", "ExtraSetter", "ExtraPropertyAddition", "Transition", "ArrayLength", "TypedArrayLength",
    "StringLength", "ClosureLength", "ClosureName", "Constant", "Uncacheable",
};
constexpr uint32_t bytes_of_slot_table = slot_kinds * 8; // of pointers, in the instance

} // namespace

// The instance has the handlers as pointers, and shared code jumps through [instance + 8 * kind + place of the table].
void RuntimeMaps::find_slot_jumps()
{
    if (m_image.section(Section::SlotHandlers).size() != slot_tables.size() * slot_kinds * sizeof(uint32_t))
        return;
    const uint32_t end = static_cast<uint32_t>(std::min<uint64_t>(m_image.header().shared_code_size, m_image.code().size()));
    const std::span<const uint8_t> code = m_image.code().subspan(0, end);
    struct Jump {
        uint32_t at;
        int64_t place;
    };
    std::vector<Jump> jumps;
    if (m_image.is_x86()) {
        for (uint32_t at = 0; at + 1 < end; ++at) {
            // The entries say where instructions start, but there is no other jump of this form anyway.
            x86::Instruction instruction;
            if (code[at + 1] != 0xff || (code[at] & 0xf0) != 0x40 || !x86::decode(code.subspan(at), instruction))
                continue;
            if ((instruction.is_indirect_jump() || instruction.is_indirect_call()) && instruction.has_memory()
                && instruction.base == x86::r13 && instruction.index != x86::no_register && instruction.scale == 8)
                jumps.push_back({ at, instruction.displacement });
        }
    } else {
        // add w1, w1, #place / 8; ldr x17, [x26, x1, lsl #3]; br x17
        arm64::Instruction before {};
        arm64::Instruction last {};
        for (uint32_t at = 0; at + 4 <= end; at += 4) {
            const arm64::Instruction next = arm64::decode(load_from<uint32_t>(code, at));
            if (next.operation == arm64::Operation::JumpToRegister && last.operation == arm64::Operation::Load
                && last.destination == next.first && last.first == arm64::x26 && last.shift == 3
                && last.index != arm64::no_register && before.operation == arm64::Operation::AddImmediate
                && before.destination == last.index)
                jumps.push_back({ at, before.immediate * 8 });
            before = last;
            last = next;
        }
    }
    if (jumps.empty())
        return;
    // Of an engine that is not known, code that uses both the first and the last table proves by their distance where they are.
    const int64_t distance_to_last = int64_t { bytes_of_slot_table } * (slot_tables.size() - 1);
    const auto [least, greatest] = std::ranges::minmax(jumps, {}, &Jump::place);
    const std::optional<int32_t> known = m_instance.field("handlers");
    const int64_t first = known ? *known : least.place;
    auto is_wrong = [&](const Jump& jump) { return (jump.place - first) % bytes_of_slot_table != 0; };
    if (least.place < first || greatest.place > first + distance_to_last
        || (!known && greatest.place != first + distance_to_last) || std::ranges::any_of(jumps, is_wrong)) {
        m_warnings.push_back("the jumps to handlers of slots do not fit the table of handlers");
        return;
    }
    for (const Jump& jump : jumps)
        m_slot_jumps.push_back({ jump.at, static_cast<uint32_t>((jump.place - first) / bytes_of_slot_table) });
}

void RuntimeMaps::annotate_slot_handlers(Annotations& notes) const
{
    const uint64_t start = m_image.header().section(Section::SlotHandlers).offset;
    if (m_image.section(Section::SlotHandlers).size() != slot_tables.size() * slot_kinds * sizeof(uint32_t))
        return;
    auto handler = [&](uint32_t table, uint32_t kind) {
        const uint32_t offset = m_image.section_word(Section::SlotHandlers, table * slot_kinds + kind);
        return offset < m_image.header().shared_code_size ? offset : none;
    };
    for (uint32_t table = 0; table < slot_tables.size(); ++table) {
        const uint64_t place = start + table * slot_kinds * sizeof(uint32_t);
        notes.names.push_back({ place, std::format("aot_SlotHandlers_{}", slot_tables[table]) });
        notes.data.push_back({ place, "dword", slot_kinds });
        for (uint32_t kind = 0; kind < slot_kinds; ++kind) {
            const uint64_t at = place + kind * sizeof(uint32_t);
            if (table < tables_by_kind)
                notes.comment(at, Topic::Data, std::string(names_of_slot_kinds[kind]));
            if (uint32_t target = handler(table, kind); target != none)
                notes.references.push_back({ at, m_image.place_of_code(target), ReferenceKind::Data });
        }
    }
    for (const SlotJump& jump : m_slot_jumps) {
        notes.comment(m_image.place_of_code(jump.at), Topic::Control,
            std::format("handler for the kind of the slot, aot_SlotHandlers_{}", slot_tables[jump.table]));
        for (uint32_t kind = 0; kind < slot_kinds; ++kind) {
            if (uint32_t target = handler(jump.table, kind); target != none)
                notes.references.push_back(
                    { m_image.place_of_code(jump.at), m_image.place_of_code(target), ReferenceKind::Jump });
        }
    }
}

// ---- Comments --------------------------------------------------------------------

namespace {

struct Note {
    Topic topic;
    std::string text;
};

// What the program does at an instruction that throws if there is null or undefined, or no function to call.
Note note_on_fault(const Image& image, const FaultSite& site)
{
    const ThrowSiteWord word { site.word, site.second_word };
    const uint32_t id = word.stops_at_false_proof() ? none : word.argument();
    auto text_of_name = [&]() -> std::string {
        std::string name = id == none ? "" : image.string(id).value_or("");
        // Functions of the runtime without a name of their own have this one.
        return name.starts_with("::bunternal::") ? "" : printable(name, 100);
    };
    auto key = [&]() -> std::string {
        if (id == none)
            return {};
        std::string name = image.string(id).value_or("");
        return is_identifier(name) ? "." + printable(name, 100) : std::format("[{}]", quoted(name));
    };
    switch (word.kind()) {
    case ThrowKind::NotAFunction: {
        std::string name = text_of_name();
        return { Topic::Source, name.empty() ? "" : name + "()" };
    }
    case ThrowKind::NullishRead: {
        std::string name = key();
        return { Topic::Source, name.empty() ? "throws if null or undefined" : std::move(name) };
    }
    case ThrowKind::NullishWrite: {
        std::string name = key();
        return { Topic::Source, name.empty() ? "throws if null or undefined" : name + " =" };
    }
    case ThrowKind::UninitializedBinding: {
        std::string name = text_of_name();
        return { Topic::Source, name.empty() ? "TDZ check" : "TDZ check of " + name };
    }
    case ThrowKind::NullishIterate:
    case ThrowKind::NullishSpread:
    case ThrowKind::NullishUpdate: return { Topic::Source, "throws if null or undefined" };
    case ThrowKind::ErrorWithMessage: break;
    }
    if (word.stops_at_false_proof()) {
        std::optional<Proof> proof = proof_of(word);
        return { Topic::Note, proof && !proof->type.empty() ? std::format("{} must be {}", proof->source, proof->type) : "" };
    }
    std::optional<std::string> text = text_of_throw(image, site.word, site.second_word);
    return { Topic::Source, text ? "throws " + *text : "" };
}

} // namespace

void RuntimeMaps::annotate_faults(Annotations& notes) const
{
    const std::span<const uint8_t> code = m_image.code();
    std::array<Annotations, max_workers> results;
    parallel_for(m_faults.size(), [&](size_t first, size_t last, unsigned worker) {
        for (size_t index = first; index < last; ++index) {
            const FaultSite& site = m_faults[index];
            uint64_t at = site.offset;
            if (site.is_loop_poll)
                continue; // SideTables tells about it
            // For calls it is as far in front of the return address as if they were direct ones.
            if (site.is_call() && m_image.is_x86() && at + 5 <= code.size() && code[at] != 0xe8) {
                x86::Instruction instruction;
                if (!x86::decode(code.subspan(at + 2), instruction) || !instruction.is_indirect_call()
                    || instruction.length != 3)
                    continue;
                at += 2;
            }
            try {
                if (Note note = note_on_fault(m_image, site); !note.text.empty())
                    results[worker].comment(m_image.place_of_code(at), note.topic, std::move(note.text));
            } catch (const FormatError&) {
                // The text cannot be read; the other sites do not depend on it.
            }
        }
    });
    for (Annotations& result : results)
        notes.append(std::move(result));
}

// Return addresses in shared code at which a walk over the stack finds frames of a special form (stubs/AOTStubFrames.h).
void RuntimeMaps::annotate_return_sites(Annotations& notes) const
{
    // Nothing for the ones that are everywhere or say no more than the name of the stub.
    static constexpr std::array<std::string_view, 20> texts {
        "", "the engine calls a compiled function", "the engine constructs with a compiled function", "resumes a suspended function",
        "runs a microtask", "calls a function of the engine out of the frame of the caller", "", "runs a generator",
        "runs an async generator", "calls with a list of arguments", "", "reads the method", "", "new with a plain function",
        "new with a plain function", "the engine constructs with a compiled function", "", "", "", "runs the body of a module",
    };
    // StubReturnSite (stubs/AOTStubBlob.h)
    struct Row {
        uint32_t offset;
        uint8_t kind;
        std::array<uint8_t, 3> padding;
    };
    const Range& section = m_image.header().section(Section::StubReturnSites);
    const uint32_t count = section.size / sizeof(Row);
    if (!count)
        return;
    notes.names.push_back({ section.offset, "aot_StubReturnSites" });
    notes.data.push_back({ section.offset, "AOTStubReturnSite", count });
    const SiteInstructions instructions(m_image, m_faults);
    uint32_t last = 0;
    for (uint32_t index = 0; index < count; ++index) {
        const Row row = m_image.load<Row>(
            m_image.section_offset(Section::StubReturnSites, uint64_t { index } * sizeof(Row), sizeof(Row)));
        if ((index && row.offset <= last) || row.offset > m_image.header().shared_code_size || row.kind >= texts.size())
            fail("row {} of the return sites makes no sense", index);
        last = row.offset;
        std::string_view text = texts[row.kind];
        const uint64_t row_at = section.offset + uint64_t { index } * sizeof(Row);
        notes.comment(row_at, Topic::Data,
            std::format("StubReturnSite[{}] at code +0x{:x}: {}", index, row.offset,
                text.empty() ? std::format("kind {}", row.kind) : std::string(text)));
        notes.names.push_back({ row_at, std::format("stubret_{}", index) });
        if (auto call = instructions.find(row.offset)) {
            if (!text.empty())
                notes.comment(m_image.place_of_code(call->start), Topic::Control, std::string(text));
            notes.references.push_back({ row_at, m_image.place_of_code(call->start), ReferenceKind::Data });
        } else if (!text.empty())
            notes.comment(m_image.place_of_code(row.offset), Topic::Control, std::string(text));
    }
}

void RuntimeMaps::annotate(Annotations& notes) const
{
    // What the types of the image do not cover already.
    auto add_section = [&](Section id, std::string_view type, uint32_t size) {
        const Range& range = m_image.header().section(id);
        if (range.size < size)
            return;
        notes.names.push_back({ range.offset, std::format("aot_{}", section_names[static_cast<unsigned>(id)]) });
        notes.data.push_back({ range.offset, type, range.size / size });
    };
    add_section(Section::InnerEntries, "AOTInnerEntry", 8);
    add_section(Section::Frames, "AOTFrame", 8);
    add_section(Section::FrameMaps, "dword", 4);
    // What cannot be read of one kind says nothing about the others.
    std::string failure;
    for (auto step : { &RuntimeMaps::annotate_faults, &RuntimeMaps::annotate_suspensions, &RuntimeMaps::annotate_slot_handlers,
             &RuntimeMaps::annotate_return_sites }) {
        try {
            (this->*step)(notes);
        } catch (const FormatError& error) {
            failure = error.what();
        }
    }
    if (m_methods)
        m_methods->annotate(notes);
    if (!failure.empty())
        fail("{}", failure);
}

} // namespace bunaot

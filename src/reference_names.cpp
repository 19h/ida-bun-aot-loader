#include "references.hpp"

#include "argument_use.hpp"
#include "function_walk.hpp"
#include "side_table_reader.hpp"

#include <algorithm>
#include <bit>
#include <cctype>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace bunaot {

using walk::Action;
using walk::Condition;
using walk::Memory;
using walk::Step;
using walk::Tracker;
using walk::Value;
using Kind = walk::Value::Kind;

// What the code says about names, for one worker.
struct Findings {
    struct Passed {
        uint32_t closure;
        uint32_t key;   // of the property that is called or set; 0 if only the entry can tell which one that is
        uint32_t entry; // that it is passed to
        uint8_t reg;
    };
    struct Given {
        uint32_t closure;
        uint32_t callee; // code offset
        uint8_t position; // of the register among all for arguments
        uint8_t reg;
        auto operator<=>(const Given&) const = default;
    };
    struct Labelled {
        uint32_t closure;
        uint32_t callee; // code offset
        uint32_t text;   // row of StringConstants
    };
    struct Named {
        uint32_t closure;
        uint32_t key;
        auto operator<=>(const Named&) const = default;
    };
    struct Made {
        uint32_t closure;
        uint32_t maker; // source function
    };
    struct Extending {
        uint32_t request; // row of the table, for a class
        uint32_t base;    // entry of shared code that gives what it extends
    };
    struct Native {
        uint32_t offset; // of a native function in the table that calls go through
        uint32_t callee; // entry of shared code that gives the function object that is called
        auto operator<=>(const Native&) const = default;
    };
    struct Kept {
        uint32_t offset; // in the statics
        uint32_t closure;
    };
    struct Literal {
        uint32_t offset; // in the statics
        uint32_t record;
        std::optional<uint32_t> flags;
    };
    struct Owner {
        uint32_t offset; // in the statics
        uint32_t module;
    };
    struct Checked {
        uint32_t offset; // in the statics
        uint32_t entry;  // that throws if there is no value yet
        auto operator<=>(const Checked&) const = default;
    };
    struct Tally {
        uint32_t all { 0 };
        uint32_t wrong { 0 };
    };

    std::vector<Passed> passed {};
    std::vector<Given> given {};
    std::vector<Labelled> labelled {}; // functions that go to another one together with a text
    std::vector<Named> stored {};
    std::array<std::vector<Named>, 2> accessors {}; // getters and setters of a property that is stored
    std::vector<Made> made {};
    std::vector<Made> near {}; // functions whose code is next to the place, which may be the maker instead
    std::vector<Extending> extending {};
    std::set<Native> natives {};
    std::vector<StackArray> stack_arrays {};
    std::vector<Kept> kept {};
    std::vector<Literal> literals {};
    std::vector<Owner> owners {};
    std::vector<Checked> checked {};
    std::array<Tally, 64> tallies {}; // by kind of number
    Tally boxed {}; // see small_value_tested_by()
};

namespace {

// The first gives the one object of a function that captures nothing, which is mostly one of the module; the second only
// compares. Neither says that the function is written here.
bool is_function_of_module(std::string_view entry)
{
    return entry.contains("ClosureOfTable") || entry.contains("ChangedClosureHasNumber");
}

// Built-in objects and global variables.
bool gives_known_object(std::string_view entry)
{
    return entry.starts_with("builtin_") || entry.starts_with("BuiltinCell_") || entry.starts_with("global_");
}

class NameFinder final : public CodeVisitor {
public:
    NameFinder(const CodeFacts& code, const InstanceLayout& instance, const SharedCode& shared, const Numbers& numbers,
        const Objects& objects, const SideTableReader* tables, bool is_x86, Findings& findings)
        : m_code(code)
        , m_instance(instance)
        , m_shared(shared)
        , m_numbers(numbers)
        , m_objects(objects)
        , m_tables(tables)
        , m_argument_registers(argument_registers(is_x86))
        , m_direct_registers(direct_registers(is_x86))
        , m_findings(findings)
    {
    }

    void begin(uint32_t number, const Unit& unit, bool is_module_code)
    {
        m_unit = number;
        m_start = unit.code_start;
        m_knows_table = false;
        m_source = unit.source;
        m_module = is_module_code ? unit.module : none;
        m_pairs.clear();
        m_makes_pair = false;
        m_fetched.clear();
        m_fetches = false;
        m_text = {};
        m_lowest_stack = 0;
        m_arrays.clear();
    }
    bool is_string_switch(uint32_t) const override { return false; }
    // A variable of a module that code may read too early is compared with a mark, and the error has its name.
    void find_name_of_variable(const Step& step, const Step& jump, const Tracker& tracker)
    {
        std::optional<int64_t> place;
        if (const uint8_t reg = step.memory.is_used ? step.from : step.to;
            reg != walk::no_register && tracker.in(reg).is(Kind::InstanceField))
            place = tracker.in(reg).number;
        else if (step.memory.is_used && !step.memory.is_place)
            place = tracker.place_in_instance(step.memory);
        const std::optional<uint32_t> offset = place ? offset_in_statics(*place) : std::nullopt;
        if (!offset)
            return;
        const uint32_t entry = m_code.error_thrown_at(static_cast<uint32_t>(jump.value));
        if (entry != none)
            m_findings.checked.push_back({ *offset, entry });
    }

    void compare(const Step& step, const Comparison& comparison, const Step* jump, Tracker& tracker) override
    {
        if (jump && jump->condition == Condition::Equal && jump->value >= 0)
            find_name_of_variable(step, *jump, tracker);
        const std::optional<uint32_t> value = small_value_tested_by(step, comparison, jump, tracker);
        if (!value)
            return;
        ++m_findings.boxed.all;
        m_findings.boxed.wrong += !is_boxed_constant(*value);
    }
    void finish() override
    {
        // Where a call is made with more on the stack than others have, nothing says how a decompiler counts.
        for (const Array& array : m_arrays) {
            if (array.stack == m_lowest_stack)
                m_findings.stack_arrays.push_back(
                    { m_start, array.call, static_cast<uint32_t>(array.start - m_lowest_stack), array.count });
        }
    }

    // Returns the key that the call has as an operand, or 0.
    uint32_t call(const Step& step, uint32_t index, Tracker& tracker) override
    {
        const uint32_t entry = m_shared.entries()[index].code_start;
        uint32_t key = 0;
        std::optional<uint32_t> record;
        std::optional<uint32_t> flags;
        std::optional<uint32_t> slot;
        std::optional<uint32_t> request;
        std::optional<uint32_t> native;
        bool is_made = false;
        const bool makes_text = m_shared.entries()[index].name.contains("CreateConstant");
        for (const auto& [reg, parameter] : m_shared.operands(entry)) {
            std::optional<uint64_t> number = parameter.constant ? parameter.constant : tracker.number_in(reg);
            if (!number && parameter.space == Space::Closure && tracker.in(reg).is(Kind::LowNumber))
                number = static_cast<uint64_t>(tracker.in(reg).number);
            if (!number)
                continue;
            // The request for one that is not slim has more in the upper bits.
            if (parameter.space == Space::Closure)
                *number &= mask_of_closure_number;
            Findings::Tally& tally = m_findings.tallies[static_cast<unsigned>(parameter.space)];
            const bool is_valid = m_numbers.is_valid(parameter.space, *number, parameter.detail);
            if (!parameter.constant) {
                ++tally.all;
                tally.wrong += !is_valid;
            }
            if (!is_valid)
                continue;
            const uint32_t word = static_cast<uint32_t>(*number);
            switch (parameter.space) {
            case Space::SiteCache:
                key = m_numbers.key_of_site(
                    (word - static_cast<uint32_t>(m_instance.part(Area::SiteAnswerIndices).start)) / 2);
                break;
            case Space::Name: key = word; break;
            case Space::RegExp: record = word; break;
            case Space::RegExpFlags: flags = word; break;
            case Space::StaticsOffset: slot = word; break;
            case Space::Request: request = word; break;
            case Space::DirectFunction: native = word; break;
            case Space::StringCell:
                if (makes_text)
                    m_text = { reg, 0, word };
                break;
            case Space::Closure:
                is_made = true;
                if (m_source != none && !is_function_of_module(m_shared.entries()[index].name))
                    add_maker(word & mask_of_closure_number, step.next);
                break;
            default: break;
            }
        }
        if (const std::optional<uint32_t> closure = is_made ? std::nullopt : closure_made_by(m_code.effects[index], tracker);
            closure && m_source != none && m_numbers.is_valid(Space::Closure, *closure))
            add_maker(*closure, step.next);
        if (record && slot && *slot != none)
            m_findings.literals.push_back({ *slot, *record, flags });
        const SharedEntry& entry_of_call = m_shared.entries()[index];
        uint32_t name = key;
        if (const Value& callee = tracker.in(m_code.convention.callee);
            !key && callee.is(Kind::Property) && entry_of_call.name.contains("CallValue"))
            name = static_cast<uint32_t>(callee.number);
        const std::string_view prototype = entry_of_call.prototype;
        if (entry_of_call.comment.contains("NewGetterSetter("))
            make_pair(prototype, tracker);
        if (gives_known_object(entry_of_call.name)) {
            remember(m_fetched, { 0, index });
            m_fetches = true; // the result is there behind the call
        } else if (const Fetched* base = request ? fetched_in(prototype, "heritage", tracker) : nullptr)
            m_findings.extending.push_back({ *request / 4, base->entry });
        else if (const Fetched* callee = native ? fetched_in(prototype, "callee", tracker) : nullptr)
            m_findings.natives.insert({ *native, callee->entry });
        if (native)
            find_arguments(step.at, prototype, tracker);
        for (uint32_t rest = m_argument_registers; rest; rest &= rest - 1) {
            const uint8_t reg = static_cast<uint8_t>(std::countr_zero(rest));
            const Value& value = tracker.in(reg);
            if (!value.is(Kind::Closure))
                continue;
            if (!prototype.empty() && !takes_register(prototype, reg))
                continue;
            m_findings.passed.push_back({ static_cast<uint32_t>(value.number), name, index, reg });
        }
        return key;
    }

    void call_function(const Step& step, const Tracker& tracker) override
    {
        for (uint8_t position = 0; position < m_direct_registers.size(); ++position) {
            const uint8_t reg = m_direct_registers[position];
            const Value& value = tracker.in(reg);
            if (value.is(Kind::Closure))
                m_findings.given.push_back(
                    { static_cast<uint32_t>(value.number), static_cast<uint32_t>(step.value), position, reg });
        }
        const Value& first = tracker.in(m_direct_registers[0]);
        if (m_text.value && first.is(Kind::Closure) && tracker.state.registers[m_direct_registers[1]] == m_text.value)
            m_findings.labelled.push_back(
                { static_cast<uint32_t>(first.number), static_cast<uint32_t>(step.value), m_text.row });
    }

    void after_call(Tracker& tracker) override
    {
        if (std::exchange(m_makes_pair, false))
            m_pairs.back().value = tracker.identity(m_code.convention.result);
        if (std::exchange(m_fetches, false))
            m_fetched.back().value = tracker.identity(m_code.convention.result);
        if (m_text.reg != walk::no_register)
            m_text.value = tracker.identity(std::exchange(m_text.reg, walk::no_register));
    }

    void step(const Step& step, Tracker& tracker) override
    {
        if (const Value& stack = tracker.in(tracker.stack_register()); stack.is(Kind::Stack))
            m_lowest_stack = std::min(m_lowest_stack, stack.number);
        if (step.action != Action::Store && step.action != Action::StoreConstant)
            return;
        const Memory& memory = step.memory;
        const Value* closure = nullptr;
        const Pair* pair = nullptr;
        if (step.action == Action::Store && step.from != walk::no_register) {
            if (!m_pairs.empty()) {
                const auto known = std::ranges::find(m_pairs, tracker.identity(step.from), &Pair::value);
                pair = known != m_pairs.end() ? &*known : nullptr;
            }
            const Value& value = tracker.in(step.from);
            if (value.is(Kind::Closure))
                closure = &value;
            else if (value.is(Kind::Shifted) && tracker.value(value.of).is(Kind::Closure))
                closure = &tracker.value(value.of);
        }
        if (!closure && !pair && m_module == none)
            return;
        if (const std::optional<int64_t> place = tracker.place_in_instance(memory)) {
            const std::optional<uint32_t> offset = offset_in_statics(*place);
            if (offset && closure)
                m_findings.kept.push_back({ *offset, static_cast<uint32_t>(closure->number) });
            if (offset && m_module != none)
                m_findings.owners.push_back({ *offset, m_module });
            return;
        }
        if (!closure && !pair)
            return;
        const uint32_t object = tracker.object_of(memory);
        const std::optional<uint32_t> shape = object ? tracker.shape_of(object) : std::nullopt;
        if (!shape)
            return;
        const Layout* layout = m_objects.find_layout(*shape & ~is_extension);
        if (!layout || memory.displacement < 0)
            return;
        const Field* field = layout->field_at(static_cast<uint32_t>(memory.displacement), *shape & is_extension);
        if (!field || !field->key || size_of_slot(field->representation) != memory.width)
            return;
        if (closure)
            m_findings.stored.push_back({ static_cast<uint32_t>(closure->number), field->key });
        for (size_t index = 0; pair && index < pair->accessors.size(); ++index) {
            if (pair->accessors[index] != none)
                m_findings.accessors[index].push_back({ pair->accessors[index], field->key });
        }
    }

private:
    // The last string that shared code has made of a constant.
    struct Text {
        uint8_t reg { walk::no_register }; // that it is in behind the call
        uint32_t value { 0 };              // identity, once it is known
        uint32_t row { 0 };
    };
    // A cell with a getter and a setter, which a field has instead of a value.
    struct Pair {
        uint32_t value; // identity
        std::array<uint32_t, 2> accessors; // closures
    };

    // A built-in object or a global variable that a call has brought.
    struct Fetched {
        uint32_t value; // identity
        uint32_t entry;
    };

    // Arguments of a call. Places count from the stack pointer at the start of the function.
    struct Array {
        uint32_t call;
        uint32_t count;
        int64_t start;
        int64_t stack; // pointer at the call
    };

    // Only the last ones, since they are looked through again and again and are used soon.
    template<typename Known> static void remember(std::vector<Known>& list, const Known& next)
    {
        constexpr size_t most = 64;
        if (list.size() == most)
            list.erase(list.begin());
        list.push_back(next);
    }

    // The code at a call can be of a function that was compiled into this one. The tables only tell for the calls that can
    // throw, which few of those that make a function can.
    void add_maker(uint32_t closure, uint32_t return_place)
    {
        if (!std::exchange(m_knows_table, true)) {
            try {
                m_tables ? m_tables->read(m_unit, m_table) : m_table.clear();
            } catch (const FormatError&) {
                m_table.clear();
            }
        }
        const std::vector<CallSite>& sites = m_table.sites;
        const uint32_t offset = return_place - m_start;
        const auto next = std::ranges::lower_bound(sites, offset, {}, &CallSite::return_offset);
        if (next != sites.end() && next->return_offset == offset) {
            const InlineFrame* frame = function_around(next->inline_frame);
            m_findings.made.push_back({ closure, frame ? frame->function : m_source });
            return;
        }
        m_findings.made.push_back({ closure, m_source });
        auto add_near = [&](const CallSite& site) {
            constexpr unsigned deepest = 8; // of what is worth a doubt
            const InlineFrame* frame = function_around(site.inline_frame);
            for (unsigned depth = 0; frame && depth < deepest; ++depth, frame = function_around(frame->parent))
                m_findings.near.push_back({ closure, frame->function });
        };
        if (next != sites.end())
            add_near(*next);
        if (next != sites.begin())
            add_near(*std::prev(next));
    }
    // The first frame that is no built-in, from this one on outwards; nullptr if the code is of the unit's own function.
    const InlineFrame* function_around(uint32_t frame) const
    {
        constexpr unsigned deepest = 64;
        for (unsigned depth = 0; frame && depth < deepest; ++depth) {
            const InlineFrame& next = m_table.inline_frames[frame - 1];
            if (next.function < m_tables->function_count())
                return &next;
            frame = next.parent;
        }
        return nullptr;
    }

    void make_pair(std::string_view prototype, const Tracker& tracker)
    {
        Pair pair { 0, { none, none } };
        for (size_t index = 0; index < pair.accessors.size(); ++index) {
            const std::optional<uint8_t> reg = register_of(prototype, index ? "setter" : "getter");
            if (reg && tracker.in(*reg).is(Kind::Closure))
                pair.accessors[index] = static_cast<uint32_t>(tracker.in(*reg).number);
        }
        if (pair.accessors[0] == none && pair.accessors[1] == none)
            return;
        remember(m_pairs, pair);
        m_makes_pair = true; // the result is there behind the call
    }

    // Several arguments of a native function on the stack. A single one is no array.
    void find_arguments(uint32_t at, std::string_view prototype, const Tracker& tracker)
    {
        const std::optional<uint8_t> arguments = register_of(prototype, "arguments");
        const std::optional<uint8_t> count = register_of(prototype, "argumentCount");
        if (!arguments || !count)
            return;
        const Value& start = tracker.in(*arguments);
        const Value& number = tracker.in(*count);
        const Value& stack = tracker.in(tracker.stack_register());
        if (!start.is(Kind::Stack) || !stack.is(Kind::Stack) || !(number.is(Kind::Number) || number.is(Kind::LowNumber)))
            return;
        const auto size = static_cast<uint32_t>(number.number);
        const bool is_in_frame = start.number >= stack.number && start.number + int64_t { size } * 8 <= 0;
        if (size > 1 && is_in_frame)
            m_arrays.push_back({ at, size, start.number, stack.number });
    }

    // What a parameter is given, if it is one of those objects; else nullptr.
    const Fetched* fetched_in(std::string_view prototype, std::string_view parameter, const Tracker& tracker) const
    {
        const std::optional<uint8_t> reg = m_fetched.empty() ? std::nullopt : register_of(prototype, parameter);
        if (!reg)
            return nullptr;
        const auto known = std::ranges::find(m_fetched, tracker.state.registers[*reg], &Fetched::value);
        return known != m_fetched.end() && known->value ? &*known : nullptr;
    }

    std::optional<uint32_t> offset_in_statics(int64_t place) const
    {
        const InstanceLayout::Part& statics = m_instance.part(Area::Statics);
        if (place < statics.start || place - statics.start >= m_instance.size_of_statics)
            return std::nullopt;
        return static_cast<uint32_t>(place - statics.start);
    }
    static uint32_t argument_registers(bool is_x86)
    {
        using namespace x86;
        return is_x86 ? 1u << rax | 1u << rdi | 1u << rsi | 1u << rdx | 1u << rcx : 0x1ff;
    }
    // Compiled functions take arguments in more registers than stubs do (stubs/AOTConvention.h: directArgumentGPR).
    static std::span<const uint8_t> direct_registers(bool is_x86)
    {
        using namespace x86;
        static constexpr std::array<uint8_t, 8> on_x86 { rdi, rsi, rdx, rcx, r8, r9, rax, r10 };
        static constexpr std::array<uint8_t, 8> on_arm64 { 0, 1, 2, 3, 4, 5, 6, 7 };
        return is_x86 ? on_x86 : on_arm64;
    }
    const CodeFacts& m_code;
    const InstanceLayout& m_instance;
    const SharedCode& m_shared;
    const Numbers& m_numbers;
    const Objects& m_objects;
    const SideTableReader* m_tables;
    uint32_t m_argument_registers;
    std::span<const uint8_t> m_direct_registers;
    Findings& m_findings;
    uint32_t m_unit { none };
    uint32_t m_start { 0 };
    uint32_t m_source { none };
    uint32_t m_module { none };
    SideTable m_table {}; // of the unit, if m_knows_table is set
    bool m_knows_table { false };
    Text m_text {};
    std::vector<Pair> m_pairs {};
    bool m_makes_pair { false };
    std::vector<Fetched> m_fetched {};
    bool m_fetches { false };
    int64_t m_lowest_stack { 0 }; // of the function so far
    std::vector<Array> m_arrays {};
};

constexpr std::string_view names_of_spaces[] = {
    "unknown",
    "sites",
    "property keys",
    "string cells",
    "key cells",
    "strings",
    "packed texts",
    "texts",
    "characters",
    "regular expressions",
    "flags of regular expressions",
    "global bindings",
    "built-in cells",
    "built-in cells",
    "built-ins",
    "results of native functions",
    "reasons to throw",
    "errors",
    "runtime errors",
    "allocations",
    "classes",
    "classes",
    "runs of properties",
    "fields",
    "closures",
    "functions",
    "methods of classes",
    "modules",
    "requests",
    "literals",
    "variables",
    "values",
    "bigints",
    "types",
    "runtime entries",
    "constants",
    "native bindings",
    "native functions",
};

} // namespace

void References::collect_names(Functions& functions, Modules& modules)
{
    const std::vector<Unit>& units = functions.units();
    std::optional<SideTableReader> tables;
    try {
        tables.emplace(m_image);
    } catch (const FormatError&) {
        // SideTables tells about it.
    }
    std::array<Findings, max_workers> results;
    for_all_units(units, [&](size_t first, size_t last, unsigned worker) {
        NameFinder finder(*m_code, m_instance, m_shared, m_numbers, m_objects, tables ? &*tables : nullptr,
            m_image.is_x86(), results[worker]);
        FunctionWalk walk(*m_code, m_objects, finder);
        for (size_t index = first; index < last; ++index) {
            const Unit& unit = units[index];
            finder.begin(static_cast<uint32_t>(index), unit,
                unit.source != none && m_image.record_of(unit.source).trace.is_module_code());
            walk.walk(unit.code_start, unit.code_end);
        }
    });
    check_numbers(results);
    const auto too_large = std::ranges::count_if(units, [](const Unit& unit) {
        return unit.code_end > unit.code_start && unit.code_end - unit.code_start > FunctionWalk::largest_function;
    });
    if (too_large)
        m_warnings.push_back(std::format("{} functions are too large to look for references in them", too_large));
    try {
        suggest_names(results, functions, modules);
    } catch (const FormatError& error) {
        m_warnings.push_back(std::format("cannot use all names that the code gives away: {}", error.what()));
    }
}

// A kind of number that is out of range at more than a few places is taken for something that it is not.
void References::check_numbers(std::span<const Findings> results)
{
    constexpr uint32_t fewest = 20;
    m_wrong_spaces = 0;
    for (unsigned space = 0; space < std::size(names_of_spaces); ++space) {
        Findings::Tally sum;
        for (const Findings& result : results) {
            sum.all += result.tallies[space].all;
            sum.wrong += result.tallies[space].wrong;
        }
        if (uint64_t { sum.wrong } * 50 <= sum.all || (sum.all < fewest && sum.wrong < 2))
            continue;
        m_wrong_spaces |= uint64_t { 1 } << space;
        m_warnings.push_back(
            std::format("{} of {} numbers of {} in the code are out of range; there are no comments on them", sum.wrong,
                sum.all, names_of_spaces[space]));
    }
    Findings::Tally boxed;
    for (const Findings& result : results) {
        boxed.all += result.boxed.all;
        boxed.wrong += result.boxed.wrong;
    }
    // An engine with other values would have hardly any that fit; a few others are always there.
    m_names_boxed_constants = uint64_t { boxed.wrong } * 10 <= boxed.all;
    if (!m_names_boxed_constants) {
        m_warnings.push_back(
            std::format("{} of {} comparisons with small constants in the code are not with undefined, null, true or false; "
                        "these constants stay numbers",
                boxed.wrong, boxed.all));
    }
}

namespace {

// "then" from stub_CallMethodOfBuiltinClass_PromiseThen_n1, "" if it is no such stub (stubs/AOTStubFamilies.def).
std::string builtin_method_of(std::string_view name)
{
    if (!name.starts_with("stub_CallMethod"))
        return {};
    name.remove_prefix(name.find('_', 5) == name.npos ? name.size() : name.find('_', 5) + 1);
    name = name.substr(0, name.find('_'));
    for (const std::string_view owner : { "Array", "Promise", "String", "Map", "Set" }) {
        if (!name.starts_with(owner) || name.size() == owner.size()
            || !std::isupper(static_cast<unsigned char>(name[owner.size()])))
            continue;
        std::string method(name.substr(owner.size()));
        method.front() = static_cast<char>(std::tolower(static_cast<unsigned char>(method.front())));
        return method;
    }
    return {};
}

// Brings together what all workers found.
class NameCollector {
public:
    NameCollector(const Image& image, const SharedCode& shared, std::span<const Findings> results, Functions& functions,
        Modules& modules)
        : m_image(image)
        , m_shared(shared)
        , m_results(results)
        , m_functions(functions)
        , m_modules(modules)
        , m_first_closure(image.first_closure())
        , m_closures(image.end_of_closures() - m_first_closure)
    {
    }

    // The function around another one makes it.
    void suggest_parents()
    {
        for (const Findings& result : m_results) {
            for (const Findings::Made& made : result.made) {
                if (const uint32_t source = source_of(made.closure); source != none)
                    m_functions.suggest_parent(source, made.maker);
            }
            for (const Findings::Made& near : result.near) {
                if (const uint32_t source = source_of(near.closure); source != none)
                    m_functions.doubt_parent(source, near.maker);
            }
        }
    }

    void suggest_stored()
    {
        std::vector<Findings::Named> names;
        for (const Findings& result : m_results)
            names.insert(names.end(), result.stored.begin(), result.stored.end());
        suggest_most_common(names, NameSource::Stored);
        for (const bool is_setter : { false, true }) {
            names.clear();
            for (const Findings& result : m_results)
                names.insert(names.end(), result.accessors[is_setter].begin(), result.accessors[is_setter].end());
            suggest_most_common(names, NameSource::Stored, is_setter ? "set " : "get ");
        }
        for (const Findings& result : m_results) {
            for (const Findings::Kept& kept : result.kept) {
                const std::optional<StaticVariable> variable = m_modules.variable(kept.offset);
                if (const uint32_t source = source_of(kept.closure); variable && source != none)
                    m_functions.suggest_name(source, NameSource::Export, variable->name);
            }
        }
    }

    // Functions that shared code gets, which makes them a property or calls them back.
    void suggest_passed(const CodeFacts& code)
    {
        const std::map<Place, Agreement> agreements = find_agreements();
        std::vector<uint32_t> entries;
        for (const Findings& result : m_results) {
            for (const Findings::Passed& passed : result.passed)
                entries.push_back(passed.entry);
        }
        const std::unordered_map<uint32_t, Effect> uses = code.find_uses(std::move(entries));
        std::vector<Findings::Named> properties;
        std::vector<Findings::Named> callbacks;
        for (const Findings& result : m_results) {
            for (const Findings::Passed& passed : result.passed) {
                const uint32_t key = passed.key ? passed.key : key_of_method(passed.entry);
                if (!key)
                    continue;
                const Effect& effect = uses.at(passed.entry);
                const auto agreement = agreements.find({ body_of(passed).code_start, passed.reg });
                const bool agrees = agreement != agreements.end() && agreement->second.same >= 3
                    && agreement->second.same >= agreement->second.other;
                if (effect.properties >> passed.reg & 1 || agrees)
                    properties.push_back({ passed.closure, key });
                else if (effect.arguments >> passed.reg & 1)
                    callbacks.push_back({ passed.closure, key });
            }
        }
        suggest_most_common(properties, NameSource::Put);
        suggest_most_common(callbacks, NameSource::Callback);
    }

    // Bundlers keep the names of functions that they put elsewhere: __name(() => {}, "name").
    void suggest_labels(const Numbers& numbers)
    {
        for (const Findings& result : m_results) {
            for (const Findings::Labelled& next : result.labelled) {
                const uint32_t closure = source_of(next.closure);
                const uint32_t unit = m_functions.unit_at(next.callee);
                const uint32_t callee = unit != none ? m_functions.units()[unit].source : none;
                if (closure != none && callee != none && m_functions.label(callee) == keeps_names)
                    m_functions.suggest_name(closure, NameSource::Stated, numbers.string_constant(next.text).value_or(""));
            }
        }
    }

    // Functions that only one other function of the program gets.
    void suggest_given()
    {
        struct Pair {
            uint32_t closure;
            uint32_t callee;
            auto operator<=>(const Pair&) const = default;
        };
        std::vector<Findings::Given> all;
        for (const Findings& result : m_results)
            all.insert(all.end(), result.given.begin(), result.given.end());
        std::ranges::sort(all);
        all.erase(std::ranges::unique(all).begin(), all.end());
        std::vector<Pair> given;
        ArgumentUse use(m_image, m_shared, m_functions);
        for (const Findings::Given& next : all) {
            const uint32_t closure = source_of(next.closure);
            const uint32_t unit = m_functions.unit_at(next.callee); // calls can go behind the start of a function
            const uint32_t callee = unit != none ? m_functions.units()[unit].source : none;
            if (closure != none && callee != none && callee != closure
                && use.can_take(callee, next.callee, next.position, next.reg))
                given.push_back({ closure, callee });
        }
        std::ranges::sort(given);
        given.erase(std::ranges::unique(given).begin(), given.end());
        for (size_t index = 0; index < given.size(); ++index) {
            const uint32_t closure = given[index].closure;
            if ((index && given[index - 1].closure == closure)
                || (index + 1 < given.size() && given[index + 1].closure == closure))
                continue;
            const uint32_t callee = given[index].callee;
            const NameSource origin = m_functions.source_of_name(callee);
            if (origin >= NameSource::Callback)
                continue;
            // Array.prototype.map is what other code calls map.
            std::string label = m_functions.label(callee);
            if (origin == NameSource::Builtin)
                label.erase(0, label.find_last_of('.') + 1);
            // What the engine's Array.prototype.map does behind the first elements is a function mapFrom.
            constexpr std::string_view rest_of_method = "From";
            if (label == keeps_names)
                continue;
            if (label.ends_with(rest_of_method) && m_modules.label(m_functions.module_of(callee)).ends_with("ArrayPrototype.ts"))
                label.resize(label.size() - rest_of_method.size());
            m_functions.suggest_name(closure, NameSource::Callback, std::move(label));
        }
    }

    // Variables that have a function or a regular expression.
    void name_variables(const RegExps& regexps)
    {
        for (const Findings& result : m_results) {
            for (const Findings::Kept& kept : result.kept) {
                const uint32_t source = source_of(kept.closure);
                if (source == none || m_functions.source_of_name(source) > NameSource::Put)
                    continue;
                const uint32_t module = m_functions.module_of(source);
                m_modules.set_variable(kept.offset, { m_functions.label(source), module, 0 });
            }
            for (const Findings::Literal& literal : result.literals)
                m_modules.set_variable(literal.offset,
                    { literal.flags ? regexps.literal(literal.record, static_cast<uint16_t>(*literal.flags))
                                    : regexps.literal(literal.record),
                        none, 0 });
        }
    }

    // Variables that code may read too early; the error has their names.
    void name_checked_variables(const CodeFacts& code, const std::unordered_map<uint32_t, uint32_t>& owners)
    {
        std::vector<Findings::Checked> checked;
        for (const Findings& result : m_results)
            checked.insert(checked.end(), result.checked.begin(), result.checked.end());
        std::ranges::sort(checked);
        checked.erase(std::ranges::unique(checked).begin(), checked.end());
        std::vector<std::pair<uint32_t, std::string>> names; // by offset
        for (const Findings::Checked& check : checked)
            names.emplace_back(check.offset, code.uninitialized.at(check.entry));
        names.erase(std::ranges::unique(names).begin(), names.end());
        for (size_t index = 0; index < names.size(); ++index) {
            const auto& [offset, name] = names[index];
            const bool is_first = !index || names[index - 1].first != offset;
            const bool is_last = index + 1 == names.size() || names[index + 1].first != offset;
            const auto owner = owners.find(offset);
            if (is_first && is_last)
                m_modules.set_variable(offset, { name, owner != owners.end() ? owner->second : none, 0 });
        }
    }

private:
    using Place = std::pair<uint32_t, uint8_t>; // stub and register
    struct Agreement {
        uint32_t same { 0 };
        uint32_t other { 0 };
    };

    uint32_t source_of(uint32_t closure) const
    {
        return closure < m_closures ? m_image.source_of(m_first_closure + closure) : none;
    }
    const SharedEntry& body_of(const Findings::Passed& passed) const
    {
        const SharedEntry& entry = m_shared.entries()[passed.entry];
        const SharedEntry* body = entry.body != none ? m_shared.entry(entry.body) : nullptr;
        return body ? *body : entry;
    }

    // Where the engine is not known, the names that are known already say which stubs write a property.
    std::map<Place, Agreement> find_agreements() const
    {
        std::map<Place, Agreement> agreements;
        for (const Findings& result : m_results) {
            for (const Findings::Passed& passed : result.passed) {
                const SharedEntry& body = body_of(passed);
                const uint32_t source = source_of(passed.closure);
                if (!passed.key || !body.name.empty() || source == none
                    || m_functions.source_of_name(source) > NameSource::Stored)
                    continue;
                Agreement& agreement = agreements[{ body.code_start, passed.reg }];
                const std::string label = m_functions.label(source);
                ++(std::string_view(label).substr(label.find_last_of('.') + 1) == m_image.key(passed.key) ? agreement.same
                                                                                                          : agreement.other);
            }
        }
        return agreements;
    }

    // Some methods have a stub of their own, which gets no key. They have numbers behind all keys here.
    uint32_t key_of_method(uint32_t entry)
    {
        std::string method = builtin_method_of(m_shared.entries()[entry].name);
        if (method.empty())
            return 0;
        const auto known = std::ranges::find(m_methods, method);
        const uint32_t key = first_method + static_cast<uint32_t>(known - m_methods.begin());
        if (known == m_methods.end())
            m_methods.push_back(std::move(method));
        return key;
    }

    // Of several keys the one that comes most often is used. `prefix` goes in front of it.
    void suggest_most_common(std::vector<Findings::Named>& names, NameSource origin, std::string_view prefix = "")
    {
        for (Findings::Named& name : names)
            name.closure = source_of(name.closure);
        std::ranges::sort(names);
        std::unordered_map<uint32_t, size_t> times_made; // by source
        for (const Findings& result : m_results) {
            for (const Findings::Made& made : result.made)
                ++times_made[source_of(made.closure)];
        }
        for (size_t index = 0; index < names.size();) {
            const uint32_t source = names[index].closure;
            uint32_t key = 0;
            size_t most = 0;
            const size_t start = index;
            while (index < names.size() && names[index].closure == source) {
                const size_t first = index;
                while (index < names.size() && names[index] == names[first])
                    ++index;
                if (index - first > most) {
                    most = index - first;
                    key = names[first].key;
                }
            }
            // One that a maker returns is held under another name for each call of that, or not at all: none is its own.
            const size_t held = index - start;
            const size_t times = origin == NameSource::Stored ? std::max(held, times_made[source]) : held;
            const bool is_one_of_many = origin != NameSource::Callback && held > most && most * 2 <= times;
            if (source == none || is_one_of_many)
                continue;
            if (key >= first_method)
                m_functions.suggest_name(source, origin, m_methods[key - first_method]);
            else if (m_image.key_kind(key) != KeyKind::EnginePrivateName)
                m_functions.suggest_name(source, origin, std::string(prefix) + m_image.key(key));
        }
    }

    static constexpr uint32_t first_method = 0x80000000;
    static constexpr std::string_view keeps_names = "__name"; // function (target, value) of esbuild, which calls neither

    const Image& m_image;
    const SharedCode& m_shared;
    std::span<const Findings> m_results;
    Functions& m_functions;
    Modules& m_modules;
    uint32_t m_first_closure;
    uint32_t m_closures;
    std::vector<std::string> m_methods;
};

} // namespace

void References::suggest_names(std::span<const Findings> results, Functions& functions, Modules& modules)
{
    for (const auto& [offset, variable] : m_objects.static_variables())
        modules.set_variable(offset, variable);

    // Each step uses the names that the ones in front of it found.
    NameCollector collector(m_image, m_shared, results, functions, modules);
    collector.suggest_parents();
    collector.suggest_labels(m_numbers);
    collector.suggest_stored();
    collector.suggest_passed(*m_code);
    collector.suggest_given();
    collector.name_variables(*m_regexps);

    // The module that a variable belongs to is the one whose body writes it.
    for (const Findings& result : results) {
        for (const Findings::Owner& owner : result.owners) {
            auto [known, is_new] = m_owners.try_emplace(owner.offset, owner.module);
            if (!is_new && known->second != owner.module)
                known->second = none;
        }
    }
    collector.name_checked_variables(*m_code, m_owners);

    const Table requests = m_image.table("requests");
    for (const Findings& result : results) {
        for (const Findings::Extending& next : result.extending) {
            const std::string base = text_of_base(m_shared.entries()[next.base]);
            const uint32_t index = m_image.load<uint32_t>(m_image.element(requests, next.request, 4));
            if (const auto [known, is_new] = m_bases.try_emplace(index, base); known->second != base)
                known->second.clear();
        }
    }

    // One native function can be that of several built-in ones, and then has the name of none.
    for (const Findings& result : results) {
        m_stack_arrays.insert(m_stack_arrays.end(), result.stack_arrays.begin(), result.stack_arrays.end());
        for (const Findings::Native& next : result.natives) {
            std::string name = text_of_base(m_shared.entries()[next.callee]);
            name.resize(std::min(name.size(), name.find('\n')));
            for (std::string_view kind : { "the builtin ", "the global variable " }) {
                if (name.starts_with(kind))
                    name.erase(0, kind.size());
            }
            if (const auto [known, is_new] = m_native_functions.try_emplace(next.offset, name); known->second != name)
                known->second.clear();
        }
    }
}

EnumType References::enum_of_native_functions() const
{
    constexpr size_t longest = 60;
    EnumType result { std::string(enum_of(Space::DirectFunction)), 4, {} };
    std::unordered_set<std::string> known;
    for (const auto& [offset, function] : m_native_functions) {
        if (function.empty())
            continue;
        std::string name = "native_" + part_of_name(function);
        name.resize(std::min(name.size(), longest));
        while (!known.insert(name).second)
            name += std::format("_{:x}", offset);
        result.values.push_back({ std::move(name), offset });
    }
    return result;
}

std::string References::text_of_base(const SharedEntry& entry) const
{
    for (const auto& [reg, parameter] : m_shared.operands(entry.code_start)) {
        if (parameter.constant && (parameter.space == Space::GlobalBinding || parameter.space == Space::BuiltinCell))
            return (parameter.space == Space::GlobalBinding ? "the global variable " : "the builtin ")
                + m_numbers.text(parameter.space, *parameter.constant, parameter.detail).value_or("?");
    }
    return entry.comment.starts_with("the builtin ") ? entry.comment : "";
}

} // namespace bunaot

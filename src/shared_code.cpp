#include "shared_code.hpp"

#include "abi.hpp"
#include "shared_reader.hpp"
#include "stub_effects.hpp"
#include "stub_prototypes.hpp"
#include "stub_recognition.hpp"
#include "stub_tables.hpp"

#include <algorithm>
#include <array>
#include <map>
#include <random>
#include <unordered_set>

namespace bunaot {

namespace {

constexpr uint64_t size_of_stub_address = 16;
constexpr uint32_t absent_stub = 0xffffffff;

// For which callers a form of a stub is, and which form of cell it makes, is of no interest to a reader of the program:
// the comment says it (see text_of_form()).
std::string stub_name(const EngineTables& tables, bool is_x86, StubKey key)
{
    const StubFamily& family = tables.families[key.family()];
    std::string name = std::format("stub_{}", family.name);
    if (family.form_count && family.name != "AllocateCell")
        name += std::format("_{}", tables.forms[family.first_form + key.form()]);
    if (family.flags & StubFamily::counted)
        name += std::format("_n{}", key.count());
    if (unsigned reg = key.operand_register_plus_one())
        name += std::format("_{}", register_name(is_x86, reg - 1));
    if (key.has_immediate()) {
        if (family.flags & StubFamily::immediate_is_operation)
            name += std::format("__{}", tables.entries[key.immediate() / 8]);
        else
            name += std::format("_i{}", key.immediate());
    }
    return name;
}

std::string text_of_form(const EngineTables& tables, StubKey key, Certainty certainty)
{
    static constexpr std::array<std::string_view, 4> frames {
        "", "for callers without a frame", "for calls from other stubs", "changes floating-point registers",
    };
    std::string result;
    const StubFamily& family = tables.families[key.family()];
    if (family.form_count && family.name == "AllocateCell")
        result = std::format("form {}", tables.forms[family.first_form + key.form()]);
    const std::string_view frame = certainty != Certainty::AllButFrame ? frames[key.caller_frame() & 3] : "";
    if (!frame.empty())
        result += std::format("{}{}", result.empty() ? "" : ", ", frame);
    return result;
}

struct ListedStub {
    uint32_t row;
    StubKey key;
    uint32_t code_start;
    bool has_calling_convention;
};

// Section StubAddresses; throws if a row makes no sense. Rows of stubs that the program does not need have no address.
std::vector<ListedStub> read_listed_stubs(const Image& image)
{
    const Header& header = image.header();
    const uint32_t count = header.section(Section::StubAddresses).size / size_of_stub_address;
    std::vector<ListedStub> stubs;
    stubs.reserve(count);
    for (uint32_t index = 0; index < count; ++index) {
        const uint64_t row =
            image.section_offset(Section::StubAddresses, index * size_of_stub_address, size_of_stub_address);
        const uint32_t offset = image.load<uint32_t>(row + 8);
        if (offset != absent_stub && offset >= header.shared_code_size)
            fail("stub {} is at 0x{:x}", index, offset);
        stubs.push_back({ index, { image.load<uint64_t>(row) }, offset, image.load<uint32_t>(row + 12) != 0 });
    }
    return stubs;
}

// Numbers of families move when the engine gets a new one, so that keys have names in the tables of any build. Only
// the right ones agree with everything that the image says about its stubs.
bool fits(const StubTables& tables, const Header& header, const std::vector<ListedStub>& stubs)
{
    if (tables.details.empty())
        return false;
    std::vector<std::pair<uint32_t, StubKey>> bodies;
    for (const ListedStub& stub : stubs) {
        if (!tables.is_consistent(stub.key))
            return false;
        const StubDetails& details = tables.details[stub.key.family()];
        const bool is_found_by_key = details.linkage == Linkage::EnteredByRuntime || details.linkage == Linkage::FrontEnd
            || tables.family(stub.key).name == "CallBoxedBuiltin";
        if (is_found_by_key != (stub.row < header.stubs_found_by_key))
            return false;
        const StubSignature* signature = tables.signature(stub.key);
        if (!signature
            || stub.has_calling_convention
                != (details.linkage == Linkage::CalledByCode && signature->has_calling_convention))
            return false;
        if (details.body == stub.key.family() && stub.code_start != absent_stub)
            bodies.emplace_back(stub.code_start, stub.key);
    }
    std::ranges::sort(bodies, {}, &std::pair<uint32_t, StubKey>::first);
    return std::ranges::is_sorted(
        bodies, [&](const auto& a, const auto& b) { return order_of(tables, a.second) < order_of(tables, b.second); });
}

StubTables find_tables(const Image& image, const std::vector<ListedStub>& stubs)
{
    const Header& header = image.header();
    auto has_entries = [&](const EngineTables& names) {
        if ((names.entries.size() + 31) / 32 != header.entries_used_words)
            return false;
        for (uint32_t entry = static_cast<uint32_t>(names.entries.size()); entry < header.entries_used_words * 32; ++entry) {
            if (image.load<uint32_t>(Header::offset_of_entries_used + entry / 32 * 4) >> entry % 32 & 1)
                return false;
        }
        return true;
    };
    for (bool same_version : { true, false }) {
        for (const EngineTables& names : engine_tables()) {
            if ((names.format_version == header.format_version) != same_version || !has_entries(names))
                continue;
            if (StubTables tables = stub_tables(names, header.architecture); fits(tables, header, stubs))
                return tables;
        }
    }
    return {};
}

// The number selects something behind a pointer in the instance. The first match decides.
struct FieldUse {
    Space space;
    std::string_view field;
    uint32_t multiplier; // 0 if any will do
    bool wide { false };
};
constexpr FieldUse uses_of_fields[] = {
    { Space::SiteCache, "image.namesOfSitesByDistance", 1 },
    { Space::KeyCell, "runtime.constants.keyCells", 4 },
    { Space::KeyCell, "runtime.constants.wideKeyCells", 8, true },
    { Space::StringCell, "runtime.constants.wideStringCells", 8, true },
    { Space::BigInt, "runtime.constants.bigIntCells", 0 },
    { Space::Allocation, "objects.distancesToAllocationSites", 4 },
    { Space::GlobalBinding, "runtime.bindings.globalBindings", 0 },
    { Space::RegExp, "image.regExps", 0 },
    { Space::TextOffset, "image.text", 0 },
    { Space::Closure, "functionTables.closureWords", 8 },
    { Space::Closure, "image.closureFactNumbers", 0 },
    { Space::DataOffset, "image.data", 0 },
    { Space::Name, "image.programIdentifiers", 24 },
    { Space::Name, "image.identifierSlots", 8 },
    { Space::String, "image.stringWords", 4 },
    { Space::ClassRank, "classes.classPrototypes", 0 },
    { Space::Module, "modules.status", 0 },
    { Space::DirectFunction, "builtinBindings.directFunctions", 0 },
};
constexpr int32_t place_of_builtin_cells = -0x18; // InstancePrefix

// What the runtime operations take, by register.
struct TracedNumber {
    uint32_t at;
    uint8_t reg;
    NumberUses uses;
    Space space { Space::Unknown };
    uint32_t detail { 0 };
    uint32_t operation { none }; // of the runtime table, that it is given to
};

// The first operation that is given the number as something that is known. `throw_at_site` is the one that finds the word
// among the registers of its caller, if this is the register that has it there.
void find_operation_of(TracedNumber& number, const Operations& operations, std::optional<uint32_t> throw_at_site)
{
    for (const NumberUses::Operation& use : number.uses.operations) {
        if (throw_at_site && use.entry == *throw_at_site) {
            number.space = Space::ThrowWord;
            number.operation = use.entry;
            return;
        }
    }
    for (const NumberUses::Operation& use : number.uses.operations) {
        for (unsigned rest = use.registers; rest; rest &= rest - 1) {
            const Space space = operations.space(use.entry, static_cast<unsigned>(std::countr_zero(rest)));
            if (space != Space::Unknown) {
                number.space = space;
                number.operation = use.entry;
                return;
            }
        }
        if (number.operation == none)
            number.operation = use.entry;
    }
}

// Which members the code uses for numbers of a known kind says how far this build has moved them. Without two witnesses
// for it nothing is known about them.
void calibrate_fields(const std::vector<TracedNumber>& numbers, const Image& image, InstanceLayout& instance)
{
    constexpr int32_t farthest = 256;
    const uint32_t version = image.header().format_version;
    // By distance; of the members in front of the constants and behind them.
    std::array<std::map<int32_t, uint32_t>, 2> votes;
    for (const TracedNumber& number : numbers) {
        for (const FieldUse& use : uses_of_fields) {
            if (use.space != number.space)
                continue;
            const auto known =
                std::ranges::find(InstanceLayout::known_fields(), use.field, &InstanceLayout::KnownField::name);
            if (known == std::end(InstanceLayout::known_fields()) || !known->offset(version))
                continue;
            for (const NumberUses::Use& place : number.uses.uses) {
                const int64_t distance = int64_t { place.displacement } - known->offset(version);
                if (!place.is_place && !place.depth && std::abs(distance) <= farthest && distance % 8 == 0
                    && (!use.multiplier || place.multiplier == use.multiplier))
                    ++votes[known->is_behind_constants()][static_cast<int32_t>(distance)];
            }
        }
    }
    std::array<std::optional<int32_t>, 2> distances;
    for (size_t group = 0; group < votes.size(); ++group) {
        uint32_t all = 0;
        std::pair<int32_t, uint32_t> best {};
        for (const auto& vote : votes[group]) {
            all += vote.second;
            if (vote.second > best.second)
                best = vote;
        }
        if (best.second >= 2 && best.second * 4 > all * 3)
            distances[group] = best.first;
    }
    for (const InstanceLayout::KnownField& field : InstanceLayout::known_fields()) {
        if (!field.offset(version))
            continue;
        if (std::optional<int32_t> distance = distances[field.is_behind_constants()])
            instance.set_field(field.name, field.offset(version) + *distance);
    }
}

// What the code does with a number is a better witness than which operation it is given to in the end, because that can
// be a second number that was made from it.
class Classifier {
public:
    explicit Classifier(const InstanceLayout& instance)
        : m_string_cells(static_cast<int32_t>(instance.part(Area::StringCells).start))
    {
        for (size_t index = 0; index < m_fields.size(); ++index)
            m_fields[index] = instance.field(uses_of_fields[index].field);
    }

    Space space(const TracedNumber& number) const
    {
        const NumberUses& uses = number.uses;
        if (uses.is_compared_with_stack)
            return Space::Closure;
        if (uses.is_compared_with_header && uses.is_checked_for_width)
            return Space::Name;
        for (const NumberUses::Use& use : uses.uses) {
            if (!use.is_place && !use.depth && use.displacement == place_of_builtin_cells && use.multiplier == 8)
                return Space::BuiltinCell;
        }
        for (const NumberUses::Use& use : uses.uses) {
            if (use.is_place && use.multiplier == 4 && use.displacement == m_string_cells)
                return Space::StringCell;
        }
        for (size_t index = 0; index < m_fields.size(); ++index) {
            const FieldUse& wanted = uses_of_fields[index];
            if (wanted.space == Space::GlobalBinding && number.space == Space::ThrowWord)
                return Space::ThrowWord;
            for (const NumberUses::Use& use : uses.uses) {
                if (!use.is_place && !use.depth && m_fields[index] == use.displacement
                    && (!wanted.multiplier || use.multiplier == wanted.multiplier))
                    return wanted.space;
            }
        }
        return number.space;
    }

private:
    int32_t m_string_cells;
    std::array<std::optional<int32_t>, std::size(uses_of_fields)> m_fields;
};

struct Rule {
    uint8_t reg;
    Space space;
    uint32_t detail;
    uint32_t operation; // of the runtime table
};

// A place in the code of the stubs that something goes to.
struct Stub {
    uint32_t at;
    uint32_t end; // the next one
    StubKey key {};
    std::optional<Certainty> certainty {}; // of the key; nothing if there is none
    uint32_t row { none };
    std::vector<uint32_t> other_rows {};
    std::optional<SharedCodeReader::Head> head {};
    std::optional<SharedCodeReader::Tail> tail {};
    std::vector<Rule> rules {};
    std::string name {};
    std::string base {}; // the name without what makes it unique
    std::optional<Space> word {};     // that follows the call as an operand
    StubEffects effects {};
    std::optional<uint32_t> slow_operation {}; // of the runtime; it is all that the name of an unknown stub says
    bool is_common_to_operations { false };

    const Rule* rule(uint8_t reg) const
    {
        auto found = std::ranges::find(rules, reg, &Rule::reg);
        return found != rules.end() ? &*found : nullptr;
    }
};

class Builder {
public:
    Builder(const Image& image, const StubTables& tables, const std::vector<ListedStub>& listed,
        std::span<const uint32_t> copies, const Numbers& numbers)
        : m_image(image)
        , m_tables(tables)
        , m_numbers(numbers)
        , m_operations(tables.names, image.is_x86())
        , m_reader(image,
              tables ? static_cast<uint32_t>(tables.names->entries.size()) : image.header().entries_used_words * 32, copies)
    {
        std::vector<uint32_t> known;
        for (const ListedStub& stub : listed) {
            if (stub.code_start != absent_stub)
                known.push_back(stub.code_start);
        }
        std::ranges::sort(known);
        m_reader.read_thunks(known.empty() ? 0 : known.back());
        m_reader.scan_functions();
        m_reader.find_entries(known);
        std::map<uint32_t, KnownStub> keys;
        for (const ListedStub& stub : listed) {
            if (tables && stub.code_start != absent_stub)
                keys.emplace(stub.code_start, KnownStub { stub.key, Certainty::Exact });
        }
        recognise_stubs(image, tables, m_reader, keys);
        for (uint32_t at : m_reader.entries_of_stubs()) {
            Stub& stub = m_stubs.emplace_back(Stub { .at = at, .end = 0, .tail = m_reader.tail(at) });
            if (const auto found = keys.find(at); found != keys.end()) {
                stub.key = found->second.key;
                stub.certainty = found->second.certainty;
            }
        }
        for (const ListedStub& listed_stub : listed) {
            Stub* stub = find(listed_stub.code_start);
            if (stub && stub->row == none)
                stub->row = listed_stub.row;
            else if (stub)
                stub->other_rows.push_back(listed_stub.row);
        }
    }

    const SharedCodeReader& reader() const { return m_reader; }
    const std::vector<Stub>& stubs() const { return m_stubs; }
    const Operations& operations() const { return m_operations; }

    void find_rules(InstanceLayout&);
    void find_words(std::vector<std::pair<uint32_t, Parameter>>&, const InstanceLayout&);
    std::vector<SharedCode::Operand> operands_of(const Thunk&) const;

    void name_stubs(const InstanceLayout&);
    SharedEntry entry_of(const Stub&) const;
    std::vector<SharedEntry> entries_of_thunks();
    std::vector<Comment> comments() const;
    const std::vector<std::string>& warnings() const { return m_warnings; }

private:
    Stub* find(uint32_t at)
    {
        auto found = std::ranges::lower_bound(m_stubs, at, {}, &Stub::at);
        return found != m_stubs.end() && found->at == at ? &*found : nullptr;
    }
    const Stub* find(uint32_t at) const { return const_cast<Builder*>(this)->find(at); }

    std::optional<uint32_t> entry_named(std::string_view name) const;
    void drop_wrong_rules();
    void find_calls();
    void find_constant_makers();
    void find_returning();
    std::optional<uint32_t> throwing_operation(const Stub&) const;
    bool is_poll_at_prologue(const Stub&) const;
    bool makes_error(const Rule&) const;
    void use_name(std::string& name, uint32_t at);
    void set_name(Stub&, std::string base, bool is_open = false);
    void find_effects(const InstanceLayout&);
    std::optional<Registers> taken_by_operation(const SharedCodeReader::Head&) const;
    uint32_t only_operation(std::span<const SharedCodeReader::Operation>) const;
    // Whether its key does.
    bool names_operation(const Stub& stub) const
    {
        return stub.certainty == Certainty::Exact && stub.key.has_immediate()
            && m_tables.family(stub.key).flags & StubFamily::immediate_is_operation;
    }
    void find_fast_paths_of_operations();
    void name_what_operations_share();
    void name_common_code();
    void name_stub(Stub&);
    void name_by_key(Stub&, StubKey, bool is_open = false);
    void name_by_operation(Stub&, uint32_t entry, std::string_view form);
    void name_after_operation(Stub&, std::span<const SharedCodeReader::Operation>);
    std::vector<MovedOperand> moves_in_front(const Stub&) const;
    std::string base_of(const Stub&) const;
    std::string text_of_operation(uint32_t entry) const
    {
        return m_tables ? std::string(short_name_of_entry(m_tables.names->entries[entry])) : std::format("entry_{}", entry);
    }
    // For a stub without a name of its own that only puts a number in place for another one.
    const Stub* target_of(const Stub& stub) const
    {
        const bool is_number_of_target =
            !stub.certainty && !stub.head && stub.tail && stub.tail->is_short && !stub.tail->has_moves_behind;
        const Stub* target = is_number_of_target ? find(stub.tail->target) : nullptr;
        return target && !target->tail ? target : nullptr;
    }
    std::optional<Signature> signature_of(const Stub&) const;
    std::optional<Signature> signature_of_main(const Stub&) const;
    bool is_trap(const Stub&) const;
    std::string description_of(const Stub&) const;
    std::string folder_of(const Stub&, std::string_view kind) const;
    const Stub& main_of(const Stub&) const;

    // What all thunks of a stub have in common, which can be thousands.
    struct BodyOfThunks {
        const Stub* stub { nullptr };
        std::string base;
        std::string description;
        std::string folder;
        std::optional<Signature> signature;
    };
    struct NameOfThunk {
        std::optional<std::string> whole {}; // says it all
        std::string bound {};                // or these come behind the name of the stub
        std::string values {};
        bool is_error { false };
    };
    std::map<uint32_t, BodyOfThunks> bodies_of_thunks() const;
    std::string text_of_source(const OperandSource&) const;
    void add_constant(NameOfThunk&, const BodyOfThunks&, const Rule&, uint64_t constant) const;
    SharedEntry entry_of(const Thunk&, const BodyOfThunks&) const;

    const Image& m_image;
    const StubTables& m_tables;
    const Numbers& m_numbers;
    Operations m_operations;
    SharedCodeReader m_reader;
    std::vector<Stub> m_stubs; // ascending
    std::optional<int32_t> m_thrown_value; // offset in the instance
    std::vector<std::vector<SharedCodeReader::Operation>> m_calls; // of the runtime, by index in m_stubs
    std::vector<bool> m_returning; // by offset
    std::map<uint32_t, Registers> m_changed_by_thunks; // that also have a way back to the caller of their own
    std::unordered_set<std::string> m_names;
    std::vector<std::string> m_warnings;
};

std::optional<uint32_t> Builder::entry_named(std::string_view name) const
{
    if (!m_tables)
        return std::nullopt;
    const auto found = std::ranges::find(m_tables.names->entries, name);
    return found != m_tables.names->entries.end()
        ? std::optional(static_cast<uint32_t>(found - m_tables.names->entries.begin()))
        : std::nullopt;
}

void Builder::find_rules(InstanceLayout& instance)
{
    // Registers that some function or thunk puts a constant in, and those that thunks move something to. Immediates are
    // always worth a look.
    const uint32_t immediates =
        m_image.is_x86() ? 1u << x86::r10 | 1u << x86::r11 | 1u << x86::rdi : 1u << 9 | 1u << 10 | 1u << 16;
    const uint32_t never = m_image.is_x86() ? 1u << x86::rsp | 1u << x86::rbp | 1u << x86::r13 | 1u << x86::r14
                                            : 1u << 18 | 1u << 25 | 1u << 26 | 1u << 28 | 1u << 29 | 1u << 30 | 1u << 31;
    std::vector<uint32_t> registers(m_stubs.size());
    for (const TargetUse& use : m_reader.uses()) {
        if (const Stub* stub = find(use.at))
            registers[static_cast<size_t>(stub - m_stubs.data())] |= use.constants | immediates;
    }
    for (const Thunk& thunk : m_reader.thunks()) {
        const Stub* stub = find(thunk.body);
        if (!stub)
            continue;
        uint32_t& mask = registers[static_cast<size_t>(stub - m_stubs.data())];
        const TargetUse* use = m_reader.use(thunk.start);
        uint32_t untouched = use ? use->constants : 0;
        for (const MovedOperand& operand : m_reader.operands(thunk)) {
            untouched &= ~(1u << operand.to);
            if (operand.source.kind == OperandSource::Kind::Register || operand.source.kind == OperandSource::Kind::Constant)
                mask |= 1u << operand.to;
        }
        mask |= untouched | immediates;
    }
    for (const Stub& one : m_stubs) {
        if (const Stub* target = one.tail ? find(one.tail->target) : nullptr)
            registers[static_cast<size_t>(target - m_stubs.data())] |= 1u << one.tail->reg;
    }
    std::vector<TracedNumber> traced;
    for (size_t index = 0; index < m_stubs.size(); ++index) {
        for (uint32_t rest = registers[index] & ~never; rest; rest &= rest - 1)
            traced.push_back({ .at = m_stubs[index].at, .reg = static_cast<uint8_t>(std::countr_zero(rest)), .uses = {} });
    }
    const std::optional<uint32_t> throw_at_site = entry_named("operationAOTThrowAtSite");
    const uint8_t register_of_throw = m_image.is_x86() ? static_cast<uint8_t>(x86::r11) : static_cast<uint8_t>(16);
    // All traces of an image together take less than this for each byte of the stubs; only a crafted one needs more.
    constexpr uint64_t steps_for_byte = 500;
    const uint64_t most_steps = steps_for_byte * m_reader.size() / std::max<size_t>(traced.size(), 1);
    if (most_steps < NumberTrace::most_steps)
        m_warnings.push_back(
            std::format("{} registers of stubs hold numbers; what they are is not followed far", traced.size()));
    const unsigned limit = static_cast<unsigned>(std::min<uint64_t>(most_steps, NumberTrace::most_steps));
    // Large stubs are next to each other, and every thread gets one piece of the list.
    std::ranges::shuffle(traced, std::minstd_rand {});
    parallel_for(traced.size(), [&](size_t first, size_t last, unsigned) {
        NumberTrace trace(m_reader.code(), m_reader.runtime_entries());
        for (size_t index = first; index < last; ++index) {
            traced[index].uses = trace.run(traced[index].at, traced[index].reg, limit);
            find_operation_of(
                traced[index], m_operations, traced[index].reg == register_of_throw ? throw_at_site : std::nullopt);
        }
    });
    std::ranges::sort(traced, {}, [](const TracedNumber& one) { return std::pair(one.at, one.reg); });
    if (!instance.has_fields())
        calibrate_fields(traced, m_image, instance);
    m_thrown_value = instance.field("runtime.exceptions.thrownValue");

    const Classifier classifier(instance);
    for (const TracedNumber& number : traced) {
        Rule rule { number.reg, classifier.space(number), 0, number.operation };
        if (rule.space == Space::TextOffset || rule.space == Space::PackedText)
            rule.detail = m_reader.compared_length(number.at);
        if (rule.space != Space::Unknown)
            find(number.at)->rules.push_back(rule);
    }
    drop_wrong_rules();
}

// A number that cannot be of the kind says that the rule is wrong. If this happens to a kind more than a few times, this
// build of the engine does something else than what the kind was recognised by.
void Builder::drop_wrong_rules()
{
    std::map<std::pair<uint32_t, uint8_t>, GivenNumbers> given;
    for (const GivenNumbers& numbers : m_reader.numbers())
        given.emplace(std::pair(numbers.at, numbers.reg), numbers);
    for (const Thunk& thunk : m_reader.thunks()) {
        const TargetUse* use = m_reader.use(thunk.start);
        for (const MovedOperand& operand : m_reader.operands(thunk)) {
            if (operand.source.kind != OperandSource::Kind::Constant)
                continue;
            auto place =
                given.try_emplace(std::pair(thunk.body, operand.to), GivenNumbers { .at = thunk.body, .reg = operand.to })
                    .first;
            place->second.add(operand.source.constant, use ? use->calls + use->jumps : 0);
        }
    }
    struct Count {
        uint64_t all { 0 };
        uint64_t wrong { 0 };
    };
    std::array<Count, 64> counts {};
    for (Stub& stub : m_stubs) {
        std::erase_if(stub.rules, [&](const Rule& rule) {
            const auto found = given.find(std::pair(stub.at, rule.reg));
            if (found == given.end())
                return false;
            const GivenNumbers& numbers = found->second;
            const bool is_wrong = !m_numbers.is_valid(rule.space, numbers.least, rule.detail)
                || !m_numbers.is_valid(rule.space, numbers.greatest, rule.detail);
            Count& count = counts[static_cast<size_t>(rule.space)];
            count.all += numbers.count;
            count.wrong += is_wrong ? numbers.count : 0;
            return is_wrong;
        });
    }
    for (Stub& stub : m_stubs) {
        std::erase_if(stub.rules, [&](const Rule& rule) {
            const Count& count = counts[static_cast<size_t>(rule.space)];
            return count.wrong * 100 > count.all;
        });
    }
}

void Builder::find_words(std::vector<std::pair<uint32_t, Parameter>>& words, const InstanceLayout& instance)
{
    const Classifier classifier(instance);
    NumberTrace trace(m_reader.code(), m_reader.runtime_entries());
    for (Stub& stub : m_stubs) {
        const TargetUse* use = m_reader.use(stub.at);
        if (!use || use->words != use->calls || !use->calls)
            continue;
        const auto place = m_reader.word_of_call(stub.at);
        if (!place)
            continue;
        TracedNumber number { .at = place->first,
            .reg = place->second,
            .uses = trace.run(place->first, place->second, NumberTrace::most_steps) };
        find_operation_of(number, m_operations, std::nullopt);
        if (const Space space = classifier.space(number); space != Space::Unknown) {
            words.emplace_back(stub.at, Parameter { .space = space });
            stub.word = space;
        }
    }
}

std::vector<SharedCode::Operand> Builder::operands_of(const Thunk& thunk) const
{
    std::vector<SharedCode::Operand> result;
    const Stub* stub = find(thunk.body);
    if (!stub)
        return result;
    const std::span<const MovedOperand> moved = m_reader.operands(thunk);
    for (const Rule& rule : stub->rules) {
        Parameter parameter { .space = rule.space, .detail = rule.detail };
        const auto operand = std::ranges::find(moved, rule.reg, &MovedOperand::to);
        if (operand == moved.end())
            result.push_back({ rule.reg, parameter });
        else if (operand->source.kind == OperandSource::Kind::Register)
            result.push_back({ operand->source.reg, parameter });
        else if (operand->source.kind == OperandSource::Kind::Constant) {
            parameter.constant = operand->source.constant;
            result.push_back({ rule.reg, parameter });
        }
    }
    return result;
}

// These hand an error to the runtime, which goes on in the handler, or end the program (natural(never) in
// ir/schema/prepared-operations.def, runtime/AOTExceptionOperations.cpp, codegen/AOTRuntimeCallEmitter.cpp).
bool never_returns(std::string_view operation)
{
    static constexpr std::array<std::string_view, 10> names {
        "StopAtFalseProof", "StopAtHostResult", "StopAtNativeResult", "Throw", "ThrowAfterCleanup", "ThrowAtSite",
        "ThrowModuleFailure", "ThrowNotIterable", "ThrowRuntimeError", "ThrowToHandlerInFunction",
    };
    return std::ranges::binary_search(names, short_name_of_entry(operation));
}

// Operations that stubs do some work for before they call them (operationPreludes() in stubs/AOTStubFrontEnds.cpp). No
// other stub calls one of these.
bool has_prelude(std::string_view operation)
{
    static constexpr std::array<std::string_view, 17> names {
        "AddressOfThrow", "Catch", "CatchException", "CatchValueAndException", "CopyDataProperties", "CreatePromise",
        "GetClassPrototype", "GetConstructPrototype", "GetSuperBase", "PrivateDefine", "PrivateHas", "PrivateSet",
        "StringLocaleCompare", "StringToLowerCase", "StringToUpperCase", "Throw", "ThrowAfterCleanup",
    };
    return std::ranges::binary_search(names, operation);
}

// The families CreateConstant and CreateConstantAtSite (stubs/AOTStubsConstants.cpp) have a stub for each register. No
// other one answers with the cell of a constant whose number it was given, or reads such a number behind its call.
void Builder::find_constant_makers()
{
    if (!m_tables)
        return;
    constexpr uint8_t no_register = 0xff; // of the key, not the first one
    auto name = [&](Stub& stub, std::string_view family, std::string_view form, uint8_t reg) {
        const auto found = std::ranges::find(m_tables.names->families, family, &StubFamily::name);
        if (found == m_tables.names->families.end())
            return;
        const auto forms = m_tables.names->forms.subspan(found->first_form, found->form_count);
        const uint64_t number = static_cast<uint64_t>(std::ranges::find(forms, form) - forms.begin());
        const StubKey key = StubKey { number << 48 | (reg == no_register ? 0 : uint64_t { reg + 1u } << 33) }.with_family(
            static_cast<unsigned>(found - m_tables.names->families.begin()));
        if (!m_tables.is_consistent(key))
            return;
        stub.key = key;
        stub.certainty = Certainty::Exact;
        set_name(stub, stub_name(*m_tables.names, m_image.is_x86(), key));
    };
    // Where the cell is that the code makes the address of and returns; what follows that.
    const uint8_t cage = m_image.is_x86() ? static_cast<uint8_t>(x86::r14) : static_cast<uint8_t>(25);
    auto answer_of = [&](uint32_t at) -> std::optional<std::pair<uint8_t, uint32_t>> {
        constexpr unsigned longest = 8;
        Step step;
        for (unsigned count = 0; count < longest && m_reader.code().read(at, step) && !step.ends_flow(); ++count) {
            at += step.length;
            if (step.kind != Step::Kind::Address || step.base != cage || step.scale != 8)
                continue;
            const uint8_t result = step.to;
            if (m_reader.code().read(at, step) && step.is_return)
                return std::pair(result, at + step.length);
            break;
        }
        return std::nullopt;
    };
    // The stub without a register in its key makes the cell itself where there is none, the others call that one.
    auto calls_maker = [&](uint32_t at) {
        constexpr unsigned longest = 12;
        Step step;
        for (unsigned count = 0; count < longest && m_reader.code().read(at, step); ++count, at += step.length) {
            if (step.kind == Step::Kind::Call)
                return step.value >= 0 && step.value < at && answer_of(static_cast<uint32_t>(step.value)).has_value();
        }
        return false;
    };
    for (Stub& stub : m_stubs) {
        if (stub.certainty)
            continue;
        const std::optional<Space> space = stub.word ? stub.word
            : stub.rules.size() == 1                 ? std::optional(stub.rules.front().space)
                                                     : std::nullopt;
        const std::string_view form = space == Space::StringCell ? "String"
            : space == Space::KeyCell                            ? "Key"
            : space == Space::BuiltinCell                        ? "BuiltinCell"
                                                                 : "";
        if (form.empty())
            continue;
        if (!stub.word) {
            const auto answer = answer_of(stub.at);
            if (answer && answer->first < 32 && stub.rule(answer->first))
                name(stub, "CreateConstant", form, calls_maker(answer->second) ? answer->first : no_register);
            continue;
        }
        constexpr unsigned longest = 24;
        Step step;
        bool is_behind_call = false;
        uint8_t result = 0;
        uint32_t at = stub.at;
        for (unsigned count = 0; count < longest && m_reader.code().read(at, step) && !step.ends_flow();
            ++count, at += step.length) {
            if (is_behind_call && step.kind == Step::Kind::Move && step.from == 0)
                result = step.to;
            is_behind_call |= step.kind == Step::Kind::Call;
        }
        if (is_behind_call && step.is_return)
            name(stub, "CreateConstantAtSite", form, result);
    }
}

// Which stubs call the runtime for what. Operations that only one family uses name the stub
// (operations_of_one_body() in tools/gen_tables.py).
void Builder::find_calls()
{
    m_calls.resize(m_stubs.size());
    parallel_for(m_stubs.size(), [&](size_t first, size_t last, unsigned) {
        for (size_t index = first; index < last; ++index) {
            if (!m_reader.has(m_stubs[index].at, SharedCodeReader::is_front))
                m_calls[index] = m_reader.operations_called_by(m_stubs[index].at);
        }
    });
    if (!m_tables)
        return;
    // An operation that only one stub uses names it. The code is in the order of the keys, so that the family has to be
    // between those of the listed stubs around it; a jump into the code of another stub gives one that is not.
    std::vector<uint16_t> bodies(m_tables.details.size());
    for (const StubDetails& details : m_tables.details)
        ++bodies[details.body];
    std::vector<std::pair<bool, uint64_t>> limits(m_stubs.size() + 1, { true, UINT64_MAX });
    for (size_t index = m_stubs.size(); index-- > 0;)
        limits[index] = m_stubs[index].row != none ? order_of(m_tables, m_stubs[index].key) : limits[index + 1];
    std::pair<bool, uint64_t> before {};
    for (size_t index = 0; index < m_stubs.size(); ++index) {
        Stub& stub = m_stubs[index];
        if (stub.row != none)
            before = order_of(m_tables, stub.key);
        if (stub.certainty || stub.head)
            continue;
        auto is_possible = [&](uint32_t family) {
            const uint64_t lowest = StubKey {}.with_family(family).bits;
            const uint64_t highest = StubKey { UINT64_MAX }.with_family(family).bits;
            return !before.first && highest >= before.second && (limits[index].first || lowest <= limits[index].second);
        };
        auto may_jump_there = [&](const OperationOfStub& operation) {
            return operation.jumper_count == OperationOfStub::any
                || std::ranges::any_of(
                    m_tables.jumpers.subspan(operation.first_jumper, operation.jumper_count), is_possible);
        };
        uint32_t family = none;
        for (const SharedCodeReader::Operation& call : m_calls[index]) {
            const auto found = std::ranges::lower_bound(m_tables.operations, call.entry, {}, &OperationOfStub::entry);
            if (found == m_tables.operations.end() || found->entry != call.entry
                || (!call.is_in_line && may_jump_there(*found)))
                continue;
            family = family == none || family == found->family ? found->family : absent_stub - 1;
        }
        if (family >= m_tables.details.size() || bodies[family] != 1 || !is_possible(family))
            continue;
        const StubFamily& details = m_tables.names->families[family];
        stub.key = StubKey {}.with_family(family);
        stub.certainty = details.form_count || details.max_count ? Certainty::Family : Certainty::AllButFrame;
    }
}

void Builder::find_returning()
{
    std::vector<uint32_t> never;
    for (const Stub& stub : m_stubs) {
        const TargetUse* use = is_poll_at_prologue(stub) ? m_reader.use(stub.at) : nullptr;
        if ((stub.certainty && m_tables.family(stub.key).flags & StubFamily::noreturn)
            || (stub.head && m_tables && never_returns(m_tables.names->entries[stub.head->entry]))
            || (use && use->calls && use->dead_ends == use->calls)) // it does where return addresses are signed
            never.push_back(stub.at);
    }
    m_returning = m_reader.returning(never);

    // The compiler puts a trap behind these calls or other code that something jumps to.
    uint64_t calls = 0;
    uint64_t dead_ends = 0;
    for (const TargetUse& use : m_reader.uses()) {
        calls += m_returning[use.at] ? 0 : use.calls;
        dead_ends += m_returning[use.at] ? 0 : use.dead_ends;
    }
    if (dead_ends * 10 < calls * 9) {
        m_warnings.push_back(
            std::format("functions go on behind {} of {} calls of stubs that should not return", calls - dead_ends, calls));
        m_returning.assign(m_returning.size(), true);
    }
}

std::optional<Registers> Builder::taken_by_operation(const SharedCodeReader::Head& head) const
{
    const RuntimeOperation* operation = m_operations.operation(head.entry);
    if (!operation)
        return std::nullopt;
    Registers taken = 0;
    m_operations.for_each_parameter(*operation, [&](uint8_t reg, const RuntimeOperation::Parameter&) {
        const uint8_t source = reg < head.sources.size() ? head.sources[reg] : reg;
        taken |= source != Step::no ? register_bit(source) : 0;
    });
    return taken;
}

// Some stubs try to do without the runtime before they call an operation: they are that operation for their callers. Their
// key says so, or they take nothing else than the operation does and still have it in place at the end.
void Builder::find_fast_paths_of_operations()
{
    std::vector<Registers> set_by_thunks(m_stubs.size());
    for (const Thunk& thunk : m_reader.thunks()) {
        const Stub* stub = find(thunk.body);
        if (!stub)
            continue;
        for (const MovedOperand& operand : m_reader.operands(thunk))
            set_by_thunks[static_cast<size_t>(stub - m_stubs.data())] |= register_bit(operand.to);
    }
    for (size_t index = 0; index < m_stubs.size(); ++index) {
        Stub& stub = m_stubs[index];
        if (stub.head || m_reader.has(stub.at, SharedCodeReader::is_front))
            continue;
        if (names_operation(stub)) {
            const StubFamily& family = m_tables.family(stub.key);
            const bool passes_instance = m_tables.names->forms[family.first_form + stub.key.form()].contains("Instance");
            stub.head = { .entry = stub.key.immediate() / 8, .passes_instance = passes_instance, .is_jump = false };
            continue;
        }
        const bool is_simple = stub.tail && !stub.tail->has_moves_behind;
        std::optional<SharedCodeReader::Head> head =
            stub.tail ? m_reader.head(stub.tail->target, stub.tail->reg, stub.tail->number) : std::nullopt;
        if (!stub.tail && !stub.certainty) {
            if (const uint32_t only = only_operation(m_calls[index]); only != none)
                head = { .entry = only, .passes_instance = true, .is_jump = false };
        }
        const bool is_prelude = head && !stub.certainty && has_prelude(text_of_operation(head->entry));
        if (!head || (!is_simple && !is_prelude))
            continue;
        if (is_prelude)
            head->sources = SharedCodeReader::Head::registers_themselves();
        const std::optional<Registers> arguments = taken_by_operation(*head);
        if (!arguments || (!*arguments && !is_prelude))
            continue;
        const Registers taken = stub.effects.taken & registers_of_calls(m_image.is_x86());
        // What seems to be taken can be on a way through the code that is never gone.
        const bool takes_the_same = !(taken & ~*arguments) || set_by_thunks[index] == *arguments;
        if (takes_the_same && !(*arguments & ~(taken | stub.effects.passed)))
            stub.head = head;
    }
}

void Builder::find_effects(const InstanceLayout& instance)
{
    std::vector<std::optional<Registers>> taken_by_operations(m_tables ? m_tables.names->entries.size() : 0);
    for (uint32_t entry = 0; entry < taken_by_operations.size(); ++entry)
        taken_by_operations[entry] = taken_by_operation({ .entry = entry, .passes_instance = true, .is_jump = false });
    std::vector<uint32_t> entries;
    entries.reserve(m_stubs.size());
    for (const Stub& stub : m_stubs)
        entries.push_back(stub.at);
    StubEffectsFinder finder(m_image, m_reader, entries, m_returning, taken_by_operations, instance.field("handlers"));
    auto place_of = [&](std::string_view family) {
        const auto found = std::ranges::find_if(
            m_stubs, [&](const Stub& stub) { return stub.certainty && m_tables.family(stub.key).name == family; });
        return found != m_stubs.end() ? main_of(*found).at : none;
    };
    finder.set_pair_for_vectors(place_of("SaveFPRs"), place_of("RestoreFPRs"));
    finder.set_table_of_native_functions(instance.field("builtinBindings.directFunctions"));
    if (m_tables) {
        // registersClobberedByPreserveMostLeaves() in stubs/AOTStubRegisters.h
        constexpr Registers kept_on_x86 = register_bit(x86::rcx) | register_bit(x86::rdx) | register_bit(x86::rsi)
            | register_bit(x86::rdi) | register_bit(x86::r8) | register_bit(x86::r9) | register_bit(x86::r10);
        const Registers kept = m_image.is_x86() ? kept_on_x86 : 0xfe00;
        std::vector<Registers> changed(m_tables.names->entries.size());
        for (size_t entry = 0; entry < changed.size(); ++entry) {
            const std::string_view name = m_tables.names->entries[entry];
            const auto found = std::ranges::lower_bound(generated::operations, name, {}, &generated::Operation::name);
            if (found == std::end(generated::operations) || found->name != name || !found->preserves)
                continue;
            changed[entry] = registers_of_calls(m_image.is_x86()) & ~kept;
            if (m_image.is_x86() && found->preserves == 2)
                changed[entry] |= register_bit(x86::rdx);
        }
        finder.set_changed_by_operations(std::move(changed));
    }
    const std::vector<StubEffects>& effects = finder.run();
    for (size_t index = 0; index < m_stubs.size(); ++index)
        m_stubs[index].effects = effects[index];
    for (const Thunk& thunk : m_reader.thunks()) {
        if (thunk.has_fast_path)
            m_changed_by_thunks.emplace(thunk.start, finder.of(thunk.start).changed);
    }
    if (finder.has_given_up())
        m_warnings.push_back("the stubs have more code to follow than those of the compiler; what they change is not known");
}

bool Builder::is_poll_at_prologue(const Stub& stub) const
{
    if (!stub.certainty)
        return false;
    const std::string_view family = m_tables.family(stub.key).name;
    return family == "PollAtPrologue" || family == "PollAtPrologueWithoutCollecting";
}

// Throw and ThrowAfterCleanup do their work without a call (emitThrowPrelude() in stubs/AOTStubsOperations.cpp): both
// store the value, the second one also stores its second argument in the state behind the instance.
std::optional<uint32_t> Builder::throwing_operation(const Stub& stub) const
{
    const CodeReader& code = m_reader.code();
    Step step;
    if (!m_thrown_value || m_returning[stub.at] || !code.read(stub.at, step) || step.kind != Step::Kind::Store
        || step.base != code.instance() || step.index != Step::no || step.displacement != *m_thrown_value)
        return std::nullopt;
    constexpr unsigned longest = 5;
    const uint8_t second_argument = m_image.is_x86() ? x86::rdx : 2;
    unsigned stores = 0;
    bool stores_argument = false;
    uint32_t at = stub.at + step.length;
    for (unsigned count = 0; count < longest && code.read(at, step); ++count, at += step.length) {
        if (step.kind == Step::Kind::Jump && !stores)
            return count ? std::nullopt : entry_named("operationAOTThrow");
        if (step.kind == Step::Kind::Jump)
            return stores == 2 && stores_argument ? entry_named("operationAOTThrowAfterCleanup") : std::nullopt;
        if (step.kind == Step::Kind::Store) {
            ++stores;
            stores_argument |= step.from == second_argument && step.base != code.instance();
        } else if (step.kind != Step::Kind::Load && step.kind != Step::Kind::Move)
            return std::nullopt;
    }
    return std::nullopt;
}

void Builder::use_name(std::string& name, uint32_t at)
{
    if (!name.empty() && !m_names.insert(name).second) {
        name += std::format("_{:x}", at);
        m_names.insert(name);
    }
}

const Stub& Builder::main_of(const Stub& stub) const
{
    const Stub* one = &stub;
    while (m_reader.has(one->at, SharedCodeReader::is_front) && one != &m_stubs.back())
        ++one;
    return *one;
}

// `is_open`: the name leaves out something that is not known, so that it always gets the place.
void Builder::set_name(Stub& stub, std::string base, bool is_open)
{
    stub.name = is_open ? std::format("{}_{:x}", base, stub.at) : base;
    stub.base = std::move(base);
    use_name(stub.name, stub.at);
}

void Builder::name_stubs(const InstanceLayout& instance)
{
    std::erase_if(m_stubs, [&](const Stub& stub) { return !m_reader.has(stub.at, SharedCodeReader::is_entry); });
    for (size_t index = 0; index < m_stubs.size(); ++index) {
        Stub& stub = m_stubs[index];
        stub.end = index + 1 < m_stubs.size() ? m_stubs[index + 1].at : m_reader.start_of_thunks();
        if (stub.certainty == Certainty::Exact)
            name_by_key(stub, stub.key);
        if (m_reader.has(stub.at, SharedCodeReader::is_front))
            continue;
        stub.head = m_reader.head(stub.at);
        if (!stub.head && stub.tail && stub.tail->is_all)
            stub.head = m_reader.head(stub.at, stub.tail->reg, stub.tail->number);
    }
    name_what_operations_share();
    find_constant_makers();
    find_calls();
    find_returning();
    find_effects(instance);
    find_fast_paths_of_operations();
    name_common_code();
    // The tails go to stubs with names of their own, which are in front of them.
    for (size_t index = 0; index < m_stubs.size(); ++index) {
        Stub& stub = m_stubs[index];
        if (!stub.name.empty() || m_reader.has(stub.at, SharedCodeReader::is_front))
            continue;
        name_stub(stub);
        if (stub.name.empty() && m_tables)
            name_after_operation(stub, m_calls[index]);
    }
    for (Stub& stub : m_stubs) {
        const Stub& main = main_of(stub);
        if (&main == &stub || main.name.empty() || !stub.name.empty())
            continue;
        stub.base = main.base;
        stub.name = main.name;
        for (const MovedOperand& move : moves_in_front(stub))
            stub.name += std::format("_of_{}", register_name(m_image.is_x86(), move.source.reg));
        use_name(stub.name, stub.at);
    }
}

// The code that the stubs which call one operation each go to.
void Builder::name_what_operations_share()
{
    // It has their key, without the operation.
    for (const Stub& stub : m_stubs) {
        if (stub.row == none || !stub.certainty || !stub.tail || !stub.key.has_immediate()
            || !(m_tables.family(stub.key).flags & StubFamily::immediate_is_operation))
            continue;
        const StubKey common { stub.key.bits & ~uint64_t { 0x1'ffff'ffff } };
        Stub* target = find(stub.tail->target);
        if (!target || target->row != none || (target->certainty == Certainty::Exact && target->key.bits != common.bits))
            continue;
        target->key = common;
        target->certainty = Certainty::Exact;
        if (target->name.empty())
            set_name(*target, stub_name(*m_tables.names, m_image.is_x86(), common));
    }
}

// The same where the image does not say which key it is.
void Builder::name_common_code()
{
    for (const Stub& stub : m_stubs) {
        Stub* target = stub.head && stub.tail ? find(stub.tail->target) : nullptr;
        if (!target || target->certainty || target->head || !target->name.empty())
            continue;
        set_name(*target, "rt_common", true);
        target->is_common_to_operations = true;
    }
}

void Builder::name_by_key(Stub& stub, StubKey key, bool is_open)
{
    const StubFamily& family = m_tables.family(key);
    if (!key.has_immediate() || !(family.flags & StubFamily::immediate_is_operation)) {
        set_name(stub, stub_name(*m_tables.names, m_image.is_x86(), key), is_open);
        return;
    }
    // Of the rest of the key, which would hide the operation and is in the comment, only what tells the stubs of one
    // operation apart.
    const bool keeps_vectors = !m_tables.names->forms[family.first_form + key.form()].contains("OnlyGPRs");
    name_by_operation(stub, key.immediate() / 8,
        family.name == "TailCallOperation"                    ? "_by_jump"
            : family.name != "CallOperationPreservingRegisters" ? ""
            : keeps_vectors                                     ? "_keeping_all_registers"
                                                                : "_keeping_registers");
}

void Builder::name_by_operation(Stub& stub, uint32_t entry, std::string_view form)
{
    std::string base = std::format("rt_{}", text_of_operation(entry));
    set_name(stub, std::format("{}{}", base, form));
    stub.base = std::move(base); // for what is in front of it, too, the operation is enough
}

// From its key, or from what it gives the number to that it ends with.
void Builder::name_stub(Stub& stub)
{
    if (stub.certainty) {
        const bool is_family = stub.certainty == Certainty::Family;
        const bool is_number_open = stub.certainty == Certainty::AllButImmediate;
        StubKey key = stub.key;
        if (is_number_open)
            key.bits &= ~uint64_t { 0x1'ffff'ffff };
        if (is_family)
            set_name(stub, std::format("stub_{}", m_tables.family(key).name), true);
        else
            name_by_key(stub, key, is_number_open);
    } else if (stub.head && m_tables) {
        const bool keeps_registers = m_image.is_x86() && stub.tail && stub.tail->reg == x86::r11;
        const std::string_view form = stub.head->is_jump ? "_by_jump" : keeps_registers ? "_keeping_registers" : "";
        name_by_operation(stub, stub.head->entry, form);
    } else if (const Stub* target = stub.tail ? find(stub.tail->target) : nullptr) {
        const Rule* rule = target->rule(stub.tail->reg);
        const std::optional<std::string> text =
            rule ? m_numbers.name(rule->space, stub.tail->number, rule->detail) : std::nullopt;
        if (rule && rule->space == Space::BuiltinCell && text)
            set_name(stub, "builtin_" + *text);
        else if (stub.tail->is_short && !stub.tail->has_moves_behind && !target->name.empty() && target->at < stub.at)
            set_name(stub, std::format("{}_{}", target->base, text ? *text : std::format("{:x}h", stub.tail->number)));
    }
}

uint32_t Builder::only_operation(std::span<const SharedCodeReader::Operation> calls) const
{
    // Most stubs can throw.
    auto says_nothing = [&](uint32_t entry) { return text_of_operation(entry) == "LookupExceptionHandler"; };
    uint32_t operation = none;
    unsigned count = 0;
    for (const SharedCodeReader::Operation& call : calls) {
        if (!says_nothing(call.entry) && ++count)
            operation = count == 1 ? call.entry : none;
    }
    return operation;
}

// For a stub that nothing else is known of. Which operation a number is given to says more than the first of many calls.
void Builder::name_after_operation(Stub& stub, std::span<const SharedCodeReader::Operation> calls)
{
    if (const std::optional<uint32_t> throwing = throwing_operation(stub)) {
        stub.head = { .entry = *throwing, .passes_instance = true, .is_jump = false };
        set_name(stub, "rt_" + text_of_operation(*throwing));
        return;
    }
    uint32_t operation = only_operation(calls);
    for (const Rule& rule : stub.rules)
        operation = operation == none ? rule.operation : operation;
    if (operation == none)
        return;
    set_name(stub, "via_" + text_of_operation(operation), true);
    stub.slow_operation = operation;
}

// What an entry in front of a stub does before it runs into that, from the first move to the last.
std::vector<MovedOperand> Builder::moves_in_front(const Stub& stub) const
{
    std::vector<MovedOperand> moves;
    const uint32_t end = main_of(stub).at;
    Step step;
    for (uint32_t at = stub.at; at < end && m_reader.code().read(at, step); at += step.length)
        moves.push_back({ step.to, { .kind = OperandSource::Kind::Register, .reg = step.from } });
    return moves;
}

// Without what the entry in front of it, if it is one, does.
std::optional<Signature> Builder::signature_of_main(const Stub& stub) const
{
    const MeaningOfRegister meaning = [&](uint8_t reg) {
        const Rule* rule = stub.rule(reg);
        return rule ? std::pair(rule->space, rule->detail) : std::pair(Space::Unknown, 0u);
    };
    if (stub.head && m_tables) {
        std::optional<Signature> result = signature_of_operation(m_operations, *stub.head, m_image.is_x86(), meaning);
        // Stubs that keep the registers of their callers have the result in the first of the registers that they take
        // arguments in (resultGPROfPreservingCall() in stubs/AOTStubsOperations.h).
        constexpr uint8_t of_preserving_calls = 10;
        if (result && !m_image.is_x86() && result->results[0] == 0 && !(stub.effects.changed & register_bit(0))
            && stub.effects.changed & register_bit(of_preserving_calls))
            result->results[0] = of_preserving_calls;
        return result;
    }
    if (const Stub* target = target_of(stub)) {
        std::optional<Signature> behind = signature_of_main(*target);
        if (behind)
            std::erase_if(behind->arguments, [&](const Argument& argument) { return argument.reg == stub.tail->reg; });
        return behind;
    }
    if (!stub.certainty)
        return signature_of_code(stub.effects, m_image.is_x86(), meaning);
    if (auto signature = signature_of_stub(m_tables, stub.key, *stub.certainty, stub.effects, m_image.is_x86(), meaning))
        return signature;
    return stub.effects.returns ? signature_of_code(stub.effects, m_image.is_x86(), meaning) : std::nullopt;
}

std::optional<Signature> Builder::signature_of(const Stub& stub) const
{
    const Stub& main = main_of(stub);
    std::optional<Signature> result = signature_of_main(main);
    // From the last move to the first.
    const std::vector<MovedOperand> moves = moves_in_front(stub);
    for (size_t index = moves.size(); result && index-- > 0;) {
        if (!move_arguments(*result, std::span(moves).subspan(index, 1)))
            result.reset();
    }
    // The operand that such an entry moves out of the way of the result is something that the caller goes on with.
    if (result && result->result == ValueType::JSValue && !result->has_zero && result->results[1] == StubSignature::no
        && moves.size() == 1 && moves[0].source.kind == OperandSource::Kind::Register
        && moves[0].source.reg == result->results[0] && main.effects.returns
        && !(main.effects.changed & register_bit(moves[0].to))) {
        if (std::ranges::find(result->arguments, moves[0].source.reg, &Argument::reg) == result->arguments.end())
            result->arguments.push_back({ moves[0].source.reg, "kept", ValueType::JSValue, Space::JSValue, 0 });
        result->results[1] = moves[0].to;
        result->record = result->is_flag ? "AOTValueKeptAndTruth" : "AOTValueAndKept";
    }
    if (!m_returning[stub.at]) {
        if (!result || is_poll_at_prologue(main))
            result.emplace();
        result->never_returns = true;
    } else if (result && stub.effects.returns)
        result->changed = stub.effects.changed;
    // An await reloads the registers that its site names from the saved frame; code that did not name them does not go on
    // with them.
    if (result && result->changed && main.certainty && m_tables.family(main.key).name.starts_with("Await"))
        *result->changed &= registers_of_calls(m_image.is_x86());
    return result;
}

// The engine puts nothing but a trap where it needs a place for a stub that nothing goes to.
bool Builder::is_trap(const Stub& stub) const
{
    Step step;
    return m_reader.code().read(stub.at, step) && step.kind == Step::Kind::End && !step.is_return;
}

std::string Builder::folder_of(const Stub& stub, std::string_view kind) const
{
    const Stub& main = main_of(stub);
    const bool is_operation =
        main.head && (!main.certainty || m_tables.details[main.key.family()].immediate == ImmediateKind::RuntimeTableOffset);
    if (is_operation)
        return kind == "stubs" ? "runtime" : std::format("{}/runtime", kind);
    return main.certainty ? std::format("{}/{}", kind, m_tables.family(main.key).name) : std::string(kind);
}

// What a stub does, in a few words.
std::string Builder::description_of(const Stub& stub) const
{
    std::string result;
    if (stub.head && m_tables) {
        result = std::format("runtime operation {}", text_of_operation(stub.head->entry));
        if (const RuntimeOperation* operation = m_operations.operation(stub.head->entry)) {
            result += '(';
            for (unsigned index = 0; index < operation->parameter_count; ++index)
                result += std::format("{}{}", index ? ", " : "", operation->parameters[index].name);
            result += ')';
        }
        return result;
    }
    if (const Stub* target = target_of(stub)) {
        const Rule* rule = target->rule(stub.tail->reg);
        const std::optional<std::string> text =
            rule ? m_numbers.text(rule->space, stub.tail->number, rule->detail) : std::nullopt;
        if (text && rule->space == Space::BuiltinCell)
            return "the builtin " + *text;
        result = description_of(*target);
        if (result.empty() && !text)
            return result;
        return std::format("{} = {}{}{}", register_name(m_image.is_x86(), stub.tail->reg),
            text ? *text : std::format("{:#x}", stub.tail->number), result.empty() ? "" : "\n", result);
    }
    if (stub.certainty) {
        result = m_tables.details[stub.key.family()].text;
        constexpr std::string_view token = "{count}";
        if (const size_t place = result.find(token); place != std::string::npos)
            result.replace(
                place, token.size(), *stub.certainty == Certainty::Family ? "n" : std::to_string(stub.key.count()));
    } else if (stub.is_common_to_operations)
        result = "calls an operation of the runtime table; those that go here have put its offset in place";
    return result;
}

SharedEntry Builder::entry_of(const Stub& stub) const
{
    const Stub& main = main_of(stub);
    SharedEntry entry { .code_start = stub.at,
        .code_end = 0,
        .name = stub.name,
        .comment = description_of(main),
        .prototype = {},
        .row = stub.row,
        .taken = stub.effects.taken,
        .changed = stub.effects.changed };
    if (main.slow_operation)
        entry.comment = std::format("runtime operation {}, slow path", text_of_operation(*main.slow_operation));
    else if (main.certainty == Certainty::Family)
        entry.comment += "\nwhich form of this stub it is, is not known";
    else if (main.certainty) {
        if (names_operation(main))
            entry.comment += "\n" + stub_name(*m_tables.names, m_image.is_x86(), main.key);
        if (const std::string form = text_of_form(*m_tables.names, main.key, *main.certainty); !form.empty())
            entry.comment += (entry.comment.empty() ? "" : "\n") + form;
    }
    entry.folder = folder_of(stub, "stubs");
    entry.noreturn = !m_returning[stub.at];
    if (m_tables) {
        std::string others;
        constexpr size_t most_names = 64; // each copy of the stub gets the comment
        const size_t count = std::min(stub.other_rows.size(), most_names);
        for (uint32_t row : std::span(stub.other_rows).first(count)) {
            const uint64_t place = m_image.section_offset(
                Section::StubAddresses, uint64_t { row } * size_of_stub_address, size_of_stub_address);
            others += (others.empty() ? "also " : ", ")
                + stub_name(*m_tables.names, m_image.is_x86(), { m_image.load<uint64_t>(place) });
        }
        if (count < stub.other_rows.size())
            others += std::format(" and {} more", stub.other_rows.size() - count);
        if (!others.empty())
            entry.comment += (entry.comment.empty() ? "" : "\n") + others;
        entry.is_poll_at_prologue = is_poll_at_prologue(main);
    }
    if (is_trap(main))
        entry.comment = "never entered: there is only a trap here";
    if (const std::optional<Signature> signature = signature_of(stub)) {
        entry.prototype = declaration(*signature, m_image.is_x86());
        if (signature->is_flag)
            entry.comment += std::format(
                "\nanswers in the flags: true if {}", signature->is_true_if_not_zero ? "not zero (jne)" : "zero (je)");
        if (signature->has_zero)
            entry.comment += "\nthe zero flag says whether the result is 0";
        // Slow paths save all vector registers for operations of the runtime, which says nothing about arguments.
        constexpr Registers general = register_bit(first_vector_register) - 1;
        entry.undeclared = stub.effects.taken & registers_of_calls(m_image.is_x86()) & general;
        for (const Argument& argument : signature->arguments)
            entry.undeclared &= ~register_bit(argument.reg);
    }
    return entry;
}

std::string Builder::base_of(const Stub& stub) const
{
    std::string_view name = main_of(stub).base;
    if (name.starts_with("stub_"))
        name.remove_prefix(5);
    return std::string(name);
}

// Which way a property is read is of no interest where its name matters.
std::string base_of_thunks(std::string name)
{
    for (std::string_view word : { "KeepingRegisters", "CheckingColumn", "_UnderNameWithColumn" }) {
        if (size_t place = name.find(word); place != std::string::npos)
            name.erase(place, word.size());
    }
    return name;
}

bool Builder::makes_error(const Rule& rule) const
{
    return m_tables && rule.operation != none && text_of_operation(rule.operation).starts_with("New");
}

std::map<uint32_t, Builder::BodyOfThunks> Builder::bodies_of_thunks() const
{
    std::map<uint32_t, BodyOfThunks> bodies;
    for (const Thunk& thunk : m_reader.thunks()) {
        auto [place, is_new] = bodies.try_emplace(thunk.body);
        const Stub* stub = find(thunk.body);
        if (!is_new || !stub)
            continue;
        const std::string base = base_of_thunks(base_of(*stub));
        place->second = { stub, base.empty() ? std::format("stub_{:x}", stub->at) : base, description_of(main_of(*stub)),
            folder_of(*stub, "thunks"), signature_of(*stub) };
    }
    return bodies;
}

std::string Builder::text_of_source(const OperandSource& source) const
{
    const bool is_x86 = m_image.is_x86();
    switch (source.kind) {
    case OperandSource::Kind::Register:
        return register_name(is_x86, source.reg);
    case OperandSource::Kind::Frame:
    case OperandSource::Kind::Stack: {
        const std::string_view base =
            source.kind == OperandSource::Kind::Frame ? (is_x86 ? "rbp" : "x29") : (is_x86 ? "rsp" : "sp");
        return std::format("[{}{}{:#x}]", base, source.displacement < 0 ? "-" : "+",
            std::abs(static_cast<int64_t>(source.displacement)));
    }
    case OperandSource::Kind::Constant:
        return std::format("{:#x}", source.constant);
    default:
        return "?";
    }
}

// Adds what a thunk sets a register to, if that has a name.
void Builder::add_constant(NameOfThunk& name, const BodyOfThunks& body, const Rule& rule, uint64_t constant) const
{
    const std::optional<std::string> text = m_numbers.name(rule.space, constant, rule.detail);
    if (!text)
        return;
    const bool makes_cell = body.base.starts_with("AllocateCell") || body.base.starts_with("via_AllocateSlow");
    if (rule.space == Space::ThrowWord || rule.space == Space::RuntimeErrorKind || rule.space == Space::ErrorKind) {
        // Some stubs only make the error object, as `new Error()` does.
        name.is_error = rule.space == Space::ThrowWord || !m_returning[body.stub->at];
        if (name.is_error)
            name.whole = "throw_" + *text;
        else if (makes_error(rule))
            name.whole = (rule.space == Space::ErrorKind ? "new_" : "new_error_") + *text;
        else
            name.bound += '_' + *text;
    } else if (rule.space == Space::GlobalBinding && body.base.contains("GetGlobalBinding"))
        name.whole = "global_" + *text;
    else if (rule.space == Space::Allocation && makes_cell)
        name.whole = *text;
    else
        (rule.space == Space::JSValue ? name.values : name.bound) += '_' + *text;
}

SharedEntry Builder::entry_of(const Thunk& thunk, const BodyOfThunks& body) const
{
    SharedEntry entry { .code_start = thunk.start,
        .code_end = thunk.end,
        .name = {},
        .comment = body.description,
        .prototype = {},
        .folder = body.folder };
    entry.is_thunk = true;
    entry.is_jump = thunk.moves_nothing;
    entry.body = thunk.body;
    entry.noreturn = !m_returning[thunk.start];
    if (!body.stub)
        return entry;

    NameOfThunk name;
    std::string sources;
    std::string moves;
    bool says_more_than_code = false;
    const std::span<const MovedOperand> moved = m_reader.operands(thunk);
    for (const MovedOperand& operand : moved) {
        const Rule* rule = body.stub->rule(operand.to);
        const Argument* argument = nullptr;
        if (body.signature) {
            const auto found = std::ranges::find(body.signature->arguments, operand.to, &Argument::reg);
            argument = found != body.signature->arguments.end() ? &*found : nullptr;
        }
        std::string text = text_of_source(operand.source);
        if (operand.source.kind == OperandSource::Kind::Constant && rule) {
            if (std::optional<std::string> known = m_numbers.text(rule->space, operand.source.constant, rule->detail)) {
                text = std::move(*known);
                says_more_than_code = true;
            }
            add_constant(name, body, *rule, operand.source.constant);
        } else if (operand.source.kind == OperandSource::Kind::Register)
            sources += "_of_" + text;
        if (operand.source.kind == OperandSource::Kind::Unknown)
            continue; // it has its own code for that
        says_more_than_code |= argument != nullptr;
        moves += std::format("{}{} = {}", moves.empty() ? "" : ", ",
            argument ? argument->name : register_name(m_image.is_x86(), operand.to), text);
    }
    if (name.is_error && moved.size() == 1)
        entry.comment = moves.substr(moves.find(" = ") + 3);
    else if (says_more_than_code)
        entry.comment = moves + (entry.comment.empty() ? "" : "\n") + entry.comment;
    if (body.signature) {
        Signature signature = *body.signature;
        signature.never_returns = entry.noreturn;
        const auto more = m_changed_by_thunks.find(thunk.start);
        if (signature.changed && more != m_changed_by_thunks.end())
            *signature.changed |= more->second;
        if (move_arguments(signature, moved))
            entry.prototype = declaration(signature, m_image.is_x86());
    }
    // From the constant that says most to the others.
    if (name.whole)
        entry.name = *name.whole;
    else if (!body.base.empty())
        entry.name = body.base + (!name.bound.empty() ? name.bound : !name.values.empty() ? name.values
                                         : moved.size() == 1                              ? sources
                                                                                          : "");
    return entry;
}

std::vector<SharedEntry> Builder::entries_of_thunks()
{
    const std::vector<Thunk>& thunks = m_reader.thunks();
    std::vector<SharedEntry> entries(thunks.size());
    const std::map<uint32_t, BodyOfThunks> bodies = bodies_of_thunks();
    parallel_for(thunks.size(), [&](size_t first, size_t last, unsigned) {
        for (size_t index = first; index < last; ++index)
            entries[index] = entry_of(thunks[index], bodies.find(thunks[index].body)->second);
    });
    for (SharedEntry& entry : entries)
        use_name(entry.name, entry.code_start);
    return entries;
}

std::vector<Comment> Builder::comments() const
{
    std::vector<Comment> result;
    if (!m_tables)
        return result;
    for (const SharedCodeReader::RuntimeCall& call : m_reader.runtime_calls())
        result.push_back({ call.at, Topic::Call, text_of_operation(call.entry) });
    return result;
}

} // namespace

SharedCode::SharedCode(const Image& image, InstanceLayout& instance, const Numbers& numbers)
    : m_image(image)
{
    const Header& header = image.header();
    std::vector<ListedStub> listed;
    StubTables tables;
    try {
        for (uint32_t index = 0; index < header.section(Section::SharedCodeCopies).size / 4; ++index) {
            const uint32_t copy = image.section_word(Section::SharedCodeCopies, index);
            // In the order that image/AOTCodeLinker.cpp puts them in. This also limits their number.
            const uint64_t least = m_copies.empty() ? 0 : uint64_t { m_copies.back() } + header.shared_code_size;
            if (copy < least || uint64_t { copy } + header.shared_code_size > header.functions_end)
                fail("copy {} of the stubs is at 0x{:x}", index, copy);
            m_copies.push_back(copy);
        }
        listed = read_listed_stubs(image);
        tables = find_tables(image, listed);
        if (!tables)
            m_warnings.emplace_back(
                "the stubs are of an engine that this loader has no names for; regenerate src/aot_*.inc");
    } catch (const FormatError& error) {
        m_warnings.push_back(std::format("cannot read the stubs: {}", error.what()));
        listed.clear();
    }
    m_engine = tables.names;

    Builder builder(image, tables, listed, m_copies, numbers);
    builder.find_rules(instance);
    builder.find_words(m_words, instance);
    builder.name_stubs(instance);
    m_comments = builder.comments();
    m_warnings.insert(m_warnings.end(), builder.warnings().begin(), builder.warnings().end());

    // In the order of their places: the thunks are behind the stubs.
    m_entry_at.assign(builder.reader().size(), none);
    auto add = [&](SharedEntry entry, std::vector<Operand> operands) {
        m_entry_at[entry.code_start] = static_cast<uint32_t>(m_entries.size());
        m_entries.push_back(std::move(entry));
        m_first_operands.push_back(static_cast<uint32_t>(m_operands.size()));
        std::ranges::stable_sort(operands, [](const Operand& a, const Operand& b) {
            return a.parameter.constant.has_value() > b.parameter.constant.has_value();
        });
        m_operands.insert(m_operands.end(), operands.begin(), operands.end());
    };
    size_t next_thunk = 0;
    const std::vector<Thunk>& thunks = builder.reader().thunks();
    std::vector<SharedEntry> entries_of_thunks = builder.entries_of_thunks();
    auto add_thunks_before = [&](uint32_t limit) {
        for (; next_thunk < thunks.size() && thunks[next_thunk].start < limit; ++next_thunk)
            add(std::move(entries_of_thunks[next_thunk]), builder.operands_of(thunks[next_thunk]));
    };
    for (const Stub& stub : builder.stubs()) {
        add_thunks_before(stub.at);
        std::vector<Operand> operands;
        for (const Rule& rule : stub.rules)
            operands.push_back({ rule.reg, { .space = rule.space, .detail = rule.detail } });
        add(builder.entry_of(stub), std::move(operands));
    }
    add_thunks_before(none);
    m_first_operands.push_back(static_cast<uint32_t>(m_operands.size()));
}

uint32_t SharedCode::index_of(uint32_t code_offset) const
{
    const uint32_t offset = offset_in_first_copy(code_offset);
    return offset < m_entry_at.size() ? m_entry_at[offset] : none;
}

const SharedEntry* SharedCode::entry(uint32_t code_offset) const
{
    const uint32_t index = index_of(code_offset);
    return index != none ? &m_entries[index] : nullptr;
}

uint32_t SharedCode::offset_in_first_copy(uint32_t code_offset) const
{
    const auto next = std::ranges::upper_bound(m_copies, code_offset); // they ascend and do not overlap
    const bool is_inside = next != m_copies.begin() && code_offset - *std::prev(next) < m_image.header().shared_code_size;
    return is_inside ? code_offset - *std::prev(next) : none;
}

std::span<const SharedCode::Operand> SharedCode::operands(uint32_t entry) const
{
    const uint32_t index = index_of(entry);
    if (index == none)
        return {};
    return std::span(m_operands).subspan(m_first_operands[index], m_first_operands[index + 1] - m_first_operands[index]);
}

Parameter SharedCode::word_behind_call(uint32_t entry) const
{
    const uint32_t offset = offset_in_first_copy(entry);
    const auto found = std::ranges::lower_bound(m_words, offset, {}, &std::pair<uint32_t, Parameter>::first);
    return found != m_words.end() && found->first == offset ? found->second : Parameter {};
}

void SharedCode::add_code(std::vector<CodeItem>& items) const
{
    for (size_t copy = 0; copy < m_copies.size(); ++copy) {
        for (const SharedEntry& entry : m_entries) {
            items.push_back({ .code_start = m_copies[copy] + entry.code_start,
                .code_end = entry.code_end ? m_copies[copy] + entry.code_end : 0,
                .index = entry.row,
                .kind = entry.is_thunk ? ItemKind::Thunk : ItemKind::Stub,
                .noreturn = entry.noreturn,
                .is_jump = entry.is_jump,
                .name = copy && !entry.name.empty() ? std::format("{}__copy{}", entry.name, copy) : entry.name,
                .comment = entry.comment,
                .prototype = entry.prototype,
                .folder = entry.folder,
                .undeclared = entry.undeclared });
        }
    }
}

// The instruction in front of `end` if the code from `start` on goes on there. Nothing if what is between them is not only
// instructions.
std::optional<uint32_t> SharedCode::last_step_before(uint32_t end, uint32_t start) const
{
    for (uint32_t at = start; at < end;) {
        const std::optional<CodeStep> step = code_step_at(m_image, at);
        if (!step || step->next <= at)
            return std::nullopt;
        if (step->next == end) {
            bool goes_on = step->flow == CodeStep::Flow::GoesOn || step->flow == CodeStep::Flow::Branches;
            if (step->flow == CodeStep::Flow::Calls) { // the entry is a return address
                const SharedEntry* callee = entry(step->target);
                goes_on = callee && !callee->noreturn;
            }
            return goes_on ? std::optional(at) : std::nullopt;
        }
        at = step->next;
    }
    return std::nullopt;
}

void SharedCode::annotate(Annotations& notes) const
{
    for (uint32_t copy : m_copies) {
        for (const Comment& comment : m_comments)
            notes.comment(m_image.place_of_code(copy + comment.at), comment.topic, comment.text);
    }
    // Stubs that run into the next entry. IDA has no reference for that, and its analysis removes a function that nothing
    // but the one in front of it leads to.
    for (size_t index = 1; index < m_entries.size(); ++index) {
        const uint32_t entry = m_entries[index].code_start;
        const std::optional<uint32_t> last = last_step_before(entry, m_entries[index - 1].code_start);
        for (uint32_t copy : m_copies) {
            if (last)
                notes.references.push_back(
                    { m_image.place_of_code(copy + *last), m_image.place_of_code(copy + entry), ReferenceKind::Jump });
        }
    }
    // Each row of StubAddresses points at one of the stubs above.
    const Range& section = m_image.header().section(Section::StubAddresses);
    for (const SharedEntry& entry : m_entries) {
        if (entry.row == none || uint64_t { entry.row + 1 } * 16 > section.size)
            continue;
        const uint64_t row = section.offset + uint64_t { entry.row } * 16;
        try {
            const uint64_t key = m_image.load<uint64_t>(row);
            const uint32_t offset = m_image.load<uint32_t>(row + 8);
            const uint32_t uses = m_image.load<uint32_t>(row + 12);
            notes.comment(row, Topic::Data,
                std::format("StubAddress[{}] key 0x{:x}: {} (code +0x{:x}{}{})", entry.row, key,
                    entry.name.empty() ? std::format("stub_{:x}", offset) : entry.name, offset,
                    uses ? ", uses call convention" : "", entry.code_start ? std::string() : ""));
            notes.names.push_back({ row, std::format("stubaddr_{}", entry.row) });
            if (entry.code_start < m_image.header().code_size)
                notes.references.push_back({ row, m_image.place_of_code(entry.code_start), ReferenceKind::Data });
        } catch (const FormatError&) {
        }
    }
}

} // namespace bunaot

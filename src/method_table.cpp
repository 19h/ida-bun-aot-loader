#include "method_table.hpp"

#include "code_steps.hpp"
#include "support.hpp"

#include <algorithm>

namespace bunaot {

MethodTable::MethodTable(const Image& image, const InstanceLayout& instance, const Functions& functions, const Objects& objects)
    : m_image(image)
    , m_instance(instance)
    , m_table_words(instance.size_of_method_table / sizeof(uint32_t))
    , m_start(instance.part(Area::MethodTable).start)
    , m_shapes(std::min(image.program_word(32), image.table("layouts").count))
{
    const uint64_t words = image.section(Section::MethodTable).size() / sizeof(uint32_t);
    if (!words)
        return;
    if (m_table_words > words)
        fail("it has {} words of {}", words, m_table_words);
    read_places(read_selectors());
    find_origins();
    find_dispatches();
    find_targets(functions, objects);
}

uint32_t MethodTable::method_at(uint32_t place) const
{
    const uint64_t offset = uint64_t { m_image.section_word(Section::MethodTable, place) } * (m_image.is_x86() ? 1 : 4);
    const std::span<const uint32_t> starts = m_image.function_starts();
    if (!offset || !std::ranges::binary_search(starts, offset) || offset >= m_image.header().functions_end)
        return none;
    return static_cast<uint32_t>(offset);
}

// The unit that looks a method up passes a site whose name is that of the method.
uint32_t MethodTable::key_in_lookup(uint32_t start, uint32_t end) const
{
    const uint8_t register_of_site = m_image.is_x86() ? uint8_t { x86::r10 } : uint8_t { arm64::x9 };
    const InstanceLayout::Part& answers = m_instance.part(Area::SiteAnswerIndices);
    const uint64_t names = m_image.section(Section::NamesOfSites).size() / sizeof(uint16_t);
    std::optional<int64_t> value;
    uint32_t key = none;
    CodeSteps(m_image).for_each(start, end, [&](const walk::Step& step) {
        const bool leaves = step.action == walk::Action::Call || step.action == walk::Action::Jump;
        if (leaves && value && key == none) {
            const int64_t distance = *value - answers.start;
            if (distance >= 0 && distance % 2 == 0 && static_cast<uint64_t>(distance / 2) < names)
                key = key_of_site(static_cast<uint64_t>(distance / 2));
        }
        if (step.action == walk::Action::Constant && step.to == register_of_site)
            value = step.value;
        else if (step.action == walk::Action::KeepBits && step.to == register_of_site && value)
            value = (*value & ~(int64_t { 0xffff } << step.shift)) | step.value;
        else if (leaves || step.written >> register_of_site & 1)
            value.reset();
    });
    return key;
}

uint32_t MethodTable::key_of_site(uint64_t site) const
{
    constexpr uint16_t is_long = 0xffff;
    const uint64_t place = m_image.section_offset(Section::NamesOfSites, site * 2, 2);
    const uint32_t key = m_image.load<uint16_t>(place);
    return key == is_long ? m_image.load<uint16_t>(place + 2) | uint32_t { m_image.load<uint16_t>(place + 4) } << 16 : key;
}

std::map<uint32_t, uint32_t> MethodTable::read_selectors()
{
    const std::span<const uint32_t> starts = m_image.function_starts();
    const uint32_t words = static_cast<uint32_t>(m_image.section(Section::MethodTable).size() / sizeof(uint32_t));
    std::map<uint32_t, uint32_t> selector_of_lookup;
    std::unordered_map<uint32_t, uint32_t> key_of_unit;
    size_t without_name = 0;
    for (uint32_t lookup = 0; lookup < words - m_table_words; ++lookup) {
        const uint32_t start = method_at(m_table_words + lookup);
        if (start == none)
            continue;
        auto [known, is_new] = key_of_unit.try_emplace(start);
        if (is_new)
            known->second = key_in_lookup(start, *std::ranges::upper_bound(starts, start));
        if (known->second >= m_image.header().end_of_identifiers) {
            ++without_name;
            continue;
        }
        selector_of_lookup.emplace(lookup, static_cast<uint32_t>(m_selectors.size()));
        m_selectors.push_back({ .key = known->second, .lookup = lookup });
    }
    if (without_name)
        m_warnings.push_back(std::format("{} methods in the table of methods have no name", without_name));
    return selector_of_lookup;
}

void MethodTable::read_places(const std::map<uint32_t, uint32_t>& selector_of_lookup)
{
    // MethodTableDependentData (object/AOTFunctionData.h)
    struct Row {
        uint32_t guard;
        uint32_t distance; // from the instance register
        uint32_t lookup;
    };
    const Table dependents = m_image.table("methodTableDependents");
    for (uint32_t index = 0; index < dependents.count; ++index) {
        const Row row = m_image.load<Row>(m_image.element(dependents, index, sizeof(Row)));
        const int64_t distance = row.distance - m_start;
        const auto selector = selector_of_lookup.find(row.lookup);
        if (selector == selector_of_lookup.end() || distance < 0 || distance % 4 || distance / 4 >= m_table_words
            || method_at(static_cast<uint32_t>(distance / 4)) == none)
            fail("row {} of its guards makes no sense", index);
        const uint32_t place = static_cast<uint32_t>(distance / 4);
        m_selectors[selector->second].places.push_back(place);
        m_guards[place] = row.guard;
    }
}

MethodTable::ClassesOfGuard MethodTable::read_guards(std::vector<bool>& is_class) const
{
    // LayoutData, ClassData, NamedClassGuardData (object/AOTLayoutData.h); offsets are from the start of the tables.
    constexpr uint32_t kind_of_class = 1;
    constexpr uint32_t size_of_class = 56;
    constexpr uint32_t place_of_guards = 44; // in ClassData
    constexpr uint32_t flags_of_guard = 0x80000001;
    struct Guard {
        uint32_t name;
        uint32_t bit;
    };
    const uint64_t tables = m_image.header().section(Section::ProgramTables).offset;
    const Table layouts = m_image.table("layouts");
    ClassesOfGuard result;
    uint64_t guards = 0;
    for (uint32_t shape = 1; shape < is_class.size(); ++shape) {
        const uint32_t layout = m_image.load<uint32_t>(m_image.element(layouts, shape, 4));
        if (!layout)
            continue;
        const uint32_t word = m_image.load<uint32_t>(tables + layout);
        if ((word & 15) != kind_of_class)
            continue;
        is_class[shape] = true;
        const uint32_t in_front = size_of_class + (word >> 28 & 1 ? 4 : 0) + (word >> 29 & 1 ? 16 : 0);
        if (layout < in_front)
            fail("layout {} is at 0x{:x}", shape, layout);
        const uint32_t list = m_image.load<uint32_t>(tables + layout - in_front + place_of_guards);
        if (!list)
            continue;
        const uint32_t count = m_image.load<uint32_t>(tables + list);
        guards += count;
        if (guards * sizeof(Guard) > m_image.bytes().size())
            fail("there are too many guards");
        for (uint32_t index = 0; index < count; ++index) {
            const Guard guard = m_image.load<Guard>(tables + list + 4 + uint64_t { index } * sizeof(Guard));
            result[guard.bit & ~flags_of_guard].emplace_back(shape, guard.name);
        }
    }
    return result;
}

// A selector does not state its origin. But all of its entries belong to classes: origin = place + shape, and the guard
// of a row leads to the classes that it can be about.
void MethodTable::find_origins()
{
    constexpr uint64_t most_steps = 1 << 24;
    std::vector<bool> is_class(m_shapes);
    const ClassesOfGuard classes_of_guard = read_guards(is_class);
    uint64_t steps = 0;
    size_t unclear = 0;
    for (Selector& selector : m_selectors) {
        std::map<uint32_t, uint32_t> votes;
        for (uint32_t place : selector.places) {
            const auto classes = classes_of_guard.find(m_guards[place]);
            if (classes == classes_of_guard.end())
                continue;
            if ((steps += classes->second.size()) > most_steps)
                fail("its guards are for too many classes");
            for (auto [shape, name] : classes->second) {
                if (name == selector.key)
                    ++votes[place + shape];
            }
        }
        uint32_t most = 0;
        for (auto [origin, count] : votes) {
            if (count == most)
                selector.origin = none;
            else if (count > most) {
                most = count;
                selector.origin = origin;
            }
        }
        const bool is_wrong = std::ranges::any_of(selector.places, [&](uint32_t place) {
            return selector.origin <= place || selector.origin - place >= m_shapes || !is_class[selector.origin - place];
        });
        if (selector.origin != none && is_wrong)
            selector.origin = none;
        unclear += selector.origin == none;
    }
    if (unclear)
        m_warnings.push_back(
            std::format("{} of {} methods in the table of methods have no place", unclear, m_selectors.size()));
}

// x86-64: lea rcx, [r13 + 4 * origin + start of the table]; ...; mov r12, [r13 + start of the code]; add r12, rcx; call r12
// ARM64: add x1, x26, #high, lsl #12; add x1, x1, #low; add x1, x1, w0, sxtw #2; ldr w1, [x1]; ...; blr x11
std::optional<MethodTable::Dispatch> MethodTable::dispatch_at(CodeSteps& code, uint32_t at, uint32_t end) const
{
    constexpr uint32_t longest_way = 100; // from the address to the call
    const std::span<const uint8_t> bytes = m_image.code();
    uint32_t next = at;
    int64_t distance = -m_start;
    if (m_image.is_x86()) {
        // REX.WB, lea, a register and r13 with 32 bits
        if (end - at < 7 || bytes[at + 1] != 0x8d || (bytes[at] != 0x49 && bytes[at] != 0x4d) || (bytes[at + 2] & 0xc7) != 0x85)
            return std::nullopt;
        distance += load_from<int32_t>(bytes, at + 3);
        next += 7;
    } else {
        if (end - at < 12)
            return std::nullopt;
        const arm64::Instruction high = arm64::decode(load_from<uint32_t>(bytes, at));
        if (high.operation != arm64::Operation::AddImmediate || high.first != arm64::x26)
            return std::nullopt;
        distance += high.immediate;
        next += 4;
        const arm64::Instruction low = arm64::decode(load_from<uint32_t>(bytes, next));
        uint8_t table = high.destination;
        if (low.operation == arm64::Operation::AddImmediate && low.first == high.destination) {
            distance += low.immediate;
            table = low.destination;
            next += 4;
        }
        // add x, table, w, sxtw #2: without it any address of the instance would do.
        constexpr uint32_t mask = 0xffe0fc00;
        const uint32_t word = end - next < 4 ? 0 : load_from<uint32_t>(bytes, next);
        if ((word & mask) != 0x8b20c800 || (word >> 5 & 31) != table)
            return std::nullopt;
    }
    if (distance <= 0 || distance % 4 || distance / 4 >= int64_t { m_table_words } + m_shapes)
        return std::nullopt;
    constexpr uint8_t x11 = 11;
    const uint8_t callee = m_image.is_x86() ? uint8_t { x86::r12 } : x11;
    for (const uint32_t limit = static_cast<uint32_t>(std::min<uint64_t>(end, uint64_t { at } + longest_way)); next < limit;) {
        const std::span<const walk::Step> steps = code.decode(next, end);
        if (steps.empty())
            return std::nullopt;
        const walk::Step& step = steps.front();
        if (step.action == walk::Action::CallAway || step.action == walk::Action::JumpAway)
            return step.from == callee && !step.memory.is_used
                ? std::optional(Dispatch { next, static_cast<uint32_t>(distance / 4) })
                : std::nullopt;
        if (step.action == walk::Action::Jump || step.action == walk::Action::Return || step.action == walk::Action::Trap)
            return std::nullopt;
        next = step.next;
    }
    return std::nullopt;
}

void MethodTable::find_dispatches()
{
    if (m_selectors.empty())
        return;
    const std::span<const uint32_t> starts = m_image.function_starts();
    std::array<std::vector<Dispatch>, max_workers> found;
    parallel_for(starts.size() - 1, [&](size_t first, size_t end_of_part, unsigned worker) {
        CodeSteps code(m_image);
        const uint32_t step = m_image.is_x86() ? 1 : 4;
        for (size_t unit = first; unit < end_of_part; ++unit) {
            for (uint64_t at = starts[unit]; at < starts[unit + 1]; at += step) {
                if (std::optional<Dispatch> dispatch = dispatch_at(code, static_cast<uint32_t>(at), starts[unit + 1]))
                    found[worker].push_back(*dispatch);
            }
        }
    });
    for (const std::vector<Dispatch>& part : found)
        m_dispatches.insert(m_dispatches.end(), part.begin(), part.end());
}

// What can be called from each origin that code uses. Entries of classes that need no guard have no row, and so do
// some methods altogether: for those the classes themselves say which of their methods is at a place.
void MethodTable::find_targets(const Functions& functions, const Objects& objects)
{
    for (const Selector& selector : m_selectors) {
        const std::string& name = name_of(selector.key);
        if (selector.origin == none)
            continue;
        Target& target = m_targets[selector.origin];
        target.names.insert(name);
        for (uint32_t place : selector.places)
            target.methods.insert(method_at(place));
    }
    std::vector<uint32_t> others; // places
    for (uint32_t place = 0; place < m_table_words; ++place) {
        if (!m_guards.contains(place) && method_at(place) != none)
            others.push_back(place);
    }
    std::set<uint32_t> origins;
    for (const Dispatch& dispatch : m_dispatches)
        origins.insert(dispatch.origin);
    std::unordered_map<uint32_t, const Class*> class_of_shape;
    for (const Class& next : objects.classes()) {
        if (next.shape)
            class_of_shape.emplace(next.shape, &next);
    }
    std::unordered_map<uint32_t, uint32_t> source_of; // by FunctionID
    for (const Unit& unit : functions.units()) {
        if (unit.function != none && unit.source != none)
            source_of.emplace(unit.function, unit.source);
    }
    constexpr uint64_t most_steps = 1 << 26;
    uint64_t steps = uint64_t { others.size() } * origins.size();
    if (steps > most_steps)
        fail("it is about too many classes");
    // The key under which a class has the code of a place; `none` if it has not.
    auto key_in_class = [&](const Class& owner, uint32_t place) {
        const uint32_t unit = functions.unit_at(method_at(place));
        const uint32_t source = unit == none ? none : functions.units()[unit].source;
        if ((steps += owner.members.size()) > most_steps)
            fail("it is about too many classes");
        for (const ClassMember& member : owner.members) {
            const auto found = source_of.find(member.function);
            if (!member.is_static && member.kind == ClassMember::Kind::Method && member.key && found != source_of.end()
                && found->second == source)
                return member.key;
        }
        return none;
    };
    for (uint32_t origin : origins) {
        std::set<uint32_t> keys;
        std::set<uint32_t> methods; // code offsets
        for (uint32_t place : others) {
            const auto owner = place < origin ? class_of_shape.find(origin - place) : class_of_shape.end();
            const uint32_t key = owner == class_of_shape.end() ? none : key_in_class(*owner->second, place);
            if (key == none)
                continue;
            name_of(key);
            keys.insert(key);
            methods.insert(method_at(place));
            m_key_of_place.emplace(place, key);
        }
        Target& target = m_targets[origin];
        const bool is_known = !target.names.empty();
        if (keys.size() != 1 || (is_known && !target.names.contains(name_of(*keys.begin()))))
            continue;
        target.names.insert(name_of(*keys.begin()));
        target.methods.merge(methods);
    }
}

// For comments, as the program writes it: ".getEnd()".
const std::string& MethodTable::name_of(uint32_t key)
{
    auto [known, is_new] = m_names.try_emplace(key);
    if (is_new)
        known->second = printable(m_image.access(key), 100);
    return known->second;
}

void MethodTable::annotate(Annotations& notes) const
{
    const Range& section = m_image.header().section(Section::MethodTable);
    const uint32_t words = static_cast<uint32_t>(section.size / sizeof(uint32_t));
    if (m_table_words >= words)
        return;
    auto place_of = [&](uint32_t word) { return section.offset + uint64_t { word } * sizeof(uint32_t); };
    notes.names.push_back({ place_of(m_table_words), "aot_MethodTable_lookups" });
    for (uint32_t word = 0; word < words; ++word) {
        if (uint32_t method = method_at(word); method != none)
            notes.references.push_back({ place_of(word), m_image.place_of_code(method), ReferenceKind::Data });
    }
    for (const Selector& selector : m_selectors) {
        const std::string& name = m_names.at(selector.key);
        for (uint32_t place : selector.places)
            notes.comment(place_of(place), Topic::Data, name);
        notes.comment(place_of(m_table_words + selector.lookup), Topic::Data, "finds " + name);
    }
    for (const auto& [place, key] : m_key_of_place)
        notes.comment(place_of(place), Topic::Data, m_names.at(key));

    constexpr size_t most_references = 1 << 20;
    size_t references = 0;
    for (const Dispatch& dispatch : m_dispatches) {
        const auto target = m_targets.find(dispatch.origin);
        // Without a name it may as well be the address of something behind the table.
        if (target == m_targets.end() || target->second.names.empty())
            continue;
        const auto& [names, methods] = target->second;
        std::string text;
        for (const std::string& name : names)
            (text += text.empty() ? "" : " or ") += name + "()";
        if (methods.size() > 1)
            text += std::format(", one of {} methods", methods.size());
        const uint64_t at = m_image.place_of_code(dispatch.call);
        notes.comment(at, Topic::Call, std::move(text));
        if ((references += methods.size()) > most_references)
            continue;
        for (uint32_t method : methods)
            notes.references.push_back({ at, m_image.place_of_code(method), ReferenceKind::Call });
    }
}

} // namespace bunaot

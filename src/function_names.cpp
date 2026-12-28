// Names of the functions: which of the places that give one away wins, and how it looks in the database.
#include "functions.hpp"

#include <algorithm>
#include <cctype>
#include <tuple>
#include <unordered_set>

namespace bunaot {

namespace {

constexpr size_t longest_name = 160;

bool is_accessor(std::string_view label) { return label.starts_with("get ") || label.starts_with("set "); }

// size for "get size" and "set size".
std::string_view key_of_accessor(std::string_view label) { return is_accessor(label) ? label.substr(4) : label; }

// What is legible of a name in an identifier: Symbol_iterator for [Symbol.iterator], ArrayIterator for %ArrayIterator%.
std::string word_of(std::string_view text)
{
    auto is_legible = [](unsigned char c) { return c >= 0x80 || std::isalnum(c) || c == '_' || c == '$' || c == '#'; };
    size_t first = 0;
    size_t last = std::min(text.size(), longest_name);
    while (first < last && !is_legible(static_cast<unsigned char>(text[first])))
        ++first;
    while (last > first && !is_legible(static_cast<unsigned char>(text[last - 1])))
        --last;
    std::string result(text.substr(first, last - first));
    std::erase(result, '%');
    return result.empty() ? "_" : identifier_from("", result);
}

} // namespace

void Functions::set_name(uint32_t source, NameSource origin, std::string_view text)
{
    if (source >= m_known.size() || text.empty())
        return;
    Name& known = m_known[source];
    if (known.source == NameSource::Stated && origin == NameSource::Builtin) {
        // Array.prototype.map says more than map.
        std::string_view last = text.substr(text.find_last_of('.') + 1);
        if (known.label != last)
            return;
        origin = NameSource::Stated;
    } else if (is_accessor(text) && (known.label == text.substr(0, 3) || known.label == text.substr(4))) {
        // The name in the source can be the one of the descriptor, { get: () => from[key] }, or that of the property.
        if (known.label == text.substr(4))
            origin = known.source;
    } else if (known.source <= origin)
        return;

    std::string name = printable(text, longest_name);
    std::string accessor;
    std::string word = word_of(name);
    if (origin == NameSource::Callback) {
        name = "callback of " + name;
        word += "_cb";
    } else if (origin == NameSource::Module) {
        constexpr size_t longest_path = 80;
        name = "module " + m_modules.label(module_of(source));
        std::string_view path = text.substr(text.size() - std::min(text.size(), longest_path));
        path.remove_prefix(std::min(path.find_first_not_of("/#"), path.size()));
        word = "module_" + identifier_from("", path);
    } else {
        FunctionKind kind = kind_of(source);
        accessor = kind.is_getter() ? "get " : kind.is_setter() ? "set " : "";
        // Some names have it already.
        if (!accessor.empty() && !name.starts_with(accessor)) {
            name = accessor + name;
            word = accessor.substr(0, 3) + "_" + word;
        }
        if (text == "default") {
            std::string module = m_modules.base_name(module_of(source));
            name = "default export of " + module;
            word = identifier_from("", module) + "_default";
        }
    }
    known = { origin, std::move(name), "js_" + word };
}

// From "Foo.static get size": the label is "static get Foo.size", the identifier js_Foo_get_size.
void Functions::set_member_name(uint32_t source, std::string_view text)
{
    size_t dot = text.find('.');
    if (source >= m_known.size() || dot == text.npos)
        return;
    std::string_view owner = text.substr(0, dot);
    std::string_view key = text.substr(dot + 1);
    std::string prefix;
    std::string accessor;
    for (std::string_view word : { "static ", "get ", "set " }) {
        if (!key.starts_with(word))
            continue;
        key.remove_prefix(word.size());
        prefix += word;
        if (word != "static ")
            accessor = std::string(word.substr(0, 3)) + "_";
    }
    Name& known = m_known[source];
    // The image often states the same name without the class.
    std::string_view stated = key_of_accessor(known.label);
    bool is_stated = known.source == NameSource::Stated && stated == key;
    if (known.source <= NameSource::Member && !is_stated)
        return;
    known = { is_stated ? NameSource::Stated : NameSource::Member,
        std::format("{}{}{}{}", prefix, owner, key.starts_with('[') ? "" : ".", printable(key, longest_name)),
        std::format("js_{}_{}{}", word_of(owner), accessor, word_of(key)) };
}

// What the compiler has noticed about bodies.
void Functions::read_facts()
{
    const Table getters = m_image.table("fieldGetters");
    for (uint32_t row = 0; row < getters.count; ++row) {
        uint64_t place = m_image.element(getters, row, 12);
        m_field_of_getter.emplace(source_of(m_image.load<uint32_t>(place)), m_image.load<uint32_t>(place + 4));
    }
    const Table functions = m_image.table("asyncFunctionsWithoutAwait");
    for (uint32_t row = 0; row < functions.count; ++row)
        m_without_await.insert(m_image.load<uint32_t>(m_image.element(functions, row, 4)));
}

void Functions::read_names()
{
    if (m_known.empty())
        return;
    const uint32_t first = m_image.first_closure();
    const std::vector<Module>& modules = m_modules.modules();
    for (const Module& module : modules) {
        if (module.body_source != none)
            set_name(module.body_source, NameSource::Module, module.file);
    }
    for (uint32_t source = 0; source < first; ++source) {
        if (std::optional<uint32_t> name = m_image.stated_name_of(source))
            set_name(source, NameSource::Stated, m_image.string(*name).value_or(""));
    }
    for (const auto& [function, name] : m_modules.named_functions())
        set_name(source_of(function), NameSource::Stated, name);

    const Table builtins = m_image.table("implementedBuiltins");
    for (uint32_t row = 0; m_builtins.is_known() && row < builtins.count; ++row) {
        uint64_t place = m_image.element(builtins, row, 8);
        set_name(source_of(m_image.load<uint32_t>(place)), NameSource::Builtin,
            m_builtins.name(m_image.load<uint32_t>(place + 4)));
    }
    for (const Objects::FunctionName& name : m_objects.function_names()) {
        uint32_t source = source_of(name.function);
        if (name.source == NameSource::Member)
            set_member_name(source, name.name);
        else
            set_name(source, name.source, name.name);
    }
    for (const Class& next : m_objects.classes()) {
        uint32_t source = next.constructor != none ? source_of(next.constructor) : none;
        if (source == none)
            continue;
        m_class_of_constructor.try_emplace(source, next.index);
        // Old code has functions that are called with `new`. Such a one has a better name than Class_12 elsewhere.
        if (!next.name.empty() || kind_of(source).is_constructor())
            set_name(source, NameSource::Constructor, m_objects.class_label(next.index));
    }
    // Nothing in the layout of a class names its private methods.
    for (const auto& [source, constructor] : m_class_around) {
        std::string_view stated = m_known[source].label;
        const std::string_view key = key_of_accessor(stated);
        if (const auto owner = m_class_of_constructor.find(constructor); owner != m_class_of_constructor.end() && key.starts_with('#'))
            set_member_name(source, std::format("{}.{}", m_objects.class_label(owner->second), stated));
    }
    for (const ModuleExport& next : m_modules.exports()) {
        if (next.function != none)
            set_name(source_of(next.function), NameSource::Export, next.name);
    }
}

void Functions::suggest_name(uint32_t source, NameSource origin, std::string name)
{
    source = source_of(source);
    if (origin == NameSource::Callback && name.starts_with('.'))
        name.erase(0, 1);
    if (source < m_known.size())
        set_name(source, origin, name);
}

// ---- Functions around functions ------------------------------------------------

bool Functions::can_be_around(uint32_t parent, uint32_t source) const
{
    // The number of a function is behind that of the one around it.
    if (source >= m_known.size() || parent >= source || module_of(source) != module_of(parent))
        return false;
    // Methods are in the text of the class, which is that of its constructor.
    FunctionKind kind = kind_of(source);
    if (kind_of(parent).is_constructor() && (kind.is_method() || kind.is_getter() || kind.is_setter()))
        return false;
    const std::span<const uint32_t> closures = closures_of(source);
    const std::span<const uint32_t> closures_around = closures_of(parent);
    const SourceText* text = closures.empty() ? nullptr : text_of(closures.front());
    const SourceText* around = closures_around.empty() ? nullptr : text_of(closures_around.front());
    return !text || !around || (around->start <= text->start && text->end <= around->end);
}

void Functions::suggest_parent(uint32_t source, uint32_t parent)
{
    if (can_be_around(parent, source))
        m_parent_candidates.emplace_back(source, parent);
}

void Functions::doubt_parent(uint32_t source, uint32_t other)
{
    if (can_be_around(other, source))
        m_parent_doubts.emplace_back(source, other);
}

namespace {

using Candidate = std::pair<uint32_t, uint32_t>; // a function, and one that can be around it

// The longest row that has one candidate for each function and never descends. `candidates` ascend by function, and of
// one function the greatest comes first.
std::vector<Candidate> longest_row(std::span<const Candidate> candidates)
{
    struct Link {
        Candidate candidate;
        uint32_t before; // place in `links`
    };
    std::vector<Link> links;
    std::vector<uint32_t> ends; // for each length the row that ends with the least number, by the place in `links`
    auto number = [&](uint32_t link) { return links[link].candidate.second; };
    for (const Candidate& next : candidates) {
        const auto end = std::ranges::upper_bound(ends, next.second, {}, number);
        const uint32_t link = static_cast<uint32_t>(links.size());
        links.push_back({ next, end != ends.begin() ? *std::prev(end) : none });
        if (end != ends.end())
            *end = link;
        else
            ends.push_back(link);
    }
    std::vector<Candidate> row;
    for (uint32_t link = ends.empty() ? none : ends.back(); link != none; link = links[link].before)
        row.push_back(links[link].candidate);
    std::ranges::reverse(row);
    return row;
}

} // namespace

// Code of several functions can make one, because one of them was inlined in the others. What is around it follows from
// the numbers: those of a module go level by level, so the function around does not come in front of the one around the
// function in front. The longest row that keeps to this is right, and between two functions in the same one all are in it.
void Functions::choose_parents()
{
    std::vector<Candidate>& candidates = m_parent_candidates;
    std::ranges::sort(candidates, [](const Candidate& a, const Candidate& b) {
        return std::tuple(a.first, b.second) < std::tuple(b.first, a.second);
    });
    const auto repeated = std::ranges::unique(candidates);
    candidates.erase(repeated.begin(), repeated.end());
    std::ranges::sort(m_parent_doubts);

    size_t functions = 0;
    size_t in_order = 0;
    for (size_t start = 0; start < candidates.size();) {
        const uint32_t module = module_of(candidates[start].first);
        size_t end = start;
        for (; end < candidates.size() && module_of(candidates[end].first) == module; ++end)
            functions += end == start || candidates[end - 1].first != candidates[end].first;
        const std::span<const Candidate> of_module = std::span(candidates).subspan(start, end - start);
        start = end;
        std::vector<Candidate> row = longest_row(of_module);
        in_order += row.size();
        if (module != none) // everything is in the body
            row.insert(row.begin(), { m_modules.modules()[module].body_source, m_modules.modules()[module].body_source });

        // Where several keep to the order it is open which of them it is.
        std::vector<Candidate> clear;
        for (size_t index = 0; index < row.size(); ++index) {
            const uint32_t least = index ? row[index - 1].second : 0;
            const uint32_t greatest = index + 1 < row.size() ? row[index + 1].second : none;
            auto has_another = [&](std::span<const Candidate> others) {
                return std::ranges::any_of(
                    std::ranges::equal_range(others, row[index].first, {}, &Candidate::first), [&](const Candidate& next) {
                        return next.second != row[index].second && next.second >= least && next.second <= greatest;
                    });
            };
            if (!has_another(of_module) && !has_another(m_parent_doubts))
                clear.push_back(row[index]);
        }
        for (size_t index = 0; index < clear.size(); ++index) {
            const auto [function, parent] = clear[index];
            if (function != parent)
                m_parents.emplace(function, parent);
            if (index + 1 == clear.size() || clear[index + 1].second != parent)
                continue;
            for (uint32_t between = function + 1; between < clear[index + 1].first; ++between) {
                if (module_of(between) == module)
                    m_parents.emplace(between, parent);
            }
        }
    }
    candidates.clear();
    m_parent_doubts.clear();
    constexpr size_t few = 20;
    if (const size_t others = functions - in_order; others > few && others > functions / 10) {
        m_warnings.push_back(std::format("{} of {} functions are not numbered like those around them; it is not said where "
                                         "functions are", others, functions));
        m_parents.clear();
    }
}

void Functions::name_by_surroundings()
{
    // Parents come first, so they have their names already.
    for (uint32_t source = 0; source < m_known.size(); ++source) {
        Name& known = m_known[source];
        if (known.source != NameSource::None)
            continue;
        uint32_t parent = parent_of(source);
        if (parent != none && m_known[parent].source != NameSource::Module && m_known[parent].source < NameSource::Number) {
            const Name& around = m_known[parent];
            // The nearest one with a name of its own, which is also what an unnamed parent is called after.
            bool is_unnamed = around.source == NameSource::Parent;
            std::string_view identifier = around.identifier;
            known = { NameSource::Parent, is_unnamed ? around.label : "inside " + around.label,
                std::string(is_unnamed ? identifier.substr(0, identifier.rfind("__f")) : identifier)
                    + std::format("__f{}", source) };
        } else {
            const uint32_t module = module_of(source);
            std::string where = kind_of(source).is_in_runtime_module() ? "runtime" : "";
            if (module != none) {
                const bool has_only_number = m_modules.modules()[module].file.starts_with('#');
                where = (has_only_number ? "m" : "") + identifier_from("", m_modules.base_name(module));
            }
            known = { NameSource::Number, "", std::format("js_{}{}f{}", where, where.empty() ? "" : "__", source) };
        }
    }
}

std::string Functions::suffix(const Unit& unit) const
{
    switch (unit.role) {
    case Role::Body:
    case Role::TableLookup:
        break;
    case Role::CallEntry:
        return "__entry";
    case Role::ConstructEntry:
        return "__new";
    case Role::AllocatingConstructEntry:
        return "__construct";
    case Role::CoroutineBody:
        return unit.kind.is_generator() ? "__generator" : "__async";
    case Role::ModuleStart:
        return "__start";
    case Role::SlowBody:
        return "__slow";
    case Role::ParameterGuard:
        return "__guard";
    case Role::TableEntry:
        return "__virtual";
    case Role::Other:
        return "__part";
    }
    return "";
}

// A call goes to the method of any class, so the class of the function that stands for all is left out.
std::string Functions::name_of_virtual_call(uint32_t source) const
{
    std::string_view name = m_known[source].label;
    if (m_known[source].source >= NameSource::Callback)
        return "js_vcall";
    std::string accessor;
    for (std::string_view prefix : { "get ", "set " }) {
        if (name.contains(prefix))
            accessor = std::string(prefix.substr(0, 3)) + "_";
    }
    size_t start = name.ends_with(']') ? name.find_last_of('[') : name.find_last_of(". ") + 1;
    return "js_vcall_" + accessor + word_of(name.substr(start == name.npos ? 0 : start));
}

void Functions::finish_names()
{
    choose_parents();
    name_by_surroundings();
    m_names.assign(m_units.size(), {});

    // Names repeat a lot. The number of the source function tells them apart in the same way for all its units.
    std::unordered_map<std::string, uint32_t> user_of_name;
    std::unordered_set<std::string> repeated;
    std::vector<std::string> names(m_units.size());
    for (uint32_t index = 0; index < m_units.size(); ++index) {
        const Unit& unit = m_units[index];
        if (unit.source == none || m_known[unit.source].identifier.empty())
            continue;
        names[index] = unit.role == Role::TableLookup ? name_of_virtual_call(unit.source) : m_known[unit.source].identifier;
        auto [user, is_new] = user_of_name.try_emplace(names[index], unit.source);
        if (!is_new && user->second != unit.source)
            repeated.insert(names[index]);
    }
    std::unordered_set<std::string> taken;
    taken.reserve(m_units.size());
    for (uint32_t index = 0; index < m_units.size(); ++index) {
        if (names[index].empty())
            continue;
        const Unit& unit = m_units[index];
        std::string name = std::move(names[index]);
        if (repeated.contains(name) || name == "js_vcall")
            name += std::format("__f{}", unit.source);
        name += suffix(unit);
        // Only a damaged image has equal FunctionIDs, but it can have them everywhere.
        for (uint32_t number = unit.function; !taken.insert(name).second; number = index)
            name += std::format("__f{}", number);
        m_names[index] = std::move(name);
    }
    find_entry_points();
}

void Functions::find_entry_points()
{
    m_entry_points.clear();
    std::vector<bool> is_known(m_units.size());
    for (const Module& module : m_modules.modules()) {
        if (!module.is_entry_point)
            continue;
        uint32_t unit = none;
        // Where a call of the function goes to, unless that is code that all modules share.
        if (module.body != none && module.body >= m_image.first_closure()) {
            if (std::optional<Closure> start = closure(module.body - m_image.first_closure()))
                unit = unit_at(start->code_start);
        }
        if (unit == none && module.body_source != none) {
            if (std::span<const uint32_t> units = units_of(module.body_source); !units.empty())
                unit = units.front();
        }
        if (unit != none && !is_known[unit]) {
            is_known[unit] = true;
            m_entry_points.push_back({ unit, module.path });
        }
    }
}

std::string Functions::label(uint32_t function) const
{
    uint32_t source = source_of(function);
    return source < m_known.size() ? m_known[source].label : "";
}

std::string Functions::mention(uint32_t function) const
{
    uint32_t source = source_of(function);
    if (std::string known = label(function); !known.empty())
        return m_known[source].source == NameSource::Parent ? std::format("function #{} {}", source, known) : known;
    uint32_t module = module_of(function);
    return std::format(
        "function #{}{}{}", source != none ? source : function, module != none ? " of " : "", m_modules.label(module));
}

NameSource Functions::source_of_name(uint32_t function) const
{
    uint32_t source = source_of(function);
    return source < m_known.size() ? m_known[source].source : NameSource::None;
}

} // namespace bunaot

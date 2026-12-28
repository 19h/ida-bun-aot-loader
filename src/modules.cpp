#include "modules.hpp"

#include "objects.hpp"
#include "packed_numbers.hpp"
#include "slots.hpp"

#include <algorithm>
#include <tuple>

namespace bunaot {

namespace {

constexpr uint32_t none24 = 0xffffff;

// The six lists of a row of `modules`; the one of the next row says where each ends.
enum List : unsigned { Requests, Exports, SyntheticExports };
constexpr uint64_t size_of_module = 40;
constexpr uint64_t offset_of_lists = 21;
constexpr uint32_t bits_of_target = 0xfffff; // of a row of `moduleRequests`

// Many rows can name one long text, so only this much of a name or a path is kept.
constexpr size_t longest_name = 200;
constexpr size_t longest_path = 1000;

std::string_view without_prefix(std::string_view text, std::string_view prefix)
{
    return text.starts_with(prefix) ? text.substr(prefix.size()) : text;
}

// The end of a path says more than its start.
std::string shortened_in_front(std::string_view path, size_t longest)
{
    if (path.size() <= longest)
        return std::string(path);
    std::string_view rest = path.substr(path.size() - longest);
    if (size_t slash = rest.find('/'); slash != rest.npos && slash < longest / 2)
        return "..." + std::string(rest.substr(slash));
    while (!rest.empty() && (static_cast<unsigned char>(rest.front()) & 0xc0) == 0x80)
        rest.remove_prefix(1);
    return "..." + std::string(rest);
}

// The part that tells one module from another: what is behind the directory that the program was built in, or behind
// the one with all packages.
std::string_view distinct_part(std::string_view path)
{
    constexpr std::string_view packages = "node_modules/";
    if (size_t start = path.rfind(packages); start != path.npos && start + packages.size() < path.size())
        return path.substr(start + packages.size());
    path = without_prefix(path, "/$bunfs/root/");
    // How the bundler writes the ways out of that directory, in the path itself and in the one for people.
    if (path.starts_with("/$bunfs/_.._/"))
        path = without_prefix(path, "/$bunfs/");
    for (std::string_view upwards : { "_.._/", "../" }) {
        while (path.starts_with(upwards))
            path.remove_prefix(upwards.size());
    }
    return path;
}

} // namespace

// ---- Reading -----------------------------------------------------------------

template<typename Step>
void Modules::attempt(std::string_view what, Step&& step)
{
    try {
        step();
    } catch (const FormatError& error) {
        m_warnings.push_back(std::format("cannot read the {}: {}", what, error.what()));
    }
}

Modules::Modules(const Image& image, const Builtins& builtins, const InstanceLayout& instance)
    : m_image(image)
    , m_builtins(builtins)
    , m_size_of_statics(instance.size_of_statics)
    , m_table(image.table("modules"))
{
    m_warnings = builtins.warnings();
    attempt("module table", [&] { read_modules(); });
    attempt("bodies of the modules", [&] { read_bodies(); });
    // What a program calls a variable comes first; an export can have another name.
    attempt("names of variables", [&] { read_named_variables(); });
    attempt("exports", [&] { read_exports(); });
    m_operation_data.emplace(image, instance, static_cast<uint32_t>(m_modules.size()));
    m_warnings.insert(m_warnings.end(), m_operation_data->warnings().begin(), m_operation_data->warnings().end());
    attempt("places of the variables", [&] { read_regions(); });
}

void Modules::read_modules()
{
    // The sum of what the rows name needs a limit of its own as well.
    uint64_t characters_left = m_image.bytes().size();
    auto text = [&](uint32_t id) {
        std::string result = m_image.string(id).value_or("");
        if (result.size() > characters_left)
            fail("the paths are larger than the image");
        characters_left -= result.size();
        return result;
    };

    const Table directories = m_image.table("moduleDirectories");
    std::map<uint32_t, std::string> paths_of_directories;
    auto directory_path = [&](uint32_t directory) {
        if (auto known = paths_of_directories.find(directory); known != paths_of_directories.end())
            return known->second;
        std::string path;
        uint32_t steps = 0;
        for (uint32_t next = directory; next != none24;) {
            if (++steps > 64)
                fail("directory {} has no end", directory);
            uint64_t row = m_image.element(directories, next, 6);
            path.insert(0, text(m_image.number24(row + 3)));
            next = m_image.number24(row);
        }
        path = shortened_in_front(path, longest_path);
        paths_of_directories.emplace(directory, path);
        return path;
    };

    constexpr uint32_t starts_in_compiled_code = 0xfffffe;
    constexpr uint16_t has_value = 1 << 9;
    // The last row only ends the lists of the one in front of it.
    for (uint32_t index = 0; index + 1 < m_table.count; ++index) {
        uint64_t row = m_image.element(m_table, index, size_of_module);
        uint32_t name = m_image.load<uint32_t>(row);
        uint32_t body = m_image.number24(row + 15);
        uint8_t kind = m_image.load<uint8_t>(row + 14) & 7;
        if (kind > static_cast<uint8_t>(ModuleKind::External))
            fail("module {} is of kind {}", index, kind);
        Module module { {}, static_cast<ModuleKind>(kind), m_image.load<uint16_t>(row + 12) };
        module.path = shortened_in_front(directory_path(m_image.number24(row + 4)) + text(name), longest_path);
        if (module.path.empty())
            module.path = std::format("#{}", index);
        if (body < starts_in_compiled_code)
            module.body = body;
        if (Slot value { m_image.load<uint32_t>(row + 8) };
            module.flags & has_value && !value.representation() && value.offset() < m_size_of_statics)
            module.value = value.offset();
        constexpr uint8_t wraps_other_module = 1 << 2;
        if (module.kind == ModuleKind::SourceText && m_image.load<uint8_t>(row + 39) & wraps_other_module) {
            // It has one request in front of others, for the CommonJS module.
            const uint32_t request = m_image.number24(row + offset_of_lists + 3 * Requests);
            const Table requests = m_image.table("moduleRequests");
            if (request < requests.count)
                module.wrapped = m_image.number24(m_image.element(requests, request, 3)) & bits_of_target;
        }
        m_modules.push_back(std::move(module));
    }

    const Table entry_points = m_image.table("entryPoints");
    for (uint32_t index = 0; index < entry_points.count; ++index) {
        uint32_t module = m_image.load<uint32_t>(m_image.element(entry_points, index, 4));
        if (module < m_modules.size())
            m_modules[module].is_entry_point = true;
    }
    read_titles();
}

void Modules::read_titles()
{
    // A module that is no file of its own is called "#12": code that the bundler has moved out of a file, or what the
    // importers of a CommonJS module see. If the image has the paths of the files, it says from which one it is.
    const Table files = m_image.table("moduleDisplayPaths");
    std::unordered_map<uint32_t, std::string> file_of_module;
    for (uint32_t index = 0; index < files.count; ++index) {
        const uint64_t row = m_image.element(files, index, 6);
        const uint32_t module = m_image.number24(row);
        if (module >= m_modules.size() || !m_modules[module].path.starts_with('#'))
            continue;
        if (std::string file = m_image.string(m_image.number24(row + 3)).value_or(""); !file.empty())
            file_of_module.emplace(module, shortened_in_front(distinct_part(file), longest_path));
    }
    std::unordered_map<std::string_view, uint32_t> uses;
    for (uint32_t index = 0; index < m_modules.size(); ++index) {
        Module& module = m_modules[index];
        if (auto file = file_of_module.find(index); file != file_of_module.end()) {
            module.file = std::move(file->second);
            module.title = std::format("{} ({})", module.file, module.path);
        } else
            module.title = module.file = distinct_part(module.path);
        ++uses[module.title];
    }
    // Two versions of a package have the same files.
    std::vector<uint32_t> repeated;
    for (uint32_t index = 0; index < m_modules.size(); ++index) {
        if (uses[m_modules[index].title] > 1)
            repeated.push_back(index);
    }
    for (uint32_t index : repeated)
        m_modules[index].title = without_prefix(m_modules[index].path, "/$bunfs/root/");
}

void Modules::read_bodies()
{
    // The steps that start a module (table moduleStartSteps) name bodies as well, but not always its own: a module that
    // was merged into another one starts that one.
    for (Module& module : m_modules) {
        if (module.body != none)
            module.body_source = m_image.source_of(module.body);
    }

    // Each module with code has one function that is marked as the code of a module, also if that does nothing and has
    // no unit. Both ascend, which makes the function around all others of the module known.
    const uint32_t source_count = m_image.first_closure();
    m_image.element(m_image.table("functionRecordNumbers"), source_count ? source_count - 1 : 0, 1);
    std::array<std::vector<uint32_t>, max_workers> parts;
    parallel_for(source_count, [&](size_t first, size_t last, unsigned worker) {
        for (size_t source = first; source < last; ++source) {
            const FunctionRecord record = m_image.record_of(static_cast<uint32_t>(source));
            if (record.trace.is_module_code() || record.kind.is_commonjs_module())
                parts[worker].push_back(static_cast<uint32_t>(source));
        }
    });
    std::vector<uint32_t> functions;
    for (const std::vector<uint32_t>& part : parts)
        functions.insert(functions.end(), part.begin(), part.end());

    std::vector<Body> bodies;
    for (uint32_t index = 0; index < m_modules.size(); ++index) {
        const Module& module = m_modules[index];
        if (module.is_library_file() && !bodies.empty())
            bodies.back().library_follows = true;
        if (!module.has_code())
            continue;
        if (bodies.size() == functions.size())
            fail("there are only {} functions that are modules", functions.size());
        uint32_t source = functions[bodies.size()];
        if (module.body_source != none && module.body_source != source)
            fail("module {} has function {} as its body, not {}", index, module.body_source, source);
        // What only stands for the file in front has a function of its own, but all behind it are those of the file.
        const bool is_of_file_in_front = index
            && (module.wrapped == index - 1 || (module.title != module.file && module.file == m_modules[index - 1].file));
        bodies.push_back({ source, index, is_of_file_in_front ? index - 1 : index, false });
    }
    if (bodies.size() != functions.size())
        fail("{} functions are modules, but {} modules have code", functions.size(), bodies.size());
    m_bodies = std::move(bodies);
    for (const Body& body : m_bodies)
        m_modules[body.module].body_source = body.source;
}

uint32_t Modules::module_of(uint32_t source) const
{
    auto next = std::ranges::upper_bound(m_bodies, source, {}, &Body::source);
    if (next != m_bodies.begin()) {
        const Body& body = *std::prev(next);
        if (body.source == source)
            return body.module;
        if (!body.library_follows)
            return body.owner;
    }
    auto stated = m_stated_owners.find(source);
    return stated != m_stated_owners.end() ? stated->second : none;
}

// runtime/AOTOperationData.h: forEachNamedVariable
void Modules::read_named_variables()
{
    const Table table = m_image.table("namedVariables");
    if (!table.count)
        return;
    m_image.element(table, table.count - 1, 1);
    std::vector<uint8_t> bytes = unpack_varints(m_image.bytes().subspan(table.offset, table.count));
    VarintReader reader(bytes);
    const uint32_t first_closure = m_image.first_closure();
    const uint32_t end_of_closures = m_image.end_of_closures();
    uint32_t module = 0;
    uint32_t representation = 0;
    int64_t last_function = 0;
    int64_t last_place = 0;
    int64_t end_of_run = 0;
    uint64_t closures_left = end_of_closures - first_closure;
    while (!reader.at_end()) {
        module += reader.read();
        if (module >= m_modules.size())
            fail("variables of module {} of {}", module, m_modules.size());
        uint32_t name = 0;
        std::string text_of_name;
        for (uint32_t left = reader.read(); left; --left) {
            if (const uint32_t step = reader.read(); step || text_of_name.empty())
                text_of_name = printable(m_image.string(name += step).value_or(""), longest_name);
            uint32_t place = reader.read();
            if (place & 1)
                representation = reader.read();
            if (!size_of_slot(static_cast<uint8_t>(representation)))
                fail("a variable has representation {}", representation);
            bool is_function = representation == slot::DeferredClosure;
            int64_t& last = is_function ? last_function : last_place;
            last += zigzag(place >> 1);
            std::string text = text_of_name;
            if (is_function) {
                if (last < first_closure || last >= end_of_closures)
                    fail("variable {} is function {}", text, last);
                m_named_functions.emplace_back(static_cast<uint32_t>(last), std::move(text));
            } else {
                if (last < 0 || last * 4 + size_of_slot(static_cast<uint8_t>(representation)) > m_size_of_statics)
                    fail("variable {} is at {}", text, last * 4);
                set_variable(
                    static_cast<uint32_t>(last * 4), { std::move(text), module, static_cast<uint8_t>(representation) });
            }
        }
        for (uint32_t left = reader.read(); left; --left) {
            int64_t first = end_of_run + reader.read_signed();
            uint32_t count = reader.read();
            end_of_run = first + count;
            if (first < 0 || end_of_run > end_of_closures - first_closure || count > closures_left)
                fail("closures {} to {} of module {}", first, end_of_run, module);
            closures_left -= count;
            for (int64_t closure = first; closure < end_of_run; ++closure)
                m_stated_owners.try_emplace(m_image.source_of(first_closure + static_cast<uint32_t>(closure)), module);
        }
    }
}

void Modules::read_exports()
{
    enum Kind : unsigned { Variable, Namespace, Indirect, Field };
    const Table exports = m_image.table("moduleExports");
    const Table synthetic_exports = m_image.table("syntheticExports");
    const Table indirect_exports = m_image.table("indirectExports");
    const uint32_t first_closure = m_image.first_closure();
    const uint32_t end_of_closures = m_image.end_of_closures();

    auto add_variable = [&](ModuleExport& result, Slot slot) {
        if (!size_of_slot(slot.representation()))
            fail("export {} has representation {}", result.name, slot.representation());
        result.representation = slot.representation();
        if (slot.is_function()) {
            if (slot.offset() < first_closure || slot.offset() >= end_of_closures)
                fail("export {} is function {}", result.name, slot.offset());
            result.function = slot.offset();
        } else {
            if (uint64_t { slot.offset() } + size_of_slot(slot.representation()) > m_size_of_statics)
                fail("export {} is at {}", result.name, slot.offset());
            result.slot = slot.offset();
            set_variable(result.slot, { result.name, result.module, result.representation });
        }
    };
    auto for_each_row = [&](const Table& table, List list, auto&& step) {
        uint32_t next = 0;
        for (uint32_t index = 0; index < m_modules.size(); ++index) {
            uint32_t first = m_image.number24(m_image.element(m_table, index, size_of_module) + offset_of_lists + 3 * list);
            uint32_t end
                = m_image.number24(m_image.element(m_table, index + 1, size_of_module) + offset_of_lists + 3 * list);
            if (first < next || end < first || end > table.count)
                fail("the exports of module {} are from {} to {}", index, first, end);
            for (next = first; next < end; ++next)
                step(index, m_image.element(table, next, 8));
        }
    };
    auto name_of = [&](uint32_t word) {
        uint32_t id = word & none24;
        const bool is_key = id && id < m_image.header().end_of_identifiers;
        return printable(is_key ? m_image.key(id) : m_image.string(id).value_or(""), longest_name);
    };

    for_each_row(exports, Exports, [&](uint32_t module, uint64_t row) {
        uint32_t word = m_image.load<uint32_t>(row);
        uint32_t place = m_image.load<uint32_t>(row + 4);
        ModuleExport result { module, name_of(word) };
        result.at = row;
        switch (word >> 24 & 7) {
        case Variable:
            add_variable(result, { place });
            break;
        case Namespace:
            result.target = place;
            break;
        case Indirect:
            result.target = m_image.load<uint32_t>(m_image.element(indirect_exports, place, 8));
            break;
        case Field:
            break;
        default:
            return; // for the runtime only
        }
        m_exports.push_back(std::move(result));
    });
    for_each_row(synthetic_exports, SyntheticExports, [&](uint32_t module, uint64_t row) {
        const uint32_t word = m_image.load<uint32_t>(row);
        ModuleExport result { module, name_of(word) };
        result.is_synthetic = true;
        result.at = row;
        if (word >> 25 & 1)
            add_variable(result, { m_image.load<uint32_t>(row + 4) });
        m_exports.push_back(std::move(result));
    });
    for (uint32_t index = 0; index < m_modules.size(); ++index) {
        const Module& module = m_modules[index];
        bool has_namespace = module.kind == ModuleKind::SourceText || module.kind == ModuleKind::Data;
        if (module.value != none)
            set_variable(module.value,
                { std::format("{} of {}", has_namespace ? "namespace" : "exports", module.title), index, slot::JSValue });
    }
}

// ---- Regions of the statics (image/AOTStaticsLayout.cpp) ---------------------

namespace {

// The parts of the static data, from what the tables say about single places in them.
class RegionCollector {
public:
    explicit RegionCollector(uint32_t size)
        : m_size(size)
        , m_first_known(size)
    {
    }

    void add(uint64_t start, uint64_t end, uint32_t element, std::string_view what)
    {
        if (start >= end)
            return;
        if (end > m_size)
            fail("{} from 0x{:x} to 0x{:x}", what, start, end);
        m_regions.push_back({ static_cast<uint32_t>(start), static_cast<uint32_t>(end), element, what });
    }
    // Each region ends where the next one starts that is known, so what is behind it is the limit of the one in front.
    void known_from(uint32_t offset) { m_first_known = std::min(m_first_known, offset); }
    uint32_t first_known() const { return m_first_known; }

    std::vector<StaticRegion> united()
    {
        std::ranges::sort(m_regions, {}, &StaticRegion::start);
        std::vector<StaticRegion> result;
        for (const StaticRegion& region : m_regions) {
            if (!result.empty() && result.back().end > region.start)
                fail("{} and {} overlap at 0x{:x}", result.back().what, region.what, region.start);
            if (!result.empty() && result.back().end == region.start && result.back().what == region.what
                && result.back().element == region.element)
                result.back().end = region.end;
            else
                result.push_back(region);
        }
        return result;
    }

private:
    uint32_t m_size;
    uint32_t m_first_known;
    std::vector<StaticRegion> m_regions;
};

// The places from the first to the end of the last of several.
struct Extent {
    uint32_t start;
    uint32_t end { 0 };

    void add(uint32_t place, uint32_t size)
    {
        start = std::min(start, place);
        end = std::max(end, place + size);
    }
};

// What variables start with; "" for a value that is none of theirs.
std::string_view name_of_initial_value(uint64_t value)
{
    switch (value) {
    case 10:
        return "variable";
    case uint64_t { 0x4000 } << 48:
    case uint64_t { 0x4002 } << 48:
        return "integer variable";
    case uint64_t { 0x7ffa } << 48:
    case uint64_t { 0x7ffc } << 48:
        return "number variable";
    default:
        return {};
    }
}

} // namespace

std::vector<std::pair<uint32_t, uint32_t>> Modules::pairs_of(std::string_view name) const
{
    std::vector<std::pair<uint32_t, uint32_t>> rows;
    const Table table = m_image.table(name);
    for (uint32_t index = 0; index < table.count; ++index) {
        const uint64_t row = m_image.element(table, index, 8);
        rows.emplace_back(m_image.load<uint32_t>(row), m_image.load<uint32_t>(row + 4));
    }
    return rows;
}

void Modules::read_regions()
{
    const uint32_t size = m_size_of_statics;
    RegionCollector regions(size);
    for (auto [offset, bytes] : pairs_of("variablesWithViewMirror")) {
        regions.add(offset, uint64_t { offset } + bytes, 32, "variable that holds a typed array");
        regions.known_from(offset);
    }
    for (auto [offset, function] : pairs_of("functionVariables")) {
        regions.add(offset, uint64_t { offset } + 8, 8, "variable that holds a function");
        regions.known_from(offset);
    }
    // One of these spans per kind of place, always in this order. Formats 7 and 8 have no last arrays.
    const auto cleared = pairs_of("staticsClearedEachCollection");
    static constexpr std::pair<uint32_t, std::string_view> kinds[] {
        { 8, "last array that a site made" }, { 136, "cache of property reads" }, { 8, "environment for the next call" },
    };
    for (size_t index = 0; index < cleared.size() && cleared.size() <= std::size(kinds); ++index) {
        auto [element, what] = kinds[std::size(kinds) - cleared.size() + index];
        regions.add(cleared[index].first, uint64_t { cleared[index].first } + cleared[index].second, element, what);
        regions.known_from(cleared[index].first);
    }

    // The value of a CommonJS module can be a variable of the program instead, in front of all of these.
    Extent values { size };
    for (const Module& module : m_modules) {
        if (module.value != none && module.kind != ModuleKind::CommonJs)
            values.add(module.value, 8);
    }
    for (const Module& module : m_modules) {
        if (module.value != none && module.value >= values.start)
            values.add(module.value, 8);
    }
    regions.add(values.start, values.end, 8, "exports of a module");
    regions.known_from(values.start);

    Extent literals { size };
    for (const auto& [offset, request] : m_operation_data->literal_cells())
        literals.add(offset, 8);
    regions.add(literals.start, literals.end, 8, "literal");
    regions.known_from(literals.start);

    // Guards are bits; the first table numbers them, with flags at both ends of the word.
    Extent guards { size };
    Extent counts { size };
    for (auto [guard, count] : pairs_of("classGuardCounts")) {
        guards.add((guard & 0x7ffffffe) / 8, 1);
        counts.add(count, 4);
    }
    // Some of the first guards can have no count, but nothing else is between them and the exports of modules.
    if (guards.end && values.end && values.end <= guards.start)
        guards.start = values.end;
    regions.add(guards.start, guards.end, 1, "guard of a class member");
    regions.known_from(guards.start);
    regions.add(counts.start, counts.end, 4, "count of changed class members");

    // Variables, by what they start with. Those that start with zero are not listed.
    const Table runs = m_image.table("staticsRuns");
    uint64_t end_of_variables = counts.end;
    for (uint32_t index = 0; index < runs.count; ++index) {
        const uint64_t row = m_image.element(runs, index, 16);
        const uint64_t start = uint64_t { m_image.load<uint32_t>(row) } * 8;
        const uint64_t end = start + uint64_t { m_image.load<uint32_t>(row + 4) } * 8;
        const std::string_view what = name_of_initial_value(m_image.load<uint64_t>(row + 8));
        if (what.empty() || start >= std::min(regions.first_known(), counts.start))
            continue; // the initial value of something else
        regions.add(start, end, 8, what);
        end_of_variables = std::max(end_of_variables, end);
    }
    regions.add(round_up(end_of_variables, 8), regions.first_known(), 1, "variable");
    m_regions = regions.united();
}
// ---- Texts -------------------------------------------------------------------

std::string Modules::label(uint32_t module) const
{
    constexpr size_t longest = 100;
    return module < m_modules.size() ? printable(shortened_in_front(m_modules[module].title, longest)) : "";
}

std::string Modules::base_name(uint32_t module) const
{
    if (module >= m_modules.size())
        return {};
    std::string_view path = m_modules[module].file;
    auto take_last = [&] {
        size_t start = path.find_last_of("/:#") + 1;
        std::string_view last = path.substr(start);
        path = path.substr(0, start ? start - 1 : 0);
        size_t dot = last.find('.');
        return last.substr(0, dot ? dot : last.size());
    };
    std::string_view name = take_last();
    // There are many index.js, and those of packages are in directories that say how they were built.
    static constexpr std::array<std::string_view, 12> common { "index", "dist", "dist-cjs", "dist-es", "lib", "src", "cjs", "esm",
        "build", "es", "umd", "submodules" };
    std::string_view better = name;
    if (name == "index") {
        while (!path.empty() && std::ranges::contains(common, better))
            better = take_last();
    }
    return printable(better.empty() || std::ranges::contains(common, better) ? name : better, 80);
}

std::string Modules::describe(uint32_t index) const
{
    if (index >= m_modules.size())
        return {};
    const Module& module = m_modules[index];
    std::string result;
    if (module.is_entry_point)
        result += "entry point of the program\n";
    if (module.kind == ModuleKind::CommonJs)
        result += "CommonJS module\n";
    if (module.wrapped != none)
        result += std::format("what import gets of the CommonJS module {}\n", label(module.wrapped));
    auto list = [&](std::string_view what, uint32_t count, auto&& text_of) {
        constexpr size_t longest = 300;
        if (!count)
            return;
        std::string line = std::format("{} ", what);
        for (uint32_t number = 0; number < count; ++number) {
            if (line.size() > longest) {
                line += std::format(" and {} more", count - number);
                break;
            }
            (line += number ? ", " : "") += text_of(number);
        }
        (result += line) += '\n';
    };
    try {
        const Table requests = m_image.table("moduleRequests");
        uint32_t first = m_image.number24(m_image.element(m_table, index, size_of_module) + offset_of_lists + 3 * Requests);
        uint32_t end
            = m_image.number24(m_image.element(m_table, index + 1, size_of_module) + offset_of_lists + 3 * Requests);
        first += module.wrapped != none;
        list("imports", end > first ? end - first : 0, [&](uint32_t number) {
            return label(m_image.number24(m_image.element(requests, uint64_t { first } + number, 3)) & bits_of_target);
        });
    } catch (const FormatError&) {
    }
    auto exports = std::ranges::equal_range(m_exports, std::tuple(module.kind == ModuleKind::CommonJs, index), {},
        [](const ModuleExport& item) { return std::tuple(item.is_synthetic, item.module); });
    list("exports", static_cast<uint32_t>(exports.size()), [&](uint32_t number) { return printable(exports[number].name, 80); });
    if (!result.empty())
        result.pop_back();
    return result;
}

std::optional<StaticVariable> Modules::variable(uint32_t offset) const
{
    auto found = m_variables.find(offset);
    return found != m_variables.end() ? std::optional(found->second) : std::nullopt;
}

std::string Modules::describe_static(uint32_t offset, const Objects& objects) const
{
    if (auto found = m_variables.find(offset); found != m_variables.end()) {
        const StaticVariable& variable = found->second;
        std::string name = printable(variable.name, 160);
        bool has_path
            = variable.module == none || (variable.module < m_modules.size() && m_modules[variable.module].value == offset);
        return has_path ? name : std::format("{} of {}", name, label(variable.module));
    }
    const auto& literals = m_operation_data->literal_cells();
    if (auto literal = literals.find(offset); literal != literals.end())
        return request(literal->second, objects);
    auto next = std::ranges::upper_bound(m_regions, offset, {}, &StaticRegion::start);
    if (next == m_regions.begin() || offset >= std::prev(next)->end)
        return {};
    return std::string(std::prev(next)->what);
}

std::string Modules::global_binding(uint32_t index) const
{
    uint32_t word = m_image.load<uint32_t>(m_image.element(m_image.table("globalBindings"), index, 4));
    return printable(m_image.key(word & 0xfffffff));
}

void Modules::annotate(Annotations& notes) const
{
    auto comment_rows = [&](std::string_view name, size_t size, auto&& text_of) {
        const Table table = m_image.table(name);
        for (uint32_t row = 0; row < table.count; ++row) {
            uint64_t place = m_image.element(table, row, size);
            if (std::string text = text_of(row, place); !text.empty())
                notes.comment(place, Topic::Data, std::move(text));
        }
    };
    static constexpr std::array<std::string_view, 6> kinds { "", "CommonJS, ", "data, ", "of the runtime, ",
        "in the engine, ", "not in the program, " };
    for (uint32_t index = 0; index < m_modules.size(); ++index) {
        const Module& module = m_modules[index];
        notes.comment(m_image.element(m_table, index, size_of_module), Topic::Data,
            std::format("module #{}, {}{}{}", index, kinds[static_cast<unsigned>(module.kind)],
                module.is_entry_point ? "entry point, " : "", label(index)));
    }
    for (const ModuleExport& next : m_exports)
        notes.comment(next.at, Topic::Data, std::format("export {} of {}", printable(next.name, 160), label(next.module)));
    auto module_of_row = [&](uint32_t, uint64_t place) { return label(m_image.load<uint32_t>(place)); };
    for (uint32_t index = 0; index < m_modules.size(); ++index)
        notes.names.push_back({ m_image.element(m_table, index, size_of_module), std::format("module_{}", index) });
    comment_rows("entryPoints", 4, module_of_row);
    comment_rows("moduleStarts", 4,
        [&](uint32_t row, uint64_t place) { return m_image.load<uint32_t>(place) ? "start of " + label(row) : ""; });
    comment_rows("globalBindings", 4, [&](uint32_t row, uint64_t) { return global_binding(row); });
    comment_rows("builtinCells", 4, [&](uint32_t row, uint64_t) { return m_builtins.cell(row); });
    {
        const Table files = m_image.table("moduleDisplayPaths");
        for (uint32_t row = 0; row < files.count; ++row) {
            const uint64_t place = m_image.element(files, row, 6);
            const uint32_t module = m_image.number24(place);
            const uint32_t path = m_image.number24(place + 3);
            std::string text;
            try {
                text = m_image.string(path).value_or("");
            } catch (const FormatError&) {
            }
            notes.comment(place, Topic::Data,
                std::format("display path of module {} ({}): {}", module, label(module), printable(text, 160)));
            notes.names.push_back({ place, std::format("modulepath_{}", row) });
        }
    }
    {
        const Table directories = m_image.table("moduleDirectories");
        for (uint32_t row = 0; row < directories.count; ++row) {
            const uint64_t place = m_image.element(directories, row, 6);
            const uint32_t parent = m_image.number24(place);
            const uint32_t name = m_image.number24(place + 3);
            std::string text;
            try {
                text = m_image.string(name).value_or("");
            } catch (const FormatError&) {
            }
            notes.comment(place, Topic::Data,
                std::format("module directory {}: parent {}, name {}", row, parent == none24 ? "none" : std::to_string(parent),
                    printable(text, 120)));
            notes.names.push_back({ place, std::format("moduledir_{}", row) });
        }
    }
    {
        const Table requests = m_image.table("moduleRequests");
        const uint32_t target_mask = (1u << 20) - 1;
        for (uint32_t row = 0; row < requests.count; ++row) {
            const uint64_t place = m_image.element(requests, row, 3);
            const uint32_t word = m_image.number24(place);
            const uint32_t target = word & target_mask;
            std::string flags;
            for (auto [bit, name] : { std::pair { 20u, "hoisted" }, { 21u, "deferred" }, { 22u, "dynamic star export" }, { 23u, "require" } }) {
                if (word >> bit & 1)
                    (flags += flags.empty() ? "" : ", ") += name;
            }
            notes.comment(place, Topic::Data,
                std::format("module request {}: {}, import module {}{}{}", row, label(row),
                    target < m_modules.size() ? label(target) : std::format("0x{:x}", target), flags.empty() ? "" : ", flags ",
                    flags));
            if (target < m_modules.size())
                notes.references.push_back({ place, m_image.element(m_table, target, size_of_module), ReferenceKind::Data });
        }
    }
    m_operation_data->annotate(notes);
}

} // namespace bunaot

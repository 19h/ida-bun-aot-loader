#include "analysis.hpp"

#include "builtins.hpp"
#include "code_parts.hpp"
#include "constants.hpp"
#include "engine_instance.hpp"
#include "functions.hpp"
#include "instance.hpp"
#include "modules.hpp"
#include "numbers.hpp"
#include "objects.hpp"
#include "parameters.hpp"
#include "references.hpp"
#include "regexps.hpp"
#include "runtime_maps.hpp"
#include "section_notes.hpp"
#include "shared_code.hpp"
#include "side_tables.hpp"
#include "types.hpp"

#include <algorithm>
#include <chrono>
#include <iterator>
#include <limits>

namespace bunaot {

Analysis::Analysis(const Image& image, const std::function<void(std::string_view)>& progress, uint32_t topics,
    bool separates_handlers)
{
    auto last = std::chrono::steady_clock::now();
    auto step = [&](std::string_view name) {
        auto now = std::chrono::steady_clock::now();
        if (!steps.empty())
            steps.back().seconds = std::chrono::duration<double>(now - last).count();
        last = now;
        if (name.empty())
            return;
        steps.push_back({ name, 0 });
        if (progress)
            progress(name);
    };
    auto warn = [&](const std::vector<std::string>& more) { warnings.insert(warnings.end(), more.begin(), more.end()); };
    // Constructors keep what they cannot read to themselves, as warnings. This is for the rest.
    auto attempt = [&](std::string_view what, auto&& work) {
        try {
            work();
        } catch (const FormatError& error) {
            warnings.push_back(std::format("cannot read the {}: {}", what, error.what()));
        }
    };

    step("Reading modules and objects");
    const EngineInstance engine_instance(image);
    InstanceLayout instance(image, engine_instance);
    const Builtins builtins(image);
    Modules modules(image, builtins, instance);
    const Objects objects(image, instance, modules);
    for (const auto& [offset, variable] : objects.static_variables())
        modules.set_variable(offset, variable);
    step("Reading functions");
    Functions functions(image, builtins, modules, objects);
    const RegExps regexps(image);
    const Constants constants(image);
    const Numbers numbers(image, instance, builtins, modules, objects, functions, regexps);
    step("Reading shared code");
    const SharedCode shared(image, instance, numbers);
    step("Looking for names in the code");
    References references(image, instance, shared, numbers, objects, constants, &regexps);
    attempt("names in the code", [&] { references.collect_names(functions, modules); });
    functions.finish_names();
    step("Reading tables of the runtime");
    const SideTables side_tables(image, modules, functions, builtins, shared);
    const RuntimeMaps runtime_maps(image, instance, functions, objects);
    const Types c_types(image, engine_instance, instance, shared, numbers, constants);

    step("Describing functions");
    attempt("functions", [&] { functions.add_code(code, shared); });
    for (CodeItem& item : code) {
        for (std::string more : { side_tables.describe(item.index), runtime_maps.describe(item.index),
                 functions.numbers_of(item.index) }) {
            if (!more.empty())
                (item.comment += item.comment.empty() ? "" : "\n") += more;
        }
    }
    attempt("prototypes", [&] {
        for (uint32_t number = 0; number < functions.closure_count(); ++number) {
            std::optional<Closure> closure = functions.closure(number);
            if (!closure)
                continue;
            auto item = std::ranges::lower_bound(code, closure->code_start, {}, &CodeItem::code_start);
            if (item != code.end() && item->code_start == closure->code_start && item->prototype.empty()
                && item->kind == ItemKind::Function && item->index < functions.units().size())
                item->prototype = c_types.prototype(*closure, functions.units()[item->index].role);
        }
    });
    attempt("stubs", [&] { shared.add_code(code); });
    attempt("regular expressions", [&] { regexps.add_code(code); });
    attempt("native calls", [&] { constants.add_code(code); });
    finish_code(image);

    step("Collecting comments");
    attempt("modules", [&] { modules.annotate(notes); });
    attempt("objects", [&] { objects.annotate(notes); });
    attempt("functions", [&] { functions.annotate(notes); });
    attempt("stubs", [&] { shared.annotate(notes); });
    attempt("regular expressions", [&] { regexps.annotate(notes); });
    attempt("constants", [&] { constants.annotate(notes); });
    attempt("side tables", [&] { side_tables.annotate(notes); });
    attempt("tables of the runtime", [&] { runtime_maps.annotate(notes); });
    attempt("types", [&] { c_types.annotate(notes); });
    attempt("types in functions", [&] { c_types.annotate_function_code(notes, code); });
    attempt("section tables", [&] { SectionNotes(image, instance, objects).annotate(notes); });
    step("Following calls and branches");
    attempt("branches of the code", [&] {
        const CodeParts flow(image, separates_handlers);
        flow.complete(code, notes);
        tails = flow.tails();
        exits = flow.exits();
        numbers_in_code = flow.numbers();
        hidden_code = flow.unreached();
    });
    CompletedPrototypes prototypes;
    attempt("prototypes of bodies", [&] { prototypes = complete_prototypes(code, image, functions, shared); });
    complete_prototypes(image, code);
    std::ranges::copy(targets_in_regexps(image, code), std::back_inserter(hidden_code));
    step("Collecting references from the code");
    attempt("code", [&] { references.annotate(functions, modules, notes); });
    step("Choosing comments for the pseudocode");
    std::erase_if(notes.comments, [&](const Comment& comment) { return !(topics >> static_cast<unsigned>(comment.topic) & 1); });
    attempt("comments of calls", [&] { pseudocode = comments_for_pseudocode(image, code, tails, exits, notes.comments, notes.lines); });
    attempt("arguments on the stack", [&] { stack_arrays = arrays_for_pseudocode(code, tails, references.stack_arrays()); });
    step("Sorting");
    notes.finish();

    for (const Functions::EntryPoint& entry : functions.entry_points())
        entry_points.push_back({ functions.units()[entry.unit].code_start, entry.module });
    // The main module is usually laid out first; keep a deterministic order and open at the lowest entry.
    std::ranges::sort(entry_points, {}, &EntryPoint::code_start);
    declarations = c_types.declarations();
    std::ranges::move(Objects::declarations(), std::back_inserter(declarations));
    std::ranges::move(prototypes.declarations, std::back_inserter(declarations));
    enums = c_types.enums();
    enums.push_back(Types::enum_of_shapes(objects));
    enums.push_back(references.enum_of_native_functions()); // prototypes use it, so also without a function
    types = objects.types();
    warn(image.warnings());
    warn(engine_instance.warnings());
    warn(instance.warnings());
    warn(modules.warnings());
    warn(objects.warnings());
    warn(functions.warnings());
    warn(regexps.warnings());
    warn(constants.warnings());
    warn(shared.warnings());
    warn(references.warnings());
    warn(side_tables.warnings());
    warn(runtime_maps.warnings());
    warn(c_types.warnings());
    warn(prototypes.warnings);
    step({});
}

void Analysis::finish_code(const Image& image)
{
    const Header& header = image.header();
    std::erase_if(code, [&](const CodeItem& item) { return item.code_start >= header.executable_size; });
    // Several regular expressions can share code; the first is as good as any.
    std::ranges::stable_sort(code, {}, &CodeItem::code_start);
    auto repeated = std::ranges::unique(code, {}, &CodeItem::code_start);
    code.erase(repeated.begin(), repeated.end());

    for (size_t index = 0; index < code.size(); ++index) {
        CodeItem& item = code[index];
        uint32_t next = index + 1 < code.size() ? code[index + 1].code_start : std::numeric_limits<uint32_t>::max();
        if (item.kind == ItemKind::RegExp && !item.code_end)
            item.code_end = static_cast<uint32_t>(std::min<uint64_t>(next, header.executable_size));
        else if (item.code_end)
            item.code_end = std::min(item.code_end, next);
    }
}

uint32_t Analysis::end_of(const Image& image, size_t index) const
{
    const CodeItem& item = code[index];
    if (item.code_end)
        return item.code_end;
    uint32_t end = index + 1 < code.size() ? code[index + 1].code_start : image.header().executable_size;
    const uint32_t step = image.is_x86() ? 1 : 4;
    auto is_zero = [&](uint32_t at) {
        return std::ranges::all_of(image.code().subspan(at, step), [](uint8_t byte) { return !byte; });
    };
    while (end > item.code_start + step && is_zero(end - step))
        end -= step;
    return end;
}

} // namespace bunaot

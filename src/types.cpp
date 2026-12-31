#include "types.hpp"

#include "abi.hpp"
#include "arm64.hpp"
#include "shared_code_walk.hpp"
#include "x86.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <unordered_set>
#include <utility>

namespace bunaot {

namespace {

using generated::EngineLayout;

constexpr std::string_view name_of_keys = "AOTKey";
constexpr std::string_view name_of_entries = "AOTRuntimeOffset";

std::string header_types(const Image& image)
{
    const Header& header = image.header();
    std::string sections;
    for (std::string_view name : section_names)
        sections += std::format("  AOTRange {};\n", name);
    std::string result = std::format(R"(
struct AOTRange {{ unsigned int offset; unsigned int size; }};
struct AOTStringHeaderV9 {{ unsigned int hashAndFlags; unsigned int refCount; const void *characters; unsigned int length; unsigned int unused; }};
struct AOTRecordedOptions {{
  unsigned __int64 targetFeatures;
  bool validates;
  bool omitsFunctionSource;
  unsigned char architecture;
  unsigned char referenceWidth;
  unsigned char admittedCode;
  unsigned char imageForm;
  bool verifiesFastPathAnswers;
  unsigned char reserved;
}};
enum AOTReferenceWidth : unsigned char {{ AOTReferenceWidthNarrow = 0, AOTReferenceWidthWide = 1 }};
enum AOTImageForm : unsigned char {{ AOTImageFormAbsolute = 0, AOTImageFormPositionIndependent = 1 }};
enum AOTImageFlag : unsigned int {{
  AOTImageIsObfuscated = 1, AOTImageAdmitsUnknownJavaScript = 2, AOTImageLoadsModulesByName = 4,
  AOTImageAllowsLibrarySource = 8, AOTImageShowsWaysBetweenModuleObjects = 16, AOTImageLoadsCodeOutsideImage = 32,
  AOTImageIsBuiltWithLibrary = 64, AOTImageShowsEntriesOfRequireCache = 128, AOTImageRunsEntryPointsAgain = 256,
  AOTImageLetsGlobalObjectGo = 512, AOTImageSetsMainModulePath = 1024, AOTImageHasReloadableModules = 2048,
  AOTImageRefusesOriginalsBesideMocks = 4096, AOTImageRecordsOrder = 8192, AOTImageTakesNamesFromTables = 16384
}};
struct AOTSections {{
{}}};
struct AOTImageHeader {{
  char magic[8];
  unsigned __int64 stamp;
  unsigned char identity[16];
  unsigned __int64 size;
  unsigned __int64 codeOffset;
  unsigned __int64 codeSize;
  unsigned __int64 address;
  unsigned __int64 executableSize;
  unsigned int formatVersion;
  unsigned int sizeOfCodeOfStart;
  AOTRecordedOptions options;
  double sizeClassProgression;
  unsigned int markedBlockCageShift;
  unsigned int reserved;
  AOTSections sections;
  unsigned int functionCount;
  unsigned int maxRegExpOutputSize;
  unsigned int functionsEnd;
  unsigned int codeGranuleShift;
  unsigned int sharedCodeSize;
  AOTRange webAssemblyCode;
  AOTRange ffiCode;
  unsigned int regExpCodeOffset;
  AOTRange constants;
  unsigned int flags;
  unsigned int entriesUsed[{}];
  unsigned int singleReturnSites[20];
  unsigned int numberOfStubsFoundByKey;
  unsigned int lastShape;
  unsigned int endOfClosureNumbers;
  unsigned int endOfIdentifiers;
  unsigned int endOfStringHeaders;
  unsigned int numberOfStringWords;
  unsigned int numberOfCodedTexts;
  unsigned int numberOfPlacedConstants;
{}}};
)", sections, header.entries_used_words, image.has_older_format7_tables() ? "  unsigned __int64 fingerprintOfLayouts;\n" : "");
    if (header.format_version >= 10) {
        for (const auto& [from, to] : { std::pair<std::string_view, std::string_view> { "unsigned __int64 address;", "unsigned __int64 unused;" },
                 { "unsigned char imageForm;", "unsigned char unused;" } }) {
            if (const size_t at = result.find(from); at != std::string::npos)
                result.replace(at, from.size(), to);
        }
    }
    return result;
}

// object/AOTProgramTables.h. The names of the tables depend on the format version.
std::string program_table_types(const Image& image)
{
    std::string result = R"(
struct AOTInstanceSizes {
  unsigned int sizeOfStatics;
  unsigned int numberOfStringCells;
  unsigned int numberOfGlobalBindings;
  unsigned int numberOfSiteCaches;
  unsigned int sizeOfMethodTable;
};
struct AOTClosureFunctionRange { unsigned int first; unsigned int end; unsigned int omittedWordCount; };
struct AOTTableRange { unsigned int offset; unsigned int count; };
struct AOTFieldTableEntry { unsigned int operand : 13; unsigned int form : 3; unsigned int name : 16; };
struct AOTFieldRecordIndex { unsigned short indexInLayoutRecord : 13; unsigned short isDefinedByEveryInt32 : 1; unsigned short takesEveryInt32 : 1; unsigned short isStoredWithoutTypeTest : 1; };
enum AOTFieldTableForm : unsigned char { AOTFieldInlineValue, AOTFieldInlineInt32, AOTFieldInlineNarrowCell, AOTFieldOutOfLineValue, AOTFieldField };
enum AOTTypedArrayType : unsigned int { AOTTypedArrayInt8 = 0, AOTTypedArrayUint8, AOTTypedArrayUint8Clamped, AOTTypedArrayInt16,
  AOTTypedArrayUint16, AOTTypedArrayInt32, AOTTypedArrayUint32, AOTTypedArrayFloat16, AOTTypedArrayFloat32, AOTTypedArrayFloat64,
  AOTTypedArrayBigInt64, AOTTypedArrayBigUint64 };
struct AOTProgramTables {
  unsigned int magic;
  unsigned int flags;
  AOTInstanceSizes instanceSizes;
  unsigned int numberOfShapes;
  unsigned int firstEnvironmentShape;
  unsigned int numberOfLayoutIndices;
  unsigned int numberOfFieldTableRows;
  unsigned int numberOfFieldTableColumns;
  unsigned int numberOfClosureCells;
  unsigned int shiftOfTypeNumbers;
  AOTClosureFunctionRange closureFunctions;
)";
    for (const Table& table : image.tables())
        result += std::format("  AOTTableRange {};\n", table.name);
    return result + "};\n";
}

std::string_view body_of(std::string_view declaration)
{
    const size_t first = declaration.find("{\n") + 2;
    return declaration.substr(first, declaration.rfind("};") - first);
}

std::string_view declaration_of(const EngineLayout& layout, std::string_view start)
{
    for (uint16_t index : layout.declarations) {
        if (generated::declarations[index].starts_with(start))
            return generated::declarations[index];
    }
    return {};
}

// The parts of the instance that code takes elements from whose names are known. Each is a struct of its own, called
// `type`, with members of type `element`. Code computes the places in the other ones, which stay arrays.
struct NamedArea {
    Area area;
    std::string_view type;
    std::string_view element;
    uint32_t size;
    Space space;      // what the number of an element counts,
    uint32_t scale;   // times this
};

constexpr NamedArea named_areas[] {
    { Area::Statics, "AOTStatics", "JSValue", 8, Space::StaticsOffset, 8 },
    { Area::BuiltinCells, "AOTBuiltinCells", "JSCell *", 8, Space::BuiltinCell, 1 },
};

// Whether Types::declare_named_places() makes the struct AOTBuiltinCells for the image.
bool has_named_builtin_cells(const InstanceLayout& instance)
{
    const InstanceLayout::Part& cells = instance.part(Area::BuiltinCells);
    return cells.end - cells.start >= 8;
}

// The instance has a pointer to them, which is one to any cells in the declarations that all images share.
std::string with_builtin_cells(std::string declaration, const InstanceLayout& instance)
{
    constexpr std::string_view member = "JSCell **builtinCells;";
    if (const size_t at = declaration.find(member); at != declaration.npos && has_named_builtin_cells(instance))
        declaration.replace(at, member.size(), "AOTBuiltinCells *builtinCells;");
    return declaration;
}

constexpr std::string_view enum_of_values = "enum JSValue :";

// The enum of the constants among the values, together with the boxed numbers that the code takes from memory.
std::string with_numbers(std::string declaration, const Image& image, const Constants& constants)
{
    constexpr size_t most = 4096; // IDA reads all of them for each program
    std::unordered_set<uint64_t> values;
    std::unordered_set<std::string> names;
    std::string more;
    for (const Constants::Constant& constant : constants.constants()) {
        if (constant.kind != Constants::Kind::Value)
            continue;
        const uint64_t value = load_from<uint64_t>(image.code(), constant.start);
        constexpr uint64_t mark_of_integers = 0xfffe000000000000; // also the integer 0
        const bool is_constant = !(value >> 32); // undefined, true: the enum has them
        const std::optional<std::string> text = is_constant || value == mark_of_integers ? std::nullopt : text_of_value(value);
        if (!text || !values.insert(value).second)
            continue;
        std::string name = std::format("{}_{}{}", value > mark_of_integers ? "JSInt" : "JSDouble",
            text->starts_with('-') ? "minus_" : "", part_of_name(*text));
        if (!names.insert(name).second)
            names.insert(name += std::format("_{:x}", value));
        more += std::format(", {} = 0x{:x}", name, value);
        if (values.size() == most)
            break;
    }
    if (const size_t end = declaration.find(" }", declaration.find(enum_of_values)); end != declaration.npos)
        declaration.insert(end, more);
    return declaration;
}

// Besides the words of C, IDA has many of its own, others in each version: __export, __finally, __FILE__. This also takes
// names for them that are none, since one that IDA cannot read costs the whole struct.
bool is_word_of_ida(std::string_view name)
{
    constexpr std::string_view words[] { "_Atomic", "_Bool", "_Complex", "_Generic", "_Imaginary", "_Noreturn", "_Static_assert",
        "_Thread_local", "_cdecl", "_export", "_fastcall", "_import", "_pascal", "_stdcall", "typeof" };
    if (!name.starts_with("__"))
        return std::ranges::contains(words, name);
    auto is_plain = [](unsigned char c) { return std::islower(c) || std::isdigit(c); };
    return name.ends_with("__") || std::ranges::all_of(name.substr(2), is_plain);
}

struct AreaType {
    Area area;
    std::string_view type;
    uint32_t size;
    uint32_t count; // 0 if the image states it
};

// runtime/AOTInstanceLayout.h and the static assertions of runtime/AOTInstance.h
constexpr std::array area_types {
    AreaType { Area::PrototypeChainFilters, "AOTPrototypeChainFilter", 32, 256 },
    AreaType { Area::SiteAnswers, "AOTSiteAnswers", 16, 0 },
    AreaType { Area::KeyedValuePlaces, "AOTKeyedValuePlace", 16, 0 },
    AreaType { Area::PlacesForStores, "AOTRestOfPlaceForStores", 16, 0 },
    AreaType { Area::AcceptedKinds, "AOTAcceptedKindOfValue", 8, 0 },
    AreaType { Area::PrototypeSlotHeaders, "unsigned __int64", 8, 514 },
    AreaType { Area::CopiesWithoutFrame, "const void *", 8, 0 },
    AreaType { Area::BuiltinValues, "JSValue", 8, 0 },
    AreaType { Area::StringCells, "unsigned int", 4, 0 },
    AreaType { Area::GlobalBindings, "AOTGlobalBinding", 24, 0 },
    AreaType { Area::MethodTable, "unsigned int", 4, 0 },
    AreaType { Area::SiteCaches, "AOTSlot", 16, 0 },
    AreaType { Area::SiteAnswerIndices, "unsigned __int16", 2, 0 },
};

// All that compiled code reaches from the instance register, as one struct. The members of the instance stand in it
// directly, so that a decompiler prints ADJ(inst)->notCellMask.
std::string area_type(const Image& image, const InstanceLayout& parts, const EngineInstance& instance)
{
    struct Row {
        int64_t start;
        int64_t end;
        std::string text;
    };
    std::vector<Row> rows;
    auto add = [&](int64_t start, std::string_view type, uint32_t size, std::string_view name, int64_t count) {
        if (count <= 0)
            return;
        const std::string_view space = type.ends_with('*') ? "" : " ";
        rows.push_back({ start, start + count * size, std::format("  {}{}{}[{}];\n", type, space, name, count) });
    };
    const bool is_hardened = instance.is_known() && instance.layout()->is_hardened;
    constexpr int64_t kb = 1024;
    for (const InstanceLayout::Part& part : parts.parts()) {
        if (part.area == Area::Prefix || part.area == Area::Fields)
            continue;
        if (part.area == Area::PollPage) {
            // One page; on ARM64 it is above the instance, unless the build is hardened.
            const int64_t start = image.is_x86() || is_hardened ? part.start : 16 * kb;
            add(start, "unsigned __int8", 1, part.name, image.is_x86() ? 16 * kb : 64 * kb);
            continue;
        }
        auto known = std::ranges::find(area_types, part.area, &AreaType::area);
        const int64_t size = part.end - part.start;
        auto named = std::ranges::find(named_areas, part.area, &NamedArea::area);
        if (named != std::end(named_areas) && size >= named->size) {
            rows.push_back({ part.start, part.start + size / named->size * named->size, std::format("  {} {};\n", named->type, part.name) });
            continue;
        }
        if (known != area_types.end() && (instance.is_known() || !known->type.starts_with("AOT")))
            add(part.start, known->type, known->size, part.name, known->count ? known->count : size / known->size);
        else
            add(part.start, "unsigned __int8", 1, part.name, size);
    }
    if (instance.is_known()) {
        const EngineLayout& layout = *instance.layout();
        rows.push_back({ -EngineInstance::size_of_prefix, 0,
            with_builtin_cells(std::string(body_of(declaration_of(layout, "struct AOTInstancePrefix {"))), parts) });
        rows.push_back({ 0, instance.size(), std::string(body_of(declaration_of(layout, "struct AOTInstance {"))) });
        // The build for x86-64 that is not hardened has them in the instance.
        if (!image.is_x86() || is_hardened)
            add(!image.is_x86() && is_hardened ? 32 * kb : -32 * kb, "AOTBoxedCallEntry", 64, "boxedCallRows", 16 * kb / 64);
    }

    std::ranges::stable_sort(rows, {}, &Row::start);
    std::string result = "struct AOTInstanceArea {\n";
    const int64_t first = rows.front().start;
    int64_t at = first;
    for (const Row& row : rows) {
        if (row.start < at)
            continue;
        if (row.start > at)
            result += std::format("  unsigned __int8 _{}{:X}[{}];\n", at < 0 ? "below" : "above", std::abs(at), row.start - at);
        result += row.text;
        at = row.end;
    }
    result += "};\n";
    return result + std::format("typedef AOTInstance *__shifted(AOTInstanceArea, 0x{:x}) AOTInstancePointer;\n", -first);
}

// Of the enum JSType, whose values have no gaps.
constexpr int64_t number_of_cell_types = [] {
    for (std::string_view text : generated::declarations) {
        if (text.starts_with("enum JSType "))
            return std::ranges::count(text, '=');
    }
    return std::ptrdiff_t { 0 };
}();

const generated::Operation* find_operation(std::string_view name)
{
    auto found = std::ranges::lower_bound(generated::operations, name, {}, &generated::Operation::name);
    return found != std::end(generated::operations) && found->name == name ? &*found : nullptr;
}

} // namespace

Types::Types(const Image& image, const EngineInstance& engine_instance, const InstanceLayout& instance,
    const SharedCode& shared, const Numbers& numbers, const Constants& constants)
    : m_image(image)
    , m_instance(instance)
    , m_shared(shared)
    , m_numbers(numbers)
    , m_engine_instance(engine_instance)
{
    declare_image();
    declare_engine(constants);
    declare_operations();
    declare_named_places();
    m_declarations.push_back(area_type(image, instance, m_engine_instance));
    make_enums();
}

void Types::declare_image()
{
    m_declarations.push_back(header_types(m_image));
    m_declarations.push_back(program_table_types(m_image));
}

void Types::declare_engine(const Constants& constants_of_code)
{
    // Without a layout that fits, those of the same version are good enough for the records of the image.
    const EngineLayout* layout = m_engine_instance.layout();
    if (!layout) {
        const uint32_t version = m_image.header().format_version;
        auto found = std::ranges::find(generated::layouts, version, &EngineLayout::format_version);
        if (found == std::end(generated::layouts) && version == 9)
            found = std::ranges::find(generated::layouts, 8u, &EngineLayout::format_version);
        layout = found != std::end(generated::layouts) ? &*found : &generated::layouts[0];
    }
    if (has_named_builtin_cells(m_instance))
        m_declarations.emplace_back("struct AOTBuiltinCells;");
    for (uint16_t index : layout->declarations) {
        std::string_view text = generated::declarations[index];
        if (text.contains(enum_of_values)) {
            m_declarations.push_back(with_numbers(std::string(text), m_image, constants_of_code));
            continue;
        }
        if (text.starts_with("struct AOTRealmWords {")) {
            std::span<const std::string_view> names = m_engine_instance.names_of_constants();
            std::string constants = "struct AOTLinkTimeConstants {\n";
            if (names.empty())
                constants += std::format("  JSValue values[{}];\n", m_engine_instance.link_time_constants());
            for (std::string_view name : names)
                constants += std::format("  JSValue {};\n", name);
            m_declarations.push_back(constants + "};\n");
        }
        // The numbers of types and the records of the runtime belong to the build of the engine.
        if (!m_engine_instance.is_known()) {
            if (text.starts_with("enum JSType ")) {
                m_declarations.emplace_back("enum JSType : unsigned __int8 { CellType = 0x0 };");
                continue;
            }
            if (text.starts_with("struct AOTStackMirror ")) {
                m_declarations.emplace_back(text);
                m_declarations.emplace_back("struct AOTRuntimeTable; struct AOTInstance; struct AOTSlot;");
                break;
            }
        }
        m_declarations.push_back(with_builtin_cells(std::string(text), m_instance));
    }
}

void Types::declare_operations()
{
    const EngineTables* engine = m_shared.engine();
    if (!engine) {
        m_declarations.emplace_back("struct AOTRuntimeTable { void *entries[1]; };");
        return;
    }
    // Each operation has a type of its own, which has its name. A call in the code refers to it.
    std::string functions;
    std::string table = "struct AOTRuntimeTable {\n";
    for (std::string_view name : engine->entries) {
        const generated::Operation* operation = find_operation(name);
        if (!operation) {
            table += std::format("  const void *{};\n", name);
            continue;
        }
        std::string_view preserved;
        if (operation->preserves && m_image.is_x86())
            preserved = operation->preserves == 2 ? " __spoils<rax,rdx,r11>" : " __spoils<rax,r11>";
        functions += std::format("typedef {} __fastcall{} {}({});\n", operation->result, preserved, name,
            operation->parameters);
        table += std::format("  {} *{};\n", name, name);
    }
    m_declarations.push_back(std::move(functions));
    m_declarations.push_back(table + "};\n");
}

// Without a member for each element that has no name, since a decompiler reads all of a struct again and again.
void Types::declare_named_places()
{
    constexpr size_t longest = 60;
    for (const NamedArea& area : named_areas) {
        const InstanceLayout::Part& part = m_instance.part(area.area);
        const auto count = static_cast<uint32_t>((part.end - part.start) / area.size);
        if (!count)
            continue;
        const std::string_view space = area.element.ends_with('*') ? "" : " ";
        std::string text = std::format("struct {} {{", area.type);
        std::unordered_set<std::string> known;
        uint32_t next = 0;
        auto skip_to = [&](uint32_t index) {
            if (index > next)
                text += std::format(" {}{}_{}[{}];", area.element, space, next, index - next);
        };
        for (uint32_t index = 0; index < count; ++index) {
            std::optional<std::string> name = m_numbers.name(area.space, uint64_t { index } * area.scale);
            if (!name)
                continue;
            skip_to(index);
            name->resize(std::min(name->size(), longest));
            const bool is_name = !is_reserved_in_c(*name) && !std::isdigit(static_cast<unsigned char>(name->front()));
            std::string member = is_name ? *name : '_' + *name;
            if (is_word_of_ida(member))
                member += '_';
            if (member.front() == '_' && member.find_first_not_of("0123456789", 1) == member.npos)
                member += std::format("_{}", index); // the arrays have such names
            while (!known.insert(member).second)
                member += std::format("_{}", index);
            text += std::format(" {}{}{};", area.element, space, member);
            next = index + 1;
        }
        skip_to(count);
        m_declarations.push_back(text + " };");
    }
}

EnumType Types::enum_of_shapes(const Objects& objects)
{
    // object/AOTCellFormat.h: shapeWordIsUnmarked
    constexpr uint32_t is_not_marked = 1u << 23;
    constexpr size_t longest = 60;
    EnumType result { "AOTShape", 4, {} };
    std::unordered_set<std::string> known;
    for (const Layout& layout : objects.layouts()) {
        std::string name = "is_" + part_of_name(objects.label(layout.shape));
        name.resize(std::min(name.size(), longest));
        while (!known.insert(name).second)
            name += std::format("_{}", layout.shape);
        const uint32_t word = 0u - layout.shape;
        result.values.push_back({ name, word });
        result.values.push_back({ name + "_marked", word & ~is_not_marked });
    }
    return result;
}

void Types::make_enums()
{
    if (const EngineTables* engine = m_shared.engine()) {
        EnumType entries { std::string(name_of_entries), 4, {} };
        for (size_t index = 0; index < engine->entries.size(); ++index)
            entries.values.push_back({ std::format("at_{}", engine->entries[index]), index * 8 });
        m_enums.push_back(std::move(entries));
    }

    make_enum_of_keys();
    // The names of a space start with a word that no other space has, since the names of all enums are in one list.
    constexpr std::pair<Space, std::string_view> spaces[] {
        { Space::StringCell, "str_" },
        { Space::KeyCell, "key_" },
        { Space::GlobalBinding, "global_" },
        { Space::BuiltinCell, "builtin_" },
        { Space::ErrorKind, "error_" },
        { Space::RuntimeErrorKind, "throw_" },
        { Space::Allocation, "site_" },
        { Space::ClassLayout, "" },
        { Space::ClassRank, "rank_of_" },
        { Space::Closure, "closure_" },
        { Space::Module, "module_" },
        { Space::Request, "request_" },
    };
    std::vector<EnumType> enums(std::size(spaces));
    parallel_for(std::size(spaces), [&](size_t first, size_t last, unsigned) {
        for (size_t index = first; index < last; ++index)
            enums[index] = enum_of_space(spaces[index].first, spaces[index].second);
    });
    std::ranges::move(enums, std::back_inserter(m_enums)); // prototypes use them, so also those without a number
}

EnumType Types::enum_of_space(Space space, std::string_view prefix) const
{
    constexpr size_t longest = 60;
    EnumType result { std::string(enum_of(space)), 4, {} };
    const uint64_t end = m_numbers.limit(space).value_or(0);
    std::unordered_set<std::string> known;
    constexpr size_t most_without_name = 1 << 18;
    size_t without_name = 0;
    for (uint64_t number = 0; number < end; ++number) {
        std::optional<std::string> name = m_numbers.name(space, number);
        // Programs have a name for nearly all. A limit that lies has none for billions.
        if (!name && ++without_name > most_without_name)
            break;
        if (!name)
            continue;
        if (constexpr std::string_view word = "function_"; space == Space::Closure && name->starts_with(word))
            name->erase(0, word.size());
        name->insert(0, prefix);
        if (name->size() > longest)
            name->resize(longest);
        while (!known.insert(*name).second)
            *name += std::format("_{}", number);
        result.values.push_back({ std::move(*name), number });
    }
    return result;
}

void Types::make_enum_of_keys()
{
    EnumType keys { std::string(name_of_keys), 4, { { "noKey", 0 } } };
    const uint32_t end = m_image.header().end_of_identifiers;
    std::vector<std::string> names(end);
    std::unordered_set<std::string_view> known;
    known.reserve(end);
    std::vector<uint32_t> later;
    for (uint32_t key = 1; key < end; ++key) {
        std::string text;
        try {
            text = m_image.key(key);
        } catch (const FormatError&) {
            continue;
        }
        std::string_view prefix = "sym_";
        std::string_view rest = text;
        switch (m_image.key_kind(key)) {
        case KeyKind::Text:
            prefix = "k_";
            break;
        case KeyKind::EnginePrivateName:
        case KeyKind::ModulePrivateName:
        case KeyKind::PrivateName:
            prefix = "priv_";
            rest.remove_prefix(std::min(rest.find_first_not_of("@#"), rest.size()));
            break;
        default: // Symbol.iterator, Symbol(text), Symbol.for("text")
            for (std::string_view start : { "Symbol.for(\"", "Symbol.", "Symbol(" }) {
                if (rest.starts_with(start)) {
                    rest.remove_prefix(start.size());
                    break;
                }
            }
            while (rest.ends_with(')') || rest.ends_with('"'))
                rest.remove_suffix(1);
            break;
        }
        constexpr size_t longest = 80;
        names[key] = identifier_from(prefix, rest.substr(0, longest));
        // Keys that are identifiers get their name before others take it.
        if (!names[key].ends_with(rest) || !known.insert(names[key]).second)
            later.push_back(key);
    }
    for (uint32_t key : later) {
        while (!known.insert(names[key]).second)
            names[key] += std::format("_{}", key);
    }
    for (uint32_t key = 1; key < end; ++key) {
        if (!names[key].empty())
            keys.values.push_back({ std::move(names[key]), key });
    }
    m_enums.push_back(std::move(keys));
}

// ---- prototypes ------------------------------------------------------------

namespace {

// stubs/AOTConvention.h
struct Convention {
    std::span<const std::string_view> arguments;
    std::string_view this_value;
    std::string_view callee;
    std::string_view count;
    std::string_view instance;
    std::string_view cage;
    std::string_view constants;
    std::string_view result;
};

constexpr std::array<std::string_view, 4> x86_arguments { "rdi", "rsi", "rdx", "rcx" };
constexpr std::array<std::string_view, 8> arm64_arguments { "X0", "X1", "X2", "X3", "X4", "X5", "X6", "X7" };
// ARM64 keeps two constants of JSValue in registers as well (machine/AOTMachineTargetARM64.cpp).
constexpr Convention x86_convention { x86_arguments, "rax", "r8", "r10d", "r13", "r14", "", "rax" };
constexpr Convention arm64_convention { arm64_arguments, "X8", "X10", "W9", "X26", "X25",
    ", __int64 numberTag@<X27>, __int64 notCellMask@<X28>", "X0" };

} // namespace

std::string Types::prototype(const Closure& closure, Role role) const
{
    // object/AOTClosureWord.h
    const uint64_t place = m_image.section_offset(Section::ClosureWords, uint64_t { closure.number } * 8, 8);
    const uint64_t word = m_image.load<uint64_t>(place);
    const Convention& convention = m_image.is_x86() ? x86_convention : arm64_convention;
    const unsigned in_registers = 15 - static_cast<unsigned>(word >> 58 & 15);
    if (!(word >> 62 & 1) || (word >> 32 & 0x3fffff) != closure.number || in_registers > convention.arguments.size()
        || closure.kind.takes_new_target() != closure.takes_new_target)
        return {};
    // plan/AOTCallingConventions.cpp: a plain function that says it takes new.target has another entry that does.
    const bool takes_new_target = closure.takes_new_target
        && (closure.needs_new || role == Role::ConstructEntry || role == Role::AllocatingConstructEntry);
    // Only a function that uses all registers has more arguments, and those are on the stack.
    constexpr uint32_t most = 32;
    unsigned all = in_registers;
    if (in_registers == convention.arguments.size())
        all = std::max(in_registers, std::min(closure.length, most) + takes_new_target);

    std::string result = std::format("JSValue __usercall f@<{}>(", convention.result);
    for (unsigned index = 0; index < all; ++index) {
        const std::string name = index < takes_new_target ? "newTarget" : std::format("a{}", index + 1 - takes_new_target);
        if (index < convention.arguments.size())
            result += std::format("JSValue {}@<{}>, ", name, convention.arguments[index]);
        else
            result += std::format("JSValue {}@<^{}.8>, ", name, (index - convention.arguments.size()) * 8);
    }
    const Convention& c = convention;
    result += std::format("JSValue this_@<{}>, {} *callee@<{}>, int argc@<{}>, ", c.this_value,
        closure.is_slim ? "AOTSlimClosure" : "AOTClosure", c.callee, c.count);
    return result + std::format("AOTInstancePointer inst@<{}>, JSCell *cage@<{}>{})", c.instance, c.cage, c.constants);
}

// ---- annotations -----------------------------------------------------------

void Types::annotate(Annotations& notes) const
{
    notes.data.push_back({ 0, "AOTImageHeader", 1 });
    notes.names.push_back({ 0, "aot_header" });
    annotate_data(notes);
    annotate_shared_code(notes);
}

void Types::annotate_data(Annotations& notes) const
{
    struct Array {
        uint64_t at;
        uint64_t end;
        std::string_view type;
        uint32_t count;
        std::string_view name;
    };
    std::vector<Array> arrays;
    auto add = [&](uint64_t at, uint32_t count, std::string_view type, uint32_t size, std::string_view name) {
        const uint64_t all = uint64_t { count } * size;
        const uint64_t end = m_image.bytes().size();
        if (count && !type.empty() && at < end && all <= end - at)
            arrays.push_back({ at, at + all, type, count, name });
    };

    // The other sections belong to the modules that know what is in them.
    constexpr std::array sections { Section::Functions, Section::FunctionStarts, Section::CodeGranules, Section::ClosureWords,
        Section::SharedCodeCopies, Section::Strings, Section::LongStrings, Section::NamesOfSites,
        Section::StringHeaders, Section::StubAddresses, Section::MethodTable };
    for (Section section : sections) {
        const generated::Element& element = generated::section_elements[static_cast<size_t>(section)];
        const Range& range = m_image.header().section(section);
        if (section == Section::StringHeaders) {
            const bool records = m_image.header().string_records();
            const uint32_t row_size = records ? 8 : 24;
            const std::string_view type = records ? "AOTStringRecord"
                : m_image.header().reordered_string_headers() ? "AOTStringHeaderV9" : "AOTStringHeader";
            uint32_t count = range.size / row_size;
            if (m_image.header().end_of_string_headers)
                count = std::min(count, m_image.header().end_of_string_headers);
            add(range.offset, count, type, row_size, element.name);
            continue;
        }
        uint32_t count = range.size / element.size;
        if (section == Section::Strings) // coded texts are behind the words
            count = std::min(count, m_image.header().string_words);
        add(range.offset, count, element.type, element.size, element.name);
    }
    const Range& tables = m_image.header().section(Section::ProgramTables);
    if (const uint64_t size = 68 + 8 * uint64_t { m_image.tables().size() }; tables.size >= size)
        add(tables.offset, 1, "AOTProgramTables", static_cast<uint32_t>(size), "ProgramTables");
    for (const Table& table : m_image.tables()) {
        if (table.name == "fieldTable" && table.count) {
            uint32_t rows = 0;
            try {
                rows = m_image.program_word(40);
            } catch (const FormatError&) {
            }
            if (rows && rows < table.count) {
                add(table.offset, rows, "dword", 4, "fieldTable");
                add(table.offset + uint64_t { rows } * 4, table.count - rows, "AOTFieldTableEntry", 4, "fieldTableEntries");
                continue;
            }
        }
        if (table.name == "fieldRecordIndices") {
            add(table.offset, table.count, "AOTFieldRecordIndex", 2, "fieldRecordIndices");
            continue;
        }
        auto element = std::ranges::find(generated::table_elements, table.name, &generated::Element::name);
        if (element != std::end(generated::table_elements))
            add(table.offset, table.count, element->type, element->size, table.name);
    }

    // Tables with the same content are only there once.
    std::ranges::stable_sort(arrays, {}, &Array::at);
    uint64_t end = 0;
    for (const Array& array : arrays) {
        if (array.at < end)
            continue;
        end = array.end;
        // One item for each string, because code refers to them.
        const bool is_header = array.type == "AOTStringHeader" || array.type == "AOTStringHeaderV9" || array.type == "AOTStringRecord";
        const uint32_t items = is_header ? array.count : 1;
        const uint64_t size = (array.end - array.at) / items;
        for (uint32_t index = 0; index < items; ++index)
            notes.data.push_back({ array.at + index * size, array.type, array.count / items });
        notes.names.push_back({ array.at, std::format("aot_{}", array.name) });
    }
}

namespace {

// Finds the operands of the shared code that have a type. Places count from the start of the code.
class SharedCodeOperands {
public:
    SharedCodeOperands(const Image& image, const EngineInstance& instance, const EngineTables* engine, bool shared = true)
        : m_code(image.code())
        , m_is_x86(image.is_x86())
        , m_instance(instance)
        , m_engine(engine)
        , m_offset_of_table(instance.offset_of("runtimeTable").value_or(0))
    {
        if (!shared)
            return;
        const std::vector<uint32_t> starts = starts_of_shared_code(image);
        for (size_t index = 0; index + 1 < starts.size(); ++index)
            walk(starts[index], starts[index + 1]);
    }

    void walk(uint32_t first, uint32_t last)
    {
        if (last > first && last <= m_code.size())
            m_is_x86 ? walk_x86(first, last) : walk_arm64(first, last);
    }

    const std::vector<Operand>& operands() const { return m_operands; }

private:
    static constexpr int64_t offset_of_type = 5; // JSCell::m_type

    void add_member(uint32_t at, uint8_t number, int64_t offset)
    {
        if (!m_instance.find(offset))
            return;
        if (offset < 0)
            m_operands.push_back({ at, number, OperandKind::Member, "AOTInstancePrefix", EngineInstance::size_of_prefix });
        else
            m_operands.push_back({ at, number, OperandKind::Member, "AOTInstance", 0 });
    }

    // `load` reads the entry of the runtime table, `call` goes to it; on x86-64 that is one instruction.
    void add_operation(uint32_t load, uint8_t number, int64_t offset, uint32_t call)
    {
        if (!m_engine || offset < 0 || offset % 8 || static_cast<uint64_t>(offset) / 8 >= m_engine->entries.size())
            return;
        std::string_view name = m_engine->entries[static_cast<size_t>(offset) / 8];
        if (find_operation(name))
            m_operands.push_back({ call, 0, OperandKind::Callee, name, 0 });
        m_operands.push_back({ load, number, OperandKind::Member, "AOTRuntimeTable", 0 });
    }

    void add_type(uint32_t at, int64_t type)
    {
        if (type >= 0 && type < number_of_cell_types)
            m_operands.push_back({ at, 1, OperandKind::Constant, "JSType", 0 });
    }

    // mov r11, [r13]; call [r11 + entry]
    void walk_x86(uint32_t first, uint32_t last)
    {
        using x86::Instruction;
        uint8_t table = x86::no_register; // that has just been loaded with the address of the runtime table
        for_each_x86(m_code, first, last, [&](uint32_t at, const Instruction& instruction) {
            // At most the start of a frame stands between the two: push rbp; mov rbp, rsp.
            const bool is_push = instruction.map == x86::Map::OneByte && (instruction.opcode & 0xf8) == 0x50;
            const bool is_frame = instruction.is(0x89) && instruction.mod == 3 && instruction.reg == x86::rsp && instruction.rm == x86::rbp;
            if (is_push || is_frame)
                return;
            const uint8_t table_in_front = std::exchange(table, x86::no_register);
            if (!instruction.has_memory() || instruction.base == x86::no_register)
                return;
            const bool is_plain = instruction.index == x86::no_register;
            if (instruction.base == x86::r13) {
                if (std::optional<uint8_t> number = x86::number_of_memory_operand(instruction))
                    add_member(at, *number, instruction.displacement);
                if (instruction.is(0x8b) && instruction.is_wide && is_plain && instruction.displacement == m_offset_of_table)
                    table = instruction.reg;
            } else if (instruction.base == table_in_front && is_plain) {
                if (instruction.is_indirect_call() || instruction.is_indirect_jump())
                    add_operation(at, 0, instruction.displacement, at);
            } else if (instruction.is(0x80) && instruction.extension() == 7 && instruction.displacement == offset_of_type && is_plain
                && instruction.base != x86::rsp && instruction.base != x86::rbp) {
                add_type(at, instruction.immediate & 0xff);
            }
        });
    }

    // ldr x16, [x26]; ldr x16, [x16, #entry]; blr x16
    void walk_arm64(uint32_t first, uint32_t last)
    {
        using arm64::Operation;
        struct Entry {
            uint32_t at;
            uint8_t reg;
            int64_t offset;
        };
        // What the instruction in front has loaded.
        uint8_t table = arm64::no_register;
        uint8_t type = arm64::no_register;
        std::optional<Entry> entry;
        for_each_arm64(m_code, first, last, [&](uint32_t at, const arm64::Instruction& instruction) {
            const Operation operation = instruction.operation;
            // The start of a frame can stand in front of the call: stp fp, lr, [sp, #-16]!; mov fp, sp.
            if (instruction.destination == arm64::fp && instruction.first == arm64::sp_or_zero
                && (operation == Operation::Store || operation == Operation::AddImmediate))
                return;
            const uint8_t table_in_front = std::exchange(table, arm64::no_register);
            const uint8_t type_in_front = std::exchange(type, arm64::no_register);
            const std::optional<Entry> entry_in_front = std::exchange(entry, std::nullopt);
            const uint8_t base = instruction.first;
            if (base == arm64::no_register)
                return;

            if (instruction.has_memory()) {
                if (instruction.index != arm64::no_register)
                    return;
                const bool is_load = operation == Operation::Load && !instruction.is_pair && !instruction.is_vector;
                const bool loads_address = is_load && instruction.size == 8;
                if (base == arm64::x26)
                    add_member(at, instruction.is_pair ? 2 : 1, instruction.immediate);
                if (base == arm64::x26 && loads_address && instruction.immediate == m_offset_of_table)
                    table = instruction.destination;
                else if (base == table_in_front && loads_address)
                    entry = Entry { at, instruction.destination, instruction.immediate };
                else if (is_load && instruction.size == 1 && instruction.immediate == offset_of_type)
                    type = instruction.destination;
            } else if (operation == Operation::CallRegister || operation == Operation::JumpToRegister) {
                if (entry_in_front && base == entry_in_front->reg)
                    add_operation(entry_in_front->at, 1, entry_in_front->offset, at);
            } else if (operation == Operation::AddImmediate) {
                if (base == arm64::x26 && instruction.is_wide && instruction.immediate >= 0)
                    add_member(at, 2, instruction.immediate);
                else if (base == type_in_front && instruction.is_comparison())
                    add_type(at, -instruction.immediate);
            }
        });
    }

    std::span<const uint8_t> m_code;
    bool m_is_x86 { false };
    const EngineInstance& m_instance;
    const EngineTables* m_engine;
    int64_t m_offset_of_table;
    std::vector<Operand> m_operands;
};

} // namespace

void Types::annotate_function_code(Annotations& notes, std::span<const CodeItem> code) const
{
    if (!m_engine_instance.is_known())
        return;
    SharedCodeOperands operands(m_image, m_engine_instance, m_shared.engine(), false);
    for (size_t index = 0; index < code.size(); ++index) {
        const CodeItem& item = code[index];
        if (item.kind != ItemKind::Function && item.kind != ItemKind::Handler && item.kind != ItemKind::Part)
            continue;
        uint32_t end = item.code_end;
        if (!end) {
            end = index + 1 < code.size() ? code[index + 1].code_start
                                          : static_cast<uint32_t>(m_image.header().executable_size);
        }
        operands.walk(item.code_start, end);
    }
    const uint64_t first = m_image.header().code_offset;
    for (Operand operand : operands.operands()) {
        operand.at += first;
        notes.operands.push_back(operand);
    }
}

void Types::annotate_shared_code(Annotations& notes) const
{
    if (!m_engine_instance.is_known())
        return;
    const SharedCodeOperands shared(m_image, m_engine_instance, m_shared.engine());
    // The copies are the same but for the distances of branches out of them.
    const Header& header = m_image.header();
    const uint64_t copies = header.section(Section::SharedCodeCopies).size / 4;
    uint64_t end = 0;
    for (uint64_t index = 0; index < copies; ++index) {
        const uint32_t copy = m_image.section_word(Section::SharedCodeCopies, static_cast<uint32_t>(index));
        if (copy < end || uint64_t { copy } + header.shared_code_size > m_image.code().size())
            continue;
        end = uint64_t { copy } + header.shared_code_size;
        for (Operand operand : shared.operands()) {
            operand.at += header.code_offset + copy;
            notes.operands.push_back(operand);
        }
    }
}

} // namespace bunaot

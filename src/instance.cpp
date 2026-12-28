#include "instance.hpp"

#include <algorithm>
#include <limits>

namespace bunaot {

namespace {

// runtime/AOTInstance.h. Both processors have the same offsets here; the parts that differ are behind these.
// The three offsets are for formats 6 and 7, formats 8 and 9, and format 10; 0 is where a member does not exist.
constexpr InstanceLayout::KnownField members_of_instance[] = {
    { "runtimeTable", { 0x0, 0x0, 0x0 } },
    { "shapeSets", { 0x8, 0x8, 0x8 } },
    { "vm", { 0x10, 0x10, 0x10 } },
    { "closureCells", { 0x50, 0x50, 0x50 } },
    { "singleCharacterStrings", { 0x58, 0x58, 0x58 } },
    { "numberTag", { 0x60, 0x60, 0x60 } },
    { "notCellMask", { 0x68, 0x68, 0x68 } },
    { "globalObject", { 0x70, 0x70, 0x70 } },
    { "cellCageBase", { 0x78, 0x78, 0x78 } },
    { "image.code", { 0x1868, 0x1868, 0x1878 } },
    { "image.tables", { 0x1870, 0x1870, 0x1880 } },
    { "image.programIdentifiers", { 0x1878, 0x1878, 0x0 } },
    { "image.stringRecords", { 0x1878, 0x1878, 0x1888 } },
    { "image.lazyStringHeaderOffsets", { 0x1880, 0x1880, 0x1890 } },
    { "image.identifierSlots", { 0x0, 0x0, 0x1948 } },
    { "image.stringWords", { 0x1888, 0x1888, 0x1898 } },
    { "image.stringConstants", { 0x1890, 0x1890, 0x18a0 } },
    { "image.namesOfSitesByDistance", { 0x1898, 0x1898, 0x18a8 } },
    { "image.listedStrings", { 0x18a0, 0x18a0, 0x18b0 } },
    { "image.text", { 0x18a8, 0x18a8, 0x18b8 } },
    { "image.programSymbols", { 0x18b0, 0x18b0, 0x18c0 } },
    { "image.fieldTableEntries", { 0x18b8, 0x18b8, 0x18c8 } },
    { "image.fieldRecordIndices", { 0x18c0, 0x18c0, 0x18d0 } },
    { "image.classAccessors", { 0x18c8, 0x18c8, 0x18d8 } },
    { "image.data", { 0x18d0, 0x18d0, 0x18e0 } },
    { "image.closureFactNumbers", { 0x18d8, 0x18d8, 0x18e8 } },
    { "image.regExps", { 0x18e0, 0x18e0, 0x18f0 } },
    { "image.regExpCode", { 0x18e8, 0x18e8, 0x18f8 } },
    { "image.functionSteps", { 0x18f0, 0x18f0, 0x1900 } },
    { "image.functionStartGroups", { 0x18f8, 0x18f8, 0x1908 } },
    { "image.closureFacts", { 0x1900, 0x1900, 0x1910 } },
    { "image.endOfIdentifiers", { 0x1908, 0x1908, 0x1918 } },
    { "image.numberOfPlacedConstants", { 0x1910, 0x1910, 0x1920 } },
    { "image.hashesOfPlacedConstants", { 0x1918, 0x1918, 0x1928 } },
    { "image.returnedCaptures", { 0x1920, 0x1920, 0x1930 } },
    { "image.capacityOfReturnedCaptures", { 0x1928, 0x1928, 0x1938 } },
    { "image.statics", { 0x1930, 0x1930, 0x1940 } },
    { "realm.linkTimeConstants", { 0x1d50, 0x1d60, 0x1da8 } },
    { "runtime.exceptions.thrownValue", { 0x2330, 0x2340, 0x2398 } },
    { "runtime.exceptions.stackPointerOfHandler", { 0x2338, 0x2348, 0x23a0 } },
    { "runtime.exceptions.returnAddressOfAwaitedCall", { 0x2340, 0x2350, 0x23a8 } },
    { "runtime.exceptions.pollLeavesOwedError", { 0x2348, 0x2358, 0x23b0 } },
    { "runtime.bindings.globalBindings", { 0x2350, 0x2360, 0x23b8 } },
    { "runtime.constants.stringAllocator", { 0x2358, 0x2368, 0x23c0 } },
    { "runtime.constants.nextStringHeader", { 0x2368, 0x2378, 0x23d0 } },
    { "runtime.constants.endOfStringHeaders", { 0x2370, 0x2380, 0x23d8 } },
    { "runtime.constants.wideStringCells", { 0x2378, 0x2388, 0x23e0 } },
    { "runtime.constants.keyCells", { 0x2380, 0x2390, 0x23e8 } },
    { "runtime.constants.wideKeyCells", { 0x2388, 0x2398, 0x23f0 } },
    { "runtime.constants.functionNameCache", { 0x2390, 0x23a0, 0x23f8 } },
    { "runtime.constants.bigIntCells", { 0x2398, 0x23a8, 0x2400 } },
    { "modules.status", { 0x23a0, 0x23b0, 0x2408 } },
    { "modules.evaluatingMark", { 0x23a8, 0x23b8, 0x2410 } },
    { "modules.moduleThatRunTimeStartsPlusOne", { 0x23b0, 0x23c0, 0x2418 } },
    { "objects.distancesToAllocationSites", { 0x23b8, 0x23c8, 0x2420 } },
    { "objects.keyOrderTransitions", { 0x23c0, 0x23d0, 0x2428 } },
    { "objects.keyLists", { 0x23d0, 0x23e0, 0x2438 } },
    { "objects.emptyKeyList", { 0x23d8, 0x23e8, 0x2440 } },
    { "objects.prototypeTransitions", { 0x23e0, 0x23f0, 0x2448 } },
    { "objects.enumerators", { 0x23f8, 0x2408, 0x2460 } },
    { "objects.keyOrderRuns", { 0x2400, 0x2410, 0x2468 } },
    { "objects.cellAllocators", { 0x2408, 0x2418, 0x2470 } },
    { "functionTables.closureWords", { 0x2438, 0x2448, 0x24a0 } },
    { "closures.executables", { 0x2440, 0x2450, 0x24a8 } },
    { "closures.closureHeaders", { 0x2458, 0x2468, 0x24c0 } },
    { "closures.slimClosureAllocators", { 0x2490, 0x24a0, 0x24f8 } },
    { "classes.classPrototypes", { 0x24b8, 0x24c8, 0x2520 } },
    { "classes.placesOfPrototypeProperties", { 0x24c0, 0x24d0, 0x2528 } },
    { "classes.prototypesOfClassObjects", { 0x24c8, 0x24d8, 0x2530 } },
    { "classes.privateFieldPlaces", { 0x24d0, 0x24e0, 0x2538 } },
    { "classes.heirTemplates", { 0x24d8, 0x24e8, 0x2540 } },
    { "builtinBindings.directFunctions", { 0x32b0, 0x32c0, 0x3318 } },
    { "builtinBindings.nativeFunctionsOfHost", { 0x32b8, 0x32c8, 0x3320 } },
};

} // namespace

std::span<const InstanceLayout::KnownField> InstanceLayout::known_fields() { return members_of_instance; }

InstanceLayout::InstanceLayout(const Image& image, const EngineInstance& engine)
{
    if (engine.is_known()) {
        for (const EngineInstance::Member& member : engine.members())
            m_fields.emplace(member.path, member.offset);
    }
    try {
        // InstanceSizes, behind the magic and the number of the format.
        size_of_statics = image.program_word(8);
        string_cells = image.program_word(12);
        global_bindings = image.program_word(16);
        site_caches = image.program_word(20);
        size_of_method_table = image.program_word(24);
        place_parts(image.is_x86());
    } catch (const FormatError& error) {
        m_warnings.push_back(std::format("cannot place the parts of the instance: {}", error.what()));
        size_of_statics = string_cells = global_bindings = site_caches = size_of_method_table = 0;
        place_parts(image.is_x86());
    }
}

void InstanceLayout::place_parts(bool is_x86)
{
    constexpr int64_t kb = 1024;
    // ARM64 has pages of 64 KB on Linux, and an area starts 16 KB behind the start of one. Where images of macOS and
    // Windows say that they use 16 KB is not known; those would need the numbers of x86-64.
    const int64_t page = is_x86 ? 16 * kb : 64 * kb;
    const int64_t edge = is_x86 ? 0 : 16 * kb;
    const int64_t shift = page - 16 * kb;
    const int64_t below = 1024 * kb + (edge ? page - edge : 0);
    auto first_page_at = [&](int64_t offset) { return static_cast<int64_t>(round_up(offset - edge, page)) + edge; };

    const int64_t reserved = round_up(std::max<uint32_t>(size_of_statics, 1), 64 * kb);
    const int64_t statics = -(below + reserved);
    const int64_t strings = 384 * kb + shift;
    const int64_t bindings = round_up(strings + int64_t { 4 } * string_cells, 8);
    const int64_t methods = first_page_at(bindings + int64_t { 24 } * global_bindings);
    const int64_t caches = methods + static_cast<int64_t>(round_up(size_of_method_table, page));
    const int64_t indices = first_page_at(caches + int64_t { 16 } * site_caches);
    const int64_t end = first_page_at(indices + int64_t { 2 } * site_caches);
    if (end > std::numeric_limits<int32_t>::max() || below + reserved + reserved / 256 > std::numeric_limits<int32_t>::max())
        fail("the instance has no place in the address space of its register");

    m_parts = {
        { Area::Cards, "staticCards", statics - reserved / 256, statics, 1 },
        { Area::Statics, "staticData", statics, -below, 1 },
        { Area::PollPage, "loopPollPage", -below, -672 * kb, 1 },
        { Area::PrototypeChainFilters, "prototypeChainFilters", -672 * kb, -656 * kb, 32 },
        { Area::MissesOfPlaces, "missesOfPlaces", -656 * kb, -592 * kb, 1 },
        { Area::SiteAnswers, "siteAnswers", -592 * kb, -80 * kb, 16 },
        { Area::KeyedValuePlaces, "keyedValuePlaces", -80 * kb, -64 * kb, 16 },
        { Area::PlacesForStores, "restOfPlacesForStores", -64 * kb, -56 * kb, 16 },
        { Area::AcceptedKinds, "acceptedKindsOfValues", -56 * kb, -54 * kb, 8 },
        { Area::PrototypeSlotHeaders, "headersOfPrototypeSlots", -54 * kb, -48 * kb, 8 },
        { Area::CopiesWithoutFrame, "copiesWithoutFrame", -48 * kb, -32 * kb, 1 },
        { Area::Prefix, "prefix", -0x100, 0, 1 },
        { Area::Fields, "instance", 0, 0x8000, 1 },
        { Area::BuiltinCells, "builtinCellTable", 128 * kb + shift, 256 * kb + shift, 8 },
        { Area::BuiltinValues, "builtinValueTable", 256 * kb + shift, strings, 8 },
        { Area::StringCells, "stringCellTable", strings, strings + int64_t { 4 } * string_cells, 4 },
        { Area::GlobalBindings, "globalBindingTable", bindings, bindings + int64_t { 24 } * global_bindings, 24 },
        { Area::MethodTable, "methodTable", methods, methods + int64_t { size_of_method_table }, 4 },
        { Area::SiteCaches, "siteCacheTable", caches, caches + int64_t { 16 } * site_caches, 16 },
        { Area::SiteAnswerIndices, "indicesOfSiteAnswers", indices, indices + int64_t { 2 } * site_caches, 2 },
    };
}

const InstanceLayout::Part& InstanceLayout::part(Area area) const { return m_parts[static_cast<size_t>(area)]; }

std::optional<InstanceLayout::Place> InstanceLayout::find(int64_t displacement) const
{
    auto next = std::ranges::upper_bound(m_parts, displacement, {}, &Part::start);
    if (next == m_parts.begin())
        return std::nullopt;
    const Part& part = *std::prev(next);
    if (displacement >= part.end)
        return std::nullopt;
    uint64_t offset = static_cast<uint64_t>(displacement - part.start);
    return Place { &part, static_cast<uint32_t>(offset / part.element), static_cast<uint32_t>(offset % part.element) };
}

std::optional<int32_t> InstanceLayout::field(std::string_view name) const
{
    if (auto found = m_fields.find(name); found != m_fields.end())
        return found->second;
    for (const auto& [path, offset] : m_fields) {
        if (path.size() > name.size() && path.ends_with(name) && path[path.size() - name.size() - 1] == '.')
            return offset;
    }
    return std::nullopt;
}

} // namespace bunaot

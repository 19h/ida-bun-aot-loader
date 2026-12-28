#include "suspensions.hpp"

#include "code_steps.hpp"
#include "shared_code_walk.hpp"
#include "side_table_reader.hpp"

#include <algorithm>
#include <bit>
#include <map>
#include <mutex>
#include <set>

namespace bunaot {

namespace {

using walk::Action;
using walk::Step;
using Kind = Suspension::Kind;

// What code passes to a stub that suspends it (runtime/AOTSavedFrame.h).
struct SiteWord {
    uint64_t bits;

    uint32_t map() const { return bits & 0x3ffff; }                  // offset among the maps of the function
    uint32_t saved_registers() const { return bits >> 18 & 3; }
    uint32_t promise() const { return bits >> 24 & 0xffff; }         // number of its slot; 0 is rbx
    uint32_t rest() const { return static_cast<uint32_t>(bits >> 56); }

    // The same from the frame of the function: rbx and r15, or how many pairs.
    static uint32_t saved_registers_of(uint32_t registers, bool is_x86)
    {
        if (is_x86)
            return (registers >> 3 & 1) | (registers >> 15 & 1) << 1;
        return static_cast<uint32_t>(std::popcount(registers & 0xffff)) / 2;
    }
};

// One map: a header, then a bit for each slot of 8 bytes that is live, then the same for halves of slots that hold a
// reference to a cell (runtime/AOTSavedFrameMap.h).
struct FrameMap {
    uint32_t values; // place of the first word
    uint32_t value_words;
    uint32_t cell_words;

    uint64_t end() const { return uint64_t { values } + value_words + cell_words; }
};

FrameMap read_map(const Image& image, uint32_t place)
{
    const uint32_t header = image.section_word(Section::FrameMaps, place);
    const bool is_long = header >> 16 & 1;
    if (header >> 17 || (is_long && header & 0xffff))
        fail("the header 0x{:x} of a frame map makes no sense", header);
    if (!is_long)
        return { place + 1, header & 0xff, header >> 8 & 0xff };
    const FrameMap map { place + 3, image.section_word(Section::FrameMaps, uint64_t { place } + 1),
        image.section_word(Section::FrameMaps, uint64_t { place } + 2) };
    constexpr uint32_t most_words = 65536 / 32;
    if (map.value_words > most_words || map.cell_words > 2 * most_words)
        fail("a frame map has {} and {} words", map.value_words, map.cell_words);
    return map;
}

// The maps of all functions stand side by side, and each function has whole ones.
std::vector<bool> starts_of_maps(const Image& image)
{
    const uint64_t words = image.section(Section::FrameMaps).size() / sizeof(uint32_t);
    std::vector<bool> starts(words);
    for (uint64_t place = 0; place < words; place = read_map(image, static_cast<uint32_t>(place)).end())
        starts[place] = true;
    return starts;
}

// Keeps up with a register that code sets to a constant, on ARM64 in parts. False if the step does something else.
bool sets_constant(const Step& step, std::optional<uint64_t>& value)
{
    if (step.action == Action::Constant) {
        value = static_cast<uint64_t>(step.value);
        return true;
    }
    if (step.action == Action::KeepBits && value) {
        value = (*value & ~(uint64_t { 0xffff } << step.shift)) | static_cast<uint64_t>(step.value);
        return true;
    }
    return false;
}

// Stubs that suspend a generator note in it what it waits for (SuspendGenerator in stubs/AOTStubsCoroutines.h).
class SuspendingStubs {
public:
    explicit SuspendingStubs(const Image& image)
        : m_image(image)
        , m_starts(starts_of_shared_code(image))
    {
    }

    // Of a stub that suspends an async generator.
    Kind kind_of(uint32_t stub)
    {
        std::lock_guard lock(m_mutex);
        auto [known, is_new] = m_known.try_emplace(stub, Kind::Unknown);
        if (is_new)
            known->second = read(stub);
        return known->second;
    }

private:
    Kind read(uint32_t stub) const
    {
        // The state of the generator, a boxed integer.
        constexpr uint64_t awaits = 0xfffe000000000004;
        constexpr uint64_t yields_after_await = 0xfffe000000000005;
        constexpr uint64_t yields = 0xfffe000000000006;
        constexpr int64_t offset_of_state = 0x10;
        constexpr uint32_t longest_way = 0x100;
        const uint8_t generator = m_image.is_x86() ? static_cast<uint8_t>(x86::rsi) : uint8_t { 1 };
        const auto behind = std::ranges::upper_bound(m_starts, stub);
        if (behind == m_starts.end())
            return Kind::Unknown;
        // The one that writes no state asks another async generator for a value, for `for await` or `yield*`.
        Kind result = Kind::Await;
        bool is_known = false;
        std::array<std::optional<uint64_t>, walk::most_registers> constants {};
        CodeSteps(m_image).for_each(stub, std::min(*behind, stub + longest_way), [&](const Step& step) {
            if (step.to < constants.size() && sets_constant(step, constants[step.to]))
                return;
            if (is_known || step.action != Action::Store || step.from >= constants.size() || !constants[step.from]
                || step.memory.base != generator || step.memory.displacement != offset_of_state)
                return;
            const uint64_t state = *constants[step.from];
            result = state == awaits                             ? Kind::Await
                : state == yields || state == yields_after_await ? Kind::Yield
                                                                 : Kind::Unknown;
            is_known = true;
        });
        return result;
    }

    const Image& m_image;
    const std::vector<uint32_t> m_starts;
    std::mutex m_mutex;
    std::map<uint32_t, Kind> m_known;
};

uint64_t registers_in_site_word(const Image& image, const FrameRow& frame)
{
    return SiteWord::saved_registers_of(frame.saved_registers, image.is_x86());
}

// Calls found(step, word) for each step of a function; `word` is what the instruction in front of it left in the register
// for the SiteWord, if that was a constant.
template<typename Found>
void walk_with_words(const Image& image, uint32_t start, uint32_t end, Found&& found)
{
    // gprOf(resumeModeRegister), stubs/AOTStubsCoroutines.h
    const uint8_t reg = image.is_x86() ? static_cast<uint8_t>(x86::r10) : static_cast<uint8_t>(arm64::x9);
    std::optional<uint64_t> word;
    CodeSteps(image).for_each(start, end, [&](const Step& step) {
        found(step, word);
        if (step.to != reg || !sets_constant(step, word))
            word.reset();
    });
}

// A call of shared code with a word like those for the stubs that copy a frame away.
struct CallWithWord {
    Suspension suspension; // without a map if the word makes no sense
    uint32_t stub;
};

void find_calls_with_word(const Image& image, const std::vector<bool>& maps, uint32_t unit, const SideTable& table,
    std::vector<CallWithWord>& result)
{
    const FrameRow frame = frame_of(image, table);
    const uint64_t registers = registers_in_site_word(image, frame);
    const uint32_t shared_code_size = image.header().shared_code_size;
    walk_with_words(image, image.function_starts()[unit], image.function_starts()[unit + 1],
        [&](const Step& step, std::optional<uint64_t> bits) {
            if (!bits || step.action != Action::Call || static_cast<uint64_t>(step.value) >= shared_code_size)
                return;
            const SiteWord word { *bits };
            const uint64_t map = uint64_t { table.first_frame_map } + word.map();
            const bool fits = word.saved_registers() == registers && word.promise() <= frame.size * 2u
                && (word.promise() || image.is_x86()) && !word.rest() && word.map() < table.frame_map_words
                && map < maps.size() && maps[map];
            result.push_back({ { .unit = unit, .at = step.at, .map = fits ? static_cast<uint32_t>(map) : none },
                static_cast<uint32_t>(step.value) });
        });
}

// Whether the code there makes a frame.
bool is_entry(const Image& image, uint64_t at, uint32_t end)
{
    constexpr uint32_t push_rbp_and_move = 0xe5894855;
    constexpr uint64_t save_fp_and_lr_and_move = 0x910003fda9bf7bfd;
    if (at >= end || end - at < 8)
        return false;
    return image.is_x86() ? load_from<uint32_t>(image.code(), at) == push_rbp_and_move
                          : load_from<uint64_t>(image.code(), at) == save_fp_and_lr_and_move;
}

struct Generator {
    std::vector<Suspension> suspensions;
    uint32_t first_entry { none }; // for the first next(); the function itself only makes the generator
};

// Most generators keep what they need later in an object, SavedFrame. For each `yield` they have a way in of its own that
// begins like a function, and they leave its address in the object. A plain generator then returns, an async one calls a
// stub. Nothing if not all ways in are understood.
std::optional<Generator> read_generator(
    const Image& image, SuspendingStubs& stubs, uint32_t unit, const SideTable& table, bool is_async)
{
    constexpr int64_t offset_of_entry = 0x20; // of SavedFrame
    const uint32_t start = image.function_starts()[unit];
    const uint32_t end = image.function_starts()[unit + 1];
    const uint64_t word_of_unit = registers_in_site_word(image, frame_of(image, table)) << 18;
    Generator result;
    std::set<uint32_t> entries;
    std::set<uint32_t> known;
    // The address of a way in, on the way to the object.
    uint8_t reg = walk::no_register;
    uint64_t target = 0;
    bool is_stored = false;
    auto finish = [&] {
        known.insert(static_cast<uint32_t>(target));
        reg = walk::no_register;
        is_stored = false;
        return static_cast<uint32_t>(target);
    };
    auto leave = [&](const Step& step, Kind kind) {
        result.suspensions.push_back({ .unit = unit, .at = step.at, .kind = kind, .entry = finish() });
    };
    walk_with_words(image, start, end, [&](const Step& step, std::optional<uint64_t> word) {
        if (step.at != start && is_entry(image, step.at, end))
            entries.insert(step.at);
        const bool has_address = reg != walk::no_register && target > start && is_entry(image, target, end);
        if (step.action == Action::Address && step.memory.is_place) {
            reg = step.to;
            target = static_cast<uint64_t>(step.memory.displacement);
            is_stored = false;
        } else if (step.action == Action::Address && !is_stored && step.to == reg && step.memory.base == reg
            && step.memory.index == walk::no_register)
            target += static_cast<uint64_t>(step.memory.displacement); // the pages of an address on ARM64
        else if (step.action == Action::Store && has_address && step.from == reg && step.memory.displacement == offset_of_entry)
            is_stored = true;
        else if (step.action == Action::Call && has_address) {
            if (!is_stored && result.first_entry == none)
                result.first_entry = finish();
            else if (is_stored && is_async && word == word_of_unit)
                leave(step, stubs.kind_of(static_cast<uint32_t>(step.value)));
        } else if (step.action == Action::Return && is_stored && !is_async)
            leave(step, Kind::Yield);
    });
    if (known != entries || entries.size() != result.suspensions.size() + 1)
        return std::nullopt;
    return result;
}

} // namespace

Suspensions::Suspensions(const Image& image, const Functions& functions)
    : m_image(image)
{
    struct Found {
        std::vector<CallWithWord> calls;
        std::vector<Suspension> suspensions;
        std::vector<std::pair<uint32_t, uint32_t>> starts;
        size_t unclear { 0 };
    };
    const std::vector<bool> maps = starts_of_maps(image);
    const SideTableReader tables(image);
    SuspendingStubs stubs(image);
    auto kind_of
        = [&](uint32_t unit) { return unit < functions.units().size() ? functions.units()[unit].kind : FunctionKind {}; };
    std::array<Found, max_workers> found;
    parallel_for(tables.count(), [&](size_t first, size_t last, unsigned worker) {
        SideTable table;
        Found& result = found[worker];
        for (auto unit = static_cast<uint32_t>(first); unit < last; ++unit) {
            try {
                tables.read(unit, table, SideTableReader::Parts::Head);
                if (table.frame == none)
                    continue;
                if (table.frame_map_words) {
                    find_calls_with_word(image, maps, unit, table, result.calls);
                    continue;
                }
                const FunctionKind kind = kind_of(unit);
                if (!kind.is_generator() || functions.units()[unit].role != Role::CoroutineBody)
                    continue;
                if (std::optional<Generator> generator = read_generator(image, stubs, unit, table, kind.is_async())) {
                    result.suspensions.insert(result.suspensions.end(), generator->suspensions.begin(), generator->suspensions.end());
                    result.starts.emplace_back(unit, generator->first_entry);
                } else
                    ++result.unclear;
            } catch (const FormatError&) {
                continue; // SideTables tells about it
            }
        }
    });

    // The image does not name the stubs that copy a frame. They are the ones that get a SiteWord from everybody.
    std::set<uint32_t> others;
    for (const Found& part : found) {
        for (const CallWithWord& call : part.calls) {
            if (call.suspension.map == none)
                others.insert(call.stub);
        }
    }
    size_t unclear = 0;
    for (const Found& part : found) {
        for (const CallWithWord& call : part.calls) {
            if (others.contains(call.stub))
                continue;
            Suspension& next = m_all.emplace_back(call.suspension);
            const FunctionKind kind = kind_of(next.unit);
            if (kind.is_async())
                next.kind = kind.is_generator() ? stubs.kind_of(call.stub) : Kind::Await;
            else if (kind.is_generator())
                next.kind = Kind::Yield;
        }
        m_all.insert(m_all.end(), part.suspensions.begin(), part.suspensions.end());
        m_starts.insert(m_starts.end(), part.starts.begin(), part.starts.end());
        unclear += part.unclear;
    }
    std::ranges::sort(m_all, {}, [](const Suspension& suspension) { return std::pair(suspension.unit, suspension.at); });
    if (unclear)
        m_warnings.push_back(std::format("cannot tell where {} generators go on", unclear));
}

namespace {

std::string_view text_of(Kind kind)
{
    return kind == Kind::Await ? "await" : kind == Kind::Yield ? "yield" : "await or yield";
}

} // namespace

std::string Suspensions::describe(uint32_t unit) const
{
    constexpr uint32_t most = 8;
    const auto [first, last] = std::ranges::equal_range(m_all, unit, {}, &Suspension::unit);
    const uint32_t start = unit + 1 < m_image.function_starts().size() ? m_image.function_starts()[unit] : 0;
    std::string result;
    auto list = [&](std::string_view what, const std::vector<uint32_t>& places) {
        if (places.empty())
            return;
        result += std::format("{}{} at ", result.empty() ? "" : "\n", what);
        for (size_t index = 0; index < std::min<size_t>(places.size(), most); ++index)
            result += std::format("{}+0x{:x}", index ? ", " : "", places[index] - start);
        if (places.size() > most)
            result += std::format(" and {} more", places.size() - most);
    };
    std::vector<uint32_t> entries;
    if (auto known = std::ranges::lower_bound(m_starts, unit, {}, &std::pair<uint32_t, uint32_t>::first);
        known != m_starts.end() && known->first == unit)
        entries.push_back(known->second);
    for (Kind kind : { Kind::Await, Kind::Yield, Kind::Unknown }) {
        std::vector<uint32_t> places;
        for (auto next = first; next != last; ++next) {
            if (next->kind == kind)
                places.push_back(next->at);
        }
        list(text_of(kind), places);
    }
    for (auto next = first; next != last; ++next) {
        if (next->entry != none)
            entries.push_back(next->entry);
    }
    // A decompiler stops at the first return: nothing in the code leads to these.
    list("next() goes on", entries);
    return result;
}

std::string Suspensions::kept_values(const Suspension& suspension) const
{
    constexpr size_t most = 6;
    const FrameMap map = read_map(m_image, suspension.map);
    std::string live;
    size_t count = 0;
    auto add = [&](uint32_t first_word, uint32_t words, unsigned size) {
        for (uint32_t word = 0; word < words; ++word) {
            const uint32_t bits = m_image.section_word(Section::FrameMaps, uint64_t { first_word } + word);
            if (!bits || count >= most) {
                count += static_cast<size_t>(std::popcount(bits));
                continue;
            }
            for (unsigned bit = 0; bit < 32; ++bit) {
                if (!(bits >> bit & 1) || ++count > most)
                    continue;
                const uint64_t slot = (uint64_t { word } * 32 + bit) * size;
                live += live.empty() ? "" : " ";
                live += slot ? std::format("{}-{:X}h", m_image.is_x86() ? "rbp" : "x29", slot) : std::string("rbx");
            }
        }
    };
    add(map.values, map.value_words, 8);
    add(map.values + map.value_words, map.cell_words, 4);
    return count > most ? live + std::format(" and {} more", count - most) : live;
}

void Suspensions::annotate(Annotations& notes) const
{
    const std::span<const uint32_t> starts = m_image.function_starts();
    for (const Suspension& suspension : m_all) {
        const uint32_t start = starts[suspension.unit];
        std::string text(text_of(suspension.kind));
        if (suspension.map != none) {
            if (const std::string values = kept_values(suspension); !values.empty())
                text += ", keeps " + values;
        }
        if (suspension.entry != none) {
            notes.comment(m_image.place_of_code(suspension.entry), Topic::Control,
                std::format("goes on here after the {} at +0x{:x}", text, suspension.at - start));
            text += std::format(", goes on at +0x{:x}", suspension.entry - start);
        }
        notes.comment(m_image.place_of_code(suspension.at), Topic::Control, std::move(text));
    }
    for (auto [unit, entry] : m_starts)
        notes.comment(m_image.place_of_code(entry), Topic::Control, "the first next() starts here");
}

} // namespace bunaot

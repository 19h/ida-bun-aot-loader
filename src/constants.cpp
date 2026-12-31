#include "constants.hpp"

#include "arm64.hpp"
#include "numbers.hpp"
#include "x86.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <iterator>
#include <map>
#include <unordered_set>

namespace bunaot {

namespace {

constexpr uint32_t size_of_declined_wasm_module = 24;

uint8_t use_by(const x86::Instruction& instruction)
{
    using x86::Instruction;
    if (instruction.map == x86::Map::OneByte) {
        if (instruction.is(0x8d))
            return PlaceUse::address;
        if (!instruction.is_wide)
            return 0;
        return instruction.is(0x8b)                        ? PlaceUse::loaded
            : instruction.is(0x3b) || instruction.is(0x39) ? PlaceUse::compared
                                                           : PlaceUse::word;
    }
    if (instruction.map != x86::Map::TwoByte)
        return 0;
    if (instruction.prefixes & Instruction::repne) {
        switch (instruction.opcode) {
        case 0x10: case 0x51: case 0x58: case 0x59: case 0x5c: case 0x5d: case 0x5e: case 0x5f: return PlaceUse::number;
        }
    }
    bool is_comparison
        = (instruction.opcode == 0x2e || instruction.opcode == 0x2f) && instruction.prefixes & Instruction::operand_size;
    return is_comparison ? PlaceUse::number : 0;
}

bool is_printable(uint32_t character)
{
    return (character >= 0x20 && character != 0x7f)
        || (character >= 9 && character <= 13 && character != 11 && character != 12);
}

// Eight bytes that end with the text or lie in it, of characters of one or two bytes. One character says nothing.
std::optional<std::string> text_of_word(uint64_t value)
{
    std::string text;
    unsigned length = 8 - static_cast<unsigned>(std::countl_zero(value)) / 8;
    bool is_text = length > 1;
    for (unsigned index = 0; index < length && is_text; ++index) {
        uint8_t byte = value >> index * 8 & 0xff;
        is_text = byte < 0x80 && is_printable(byte);
        text += static_cast<char>(byte);
    }
    if (is_text)
        return text;
    text.clear();
    length = 4 - static_cast<unsigned>(std::countl_zero(value)) / 16;
    is_text = length > 1;
    for (unsigned index = 0; index < length && is_text; ++index) {
        uint16_t unit = value >> index * 16 & 0xffff;
        is_text = unit < 0x3000 && is_printable(unit);
        append_utf8(text, unit);
    }
    return is_text ? std::optional(text) : std::nullopt;
}

struct StringSwitch {
    std::vector<std::optional<std::string>> cases; // nothing for a number that no text leads to
    uint32_t size;
};

// stubs/AOTStringSwitchTable.h. There is nothing that says "table", so everything that build() does is checked.
std::optional<StringSwitch> read_string_switch(std::span<const uint8_t> bytes)
{
    if (bytes.size() < 5 || !bytes[0])
        return std::nullopt;
    const uint32_t count = bytes[0];
    const uint32_t buckets = count <= 4 ? 1 : std::bit_ceil(count) / 2;
    size_t at = 2 + 2 * size_t { buckets };
    if (bytes[1] != buckets - 1 || at >= bytes.size() || bytes[at] > count)
        return std::nullopt;
    StringSwitch result { std::vector<std::optional<std::string>>(count), 0 };
    if (uint8_t number_of_empty = bytes[at++]; number_of_empty < count)
        result.cases[number_of_empty] = "";
    bool has_text = false;
    for (uint32_t bucket = 0; bucket < buckets; ++bucket) {
        uint32_t distance = bytes[2 + 2 * bucket] | bytes[3 + 2 * bucket] << 8;
        if (!distance)
            continue;
        if (distance != at)
            return std::nullopt;
        int previous = -1;
        for (;;) {
            if (at >= bytes.size())
                return std::nullopt;
            const size_t length = bytes[at++];
            if (!length)
                break;
            if (bytes.size() - at < length + 1)
                return std::nullopt;
            const uint8_t number = bytes[at++];
            std::span<const uint8_t> characters = bytes.subspan(at, length);
            uint32_t hash = (uint32_t { characters.front() } << 2 ^ characters.back()) + static_cast<uint32_t>(length);
            if (number <= previous || number >= count || result.cases[number] || (hash & (buckets - 1)) != bucket)
                return std::nullopt;
            std::string text;
            for (uint8_t character : characters)
                append_utf8(text, character);
            result.cases[number] = std::move(text);
            previous = number;
            at += length;
        }
        if (previous < 0)
            return std::nullopt;
        has_text = true;
    }
    result.size = static_cast<uint32_t>(at);
    return has_text ? std::optional(std::move(result)) : std::nullopt;
}

bool is_boxed_integer(uint64_t value) { return value >> 32 == 0xfffe0000; }

// A boxed double has 2^49 added to its bits. Code compares a value with the double next to the comparison with the
// integer, so only whole numbers and infinities are sure; other bits that are compared are limits of a range.
bool is_boxed_double_for_comparison(uint64_t value)
{
    double number = std::bit_cast<double>(value - (1ull << 49));
    return std::isinf(number) || (std::abs(number) <= 0x1p31 && number == std::trunc(number));
}

// As a double that is not boxed the bits are a NaN, but not the only one that programs have.
bool is_boxed_infinity(uint64_t value) { return std::isinf(std::bit_cast<double>(value - (1ull << 49))); }

// Numbers of a program are neither tiny nor huge; the bits of a mask are.
bool is_usual(double number)
{
    double size = std::abs(number);
    return !number || std::isinf(number) || (size > 1e-30 && size < 1e30);
}

} // namespace

std::optional<uint32_t> address_of_pair(const Image& image, uint32_t at)
{
    std::span<const uint8_t> code = image.code();
    if (at % 4 || uint64_t { at } + 8 > code.size())
        return std::nullopt;
    uint32_t page = load_from<uint32_t>(code, at);
    uint32_t add = load_from<uint32_t>(code, uint64_t { at } + 4);
    // adrp x, page; add x, x, #offset
    if ((page & 0x9f000000) != 0x90000000 || (add & 0xffc003ff) != (0x91000000 | (page & 31) * 33))
        return std::nullopt;
    int64_t distance = static_cast<int32_t>((page >> 5 & 0x7ffff) << 13 | (page >> 29 & 3) << 11) >> 11;
    // The start of an image is the start of a page.
    int64_t place
        = (static_cast<int64_t>(image.place_of_code(at)) & ~int64_t { 0xfff }) + distance * 4096 + (add >> 10 & 0xfff);
    int64_t target = place - static_cast<int64_t>(image.place_of_code(0));
    return target >= 0 && target < static_cast<int64_t>(code.size()) ? std::optional(static_cast<uint32_t>(target))
                                                                     : std::nullopt;
}

void collect_uses(const Image& image, uint32_t start, uint32_t end, uint32_t first, uint32_t last, std::vector<PlaceUse>& found)
{
    std::span<const uint8_t> code = image.code().first(end);
    if (image.is_x86()) {
        x86::Instruction instruction;
        for (uint32_t at = start; at < end; at += instruction.length) {
            if (!x86::decode(code.subspan(at), instruction)) {
                instruction.length = 1;
                continue;
            }
            if (!instruction.is_rip_relative)
                continue;
            uint64_t target = instruction.address(at);
            if (target >= first && target < last)
                found.push_back({ static_cast<uint32_t>(target), at, use_by(instruction) });
        }
        return;
    }
    const int64_t code_base = static_cast<int64_t>(image.place_of_code(0));
    for (uint64_t at = round_up(start, 4); at + 4 <= end; at += 4) {
        const uint32_t word = load_from<uint32_t>(code, at);
        const arm64::Instruction instruction = arm64::decode(word);
        if (instruction.operation == arm64::Operation::LoadLiteral) {
            const int64_t target = static_cast<int64_t>(at) + instruction.immediate;
            if (target >= first && target < last) {
                const uint8_t use = instruction.is_vector
                    ? (instruction.size >= 16 ? PlaceUse::word : PlaceUse::number)
                    : (instruction.size == 8 ? PlaceUse::number : PlaceUse::loaded);
                found.push_back({ static_cast<uint32_t>(target), static_cast<uint32_t>(at), use });
            }
            continue;
        }
        if (instruction.operation == arm64::Operation::AddressOfPage && at + 8 <= end) {
            const arm64::Instruction next = arm64::decode(load_from<uint32_t>(code, at + 4));
            if (next.operation == arm64::Operation::Load && next.first == instruction.destination
                && next.index == arm64::no_register && !next.is_pair && next.second == arm64::no_register) {
                const int64_t page = (static_cast<int64_t>(image.place_of_code(static_cast<uint32_t>(at))) & ~int64_t { 0xfff })
                    + instruction.immediate;
                const int64_t target = page + next.immediate - code_base;
                if (target >= first && target < last) {
                    const uint8_t use = next.is_vector
                        ? (next.size >= 16 ? PlaceUse::word : PlaceUse::number)
                        : PlaceUse::loaded;
                    found.push_back({ static_cast<uint32_t>(target), static_cast<uint32_t>(at), use });
                }
            }
            continue;
        }
        std::optional<uint32_t> target = address_of_pair(image, static_cast<uint32_t>(at));
        if (!target || *target < first || *target >= last)
            continue;
        // ldur d, [x] of the register that the pair sets
        uint32_t load = at + 12 <= end ? load_from<uint32_t>(code, at + 8) : 0;
        bool is_double = (load & 0xffffffe0) == (0xfc400000 | (load_from<uint32_t>(code, at) & 31) << 5);
        found.push_back(
            { *target, static_cast<uint32_t>(at), static_cast<uint8_t>(is_double ? PlaceUse::number : PlaceUse::address) });
    }
}

std::vector<PlaceUse> uses_in_functions(const Image& image, uint32_t first, uint32_t last)
{
    std::span<const uint32_t> starts = image.function_starts();
    std::vector<PlaceUse> uses;
    if (starts.empty())
        return uses;
    collect_uses(image, 0, starts.front(), first, last, uses);
    std::vector<std::vector<PlaceUse>> found(max_workers);
    parallel_for(starts.size() - 1, [&](size_t from, size_t to, unsigned worker) {
        for (size_t function = from; function < to; ++function)
            collect_uses(image, starts[function], starts[function + 1], first, last, found[worker]);
    });
    for (const std::vector<PlaceUse>& part : found)
        uses.insert(uses.end(), part.begin(), part.end());
    std::ranges::sort(uses, {}, [](const PlaceUse& use) { return std::pair(use.place, use.at); });
    return uses;
}

uint32_t end_without_padding(const Image& image, uint32_t start, uint32_t end)
{
    std::span<const uint8_t> code = image.code().first(end);
    if (image.is_x86()) {
        while (end > start + 1 && code[end - 1] == 0xf4)
            --end;
        return end;
    }
    auto is_breakpoint = [&](uint32_t at) { return (load_from<uint32_t>(code, at) & 0xffe0001f) == 0xd4200000; };
    while (end >= start + 8 && is_breakpoint(end - 4))
        end -= 4;
    return end;
}

Constants::Constants(const Image& image)
    : m_image(image)
{
    try {
        find_constants();
    } catch (const FormatError& error) {
        m_warnings.push_back(std::format("cannot read the constants: {}", error.what()));
    }
}

// image/AOTConstantPool.cpp sorts the constants by alignment, size and content and puts the jump tables behind them, in
// the order of the functions. Nothing lists them.
void Constants::find_constants()
{
    const Header& header = m_image.header();
    std::span<const uint32_t> starts = m_image.function_starts();
    if (!header.constants.size || starts.empty())
        return;
    const uint32_t end = header.constants.offset + header.constants.size;
    // The bits of sets of shapes come first; they belong to the program tables.
    const uint64_t size_of_sets = uint64_t { 8 } * m_image.table("shapeSetBits").count;
    const uint32_t first = static_cast<uint32_t>(std::min<uint64_t>(header.constants.offset + size_of_sets, end));

    struct Used {
        uint32_t start;
        uint32_t at;
        uint8_t uses;
    };
    std::vector<Used> used;
    for (const PlaceUse& use : uses_in_functions(m_image, first, end)) {
        if (used.empty() || used.back().start != use.place)
            used.push_back({ use.place, use.at, 0 });
        used.back().uses |= use.use;
    }

    std::span<const uint8_t> code = m_image.code();
    auto end_of = [&](size_t index) { return index + 1 < used.size() ? used[index + 1].start : end; };
    // From the end on: a table of distances from itself to places in the function that uses it.
    size_t first_table = used.size();
    while (first_table) {
        const Used& table = used[first_table - 1];
        auto function = std::ranges::upper_bound(starts, table.at);
        if (table.start % 4 || !(table.uses & PlaceUse::address) || function == starts.begin() || function == starts.end())
            break;
        uint32_t size = 0;
        const uint32_t limit = end_of(first_table - 1) - table.start;
        while (limit - size >= 4) {
            int64_t target = int64_t { table.start } + load_from<int32_t>(code, uint64_t { table.start } + size);
            if (target < *std::prev(function) || target >= *function)
                break;
            size += 4;
        }
        if (size < 8 || limit - size >= 4)
            break;
        --first_table;
    }

    for (size_t index = 0; index < used.size(); ++index) {
        const Used& entry = used[index];
        Constant constant { entry.start, end_of(index) - entry.start, Kind::Unknown };
        std::span<const uint8_t> bytes = code.subspan(constant.start, constant.size);
        if (index >= first_table) {
            constant.kind = Kind::JumpTable;
            constant.size -= constant.size % 4;
        } else if (entry.uses & ~PlaceUse::address && bytes.size() >= 8) {
            constant.size = 8;
            uint64_t value = load_from<uint64_t>(bytes, 0);
            const bool can_be_boxed_double = value >> 48 >= 2 && value >> 48 <= 0xfffc;
            if (entry.uses & PlaceUse::number)
                constant.kind = Kind::Double;
            else if (is_boxed_integer(value))
                constant.kind = Kind::Value;
            else if (text_of_word(value))
                constant.kind = Kind::Text;
            else if (can_be_boxed_double && entry.uses & PlaceUse::compared && is_boxed_double_for_comparison(value))
                constant.kind = Kind::Value;
            else if (entry.uses == PlaceUse::loaded && is_boxed_infinity(value))
                constant.kind = Kind::Value;
            else if (can_be_boxed_double && entry.uses == PlaceUse::loaded
                && is_usual(std::bit_cast<double>(value - (1ull << 49))))
                constant.kind = Kind::ValueOrDouble;
            else
                constant.kind = Kind::Word;
        } else if (entry.uses & PlaceUse::address) {
            // The next one can start behind some padding.
            std::optional<StringSwitch> table = read_string_switch(bytes);
            if (table && constant.size - table->size < 16) {
                constant.kind = Kind::StringSwitch;
                constant.size = table->size;
            }
        }
        m_constants.push_back(constant);
    }
}

const Constants::Constant* Constants::find(uint32_t code_offset) const
{
    auto found = std::ranges::lower_bound(m_constants, code_offset, {}, &Constant::start);
    return found != m_constants.end() && found->start == code_offset ? &*found : nullptr;
}

std::optional<std::vector<std::string>> Constants::string_switch(uint32_t code_offset) const
{
    const Constant* constant = find(code_offset);
    if (!constant || constant->kind != Kind::StringSwitch)
        return std::nullopt;
    std::optional<StringSwitch> table = read_string_switch(m_image.code().subspan(constant->start, constant->size));
    if (!table)
        return std::nullopt;
    std::vector<std::string> cases;
    for (std::optional<std::string>& text : table->cases)
        cases.push_back(std::move(text).value_or(""));
    return cases;
}

std::optional<std::string> Constants::text(uint32_t code_offset) const
{
    const Constant* constant = find(code_offset);
    if (!constant || constant->kind != Kind::Text)
        return std::nullopt;
    return text_of_word(load_from<uint64_t>(m_image.code(), code_offset));
}

std::optional<std::string> Constants::describe(uint32_t code_offset) const
{
    const Constant* constant = find(code_offset);
    if (!constant)
        return std::nullopt;
    switch (constant->kind) {
    case Kind::Text:
        return quoted(text(code_offset).value_or(""));
    case Kind::Double:
        return text_of_double(load_from<double>(m_image.code(), code_offset));
    case Kind::Value:
        return text_of_value(load_from<uint64_t>(m_image.code(), code_offset));
    default:
        return std::nullopt;
    }
}

// ---- Native calls (image/AOTFFIStubs.cpp) ------------------------------------

struct Constants::NativeCalls {
    static constexpr uint32_t size_of_directory = 16;

    uint32_t directory; // code offset; the entries of callbacks follow, everything counts from Header::ffi_code
    uint32_t invoke;
    uint32_t context;
    uint32_t context_size;
    std::vector<uint32_t> entries;
};

// The directory lies behind the constants and ends the image.
std::optional<Constants::NativeCalls> Constants::read_native_calls() const
{
    const Header& header = m_image.header();
    const uint32_t size = header.ffi_code.size;
    if (!size)
        return std::nullopt;
    const uint64_t place = round_up(uint64_t { header.constants.offset } + header.constants.size, 4);
    std::span<const uint8_t> code = m_image.code();
    auto word = [&](uint64_t index) { return load_from<uint32_t>(code, place + index * 4); };
    NativeCalls calls { static_cast<uint32_t>(place), word(0), word(1), word(2), {} };
    const uint32_t count = word(3);
    if (place + NativeCalls::size_of_directory + uint64_t { count } * 4 != code.size() || calls.invoke >= calls.context
        || uint64_t { calls.context } + calls.context_size != size)
        fail("the directory of the native calls does not agree with their code");
    for (uint32_t index = 0; index < count; ++index) {
        uint32_t entry = word(4 + uint64_t { index });
        if (entry >= calls.context || entry <= (index ? calls.entries.back() : calls.invoke))
            fail("callback {} starts at 0x{:x}", index, entry);
        calls.entries.push_back(entry);
    }
    return calls;
}

void Constants::add_native_calls(std::vector<CodeItem>& items) const
{
    std::optional<NativeCalls> calls = read_native_calls();
    if (!calls)
        return;
    const uint32_t base = m_image.header().ffi_code.offset;
    auto add = [&](uint32_t start, uint32_t end, uint32_t index, std::string name, std::string comment) {
        items.push_back({ .code_start = base + start, .code_end = end_without_padding(m_image, base + start, base + end), .index = index,
            .kind = ItemKind::FFI, .name = std::move(name), .comment = std::move(comment), .folder = "ffi" });
    };
    const std::vector<uint32_t>& entries = calls->entries;
    add(calls->invoke, entries.empty() ? calls->context : entries.front(), none, "ffi_invoke",
        "calls a native function for bun:ffi");
    if (entries.empty())
        return;
    // Each entry loads its number and jumps to what follows the last one.
    std::optional<uint32_t> common = target_of_jump(entries.back(), calls->context);
    for (uint32_t index = 0; index < entries.size(); ++index) {
        uint32_t end = index + 1 < entries.size() ? entries[index + 1] : common.value_or(calls->context);
        add(entries[index], end, index, std::format("ffi_callback_{}", index), "");
    }
    if (common)
        add(*common, calls->context, none, "ffi_callback_common", "runs the JSCallback whose number is in the first register");
}

// Of the first jump in a part of the code for native calls, if it leads to a place behind it in there.
std::optional<uint32_t> Constants::target_of_jump(uint32_t start, uint32_t end) const
{
    const uint32_t base = m_image.header().ffi_code.offset;
    std::span<const uint8_t> code = m_image.code().subspan(base, end);
    for (uint32_t at = start; at < end;) {
        uint64_t target = 0;
        if (m_image.is_x86()) {
            x86::Instruction instruction;
            if (!x86::decode(code.subspan(at), instruction))
                return std::nullopt;
            if (instruction.is_jump())
                target = instruction.target(at);
            at += instruction.length;
        } else {
            uint32_t word = load_from<uint32_t>(code, at);
            if (word >> 26 == 5) // b
                target = at + static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(word << 6) >> 4));
            at += 4;
        }
        if (target)
            return target >= at && target < end ? std::optional(static_cast<uint32_t>(target)) : std::nullopt;
    }
    return std::nullopt;
}

// ---- WebAssembly (image/AOTWasmInterface.h) ------------------------------------

namespace {

struct WasmDirectory {
    uint32_t modules;
    uint32_t declined_modules;
    uint32_t catch_runway;
    uint32_t fault_without_frame;
};

struct WasmModule {
    std::array<uint8_t, 20> digest;
    uint32_t source_size;
    uint32_t function_count;
    uint32_t import_count;
    std::array<uint32_t, 2> functions; // checking, trapping; places in the section, like all below
    uint32_t handlers;
    uint32_t import_stubs;
    uint32_t js_import_stubs;
    uint32_t saved_registers;
    uint32_t js_entry_count;
    uint32_t js_entries;
    uint32_t uses_vectors;
    uint32_t frameless_ranges;
    uint32_t frameless_range_count;
    uint32_t unused;
};
static_assert(sizeof(WasmModule) == 80);

struct WasmFunction {
    uint32_t entry;
    uint32_t size;
    uint32_t first_handler;
    uint32_t handler_count;
    uint16_t saved_registers;
    uint8_t uses_vectors;
    uint8_t unused;
};
static_assert(sizeof(WasmFunction) == 20);

struct WasmHandler {
    uint32_t type;
    uint32_t start;
    uint32_t end;
    uint32_t try_depth;
    uint32_t index_or_target;
    uint32_t code;
};
static_assert(sizeof(WasmHandler) == 24);

struct WasmEntry {
    uint32_t type;
    uint32_t code;
};

template<typename T>
T element_of(const Image& image, uint32_t start, uint64_t index)
{
    return image.load<T>(image.section_offset(Section::WebAssemblyDirectory, start + index * sizeof(T), sizeof(T)));
}

// Each module has rows of its own for all that it lists, so that the section bounds the work on hostile numbers.
std::vector<WasmModule> read_wasm_modules(const Image& image, uint32_t count)
{
    std::vector<WasmModule> modules;
    uint64_t size = 0;
    for (uint32_t index = 0; index < count; ++index) {
        const WasmModule& module = modules.emplace_back(element_of<WasmModule>(image, sizeof(WasmDirectory), index));
        const unsigned lists = module.functions[0] == module.functions[1] ? 1 : module.functions.size();
        size += uint64_t { module.function_count } * lists * sizeof(WasmFunction)
            + uint64_t { module.import_count } * 2 * sizeof(uint32_t)
            + uint64_t { module.js_entry_count } * sizeof(WasmEntry);
        if (size > image.section(Section::WebAssemblyDirectory).size())
            fail("the WebAssembly modules list more than their section can hold");
    }
    return modules;
}

} // namespace

void Constants::add_wasm(std::vector<CodeItem>& items) const
{
    const Range& part = m_image.header().wasm_code;
    if (!part.size || !m_image.header().section(Section::WebAssemblyDirectory).size)
        return;
    auto directory = element_of<WasmDirectory>(m_image, 0, 0);
    std::map<uint32_t, CodeItem> found; // by place, because modules and flavors can share code
    auto add = [&](uint32_t start, uint32_t size, uint32_t index, std::string name, std::string comment = {}) {
        if (start >= part.size || size > part.size - start)
            fail("WebAssembly code {} is at 0x{:x}", name, start);
        found.try_emplace(start, CodeItem { .code_start = part.offset + start, .code_end = size ? part.offset + start + size : 0, .index = index,
            .kind = ItemKind::WebAssembly, .name = std::move(name), .comment = std::move(comment), .folder = "wasm" });
    };
    // There are four stubs in this order; the second one is in no list (AOTWasmInterface.h: ImageStub).
    add(0, 0, none, "wasm_throw_exception");
    add(directory.catch_runway, 0, none, "wasm_catch_runway");
    add(directory.fault_without_frame, 0, none, "wasm_fault_without_frame");
    const std::vector<WasmModule> modules = read_wasm_modules(m_image, directory.modules);
    for (uint32_t number = 0; number < modules.size(); ++number) {
        const WasmModule& module = modules[number];
        for (uint32_t flavor = 0; flavor < module.functions.size(); ++flavor) {
            if (flavor && module.functions[1] == module.functions[0])
                continue;
            for (uint32_t index = 0; index < module.function_count; ++index) {
                auto function = element_of<WasmFunction>(m_image, module.functions[flavor], index);
                uint64_t number_in_module = uint64_t { module.import_count } + index;
                add(function.entry, function.size, index,
                    std::format("wasm{}_func{}{}", number, number_in_module, flavor ? "_trapping" : ""),
                    std::format("function {} of WebAssembly module {}", number_in_module, number));
            }
        }
        for (uint32_t index = 0; index < module.import_count; ++index) {
            add(element_of<uint32_t>(m_image, module.import_stubs, index), 0, index,
                std::format("wasm{}_import{}", number, index));
            add(element_of<uint32_t>(m_image, module.js_import_stubs, index), 0, index,
                std::format("wasm{}_js_import{}", number, index));
        }
        for (uint32_t index = 0; index < module.js_entry_count; ++index) {
            auto entry = element_of<WasmEntry>(m_image, module.js_entries, index);
            add(entry.code, 0, index, std::format("wasm{}_js_entry{}", number, index),
                std::format("calls functions of type {} from JavaScript", entry.type));
        }
    }
    for (auto next = found.begin(); next != found.end();) {
        CodeItem& item = next->second;
        ++next;
        if (!item.code_end)
            item.code_end = end_without_padding(m_image, item.code_start, next != found.end() ? next->second.code_start : part.offset + part.size);
        items.push_back(std::move(item));
    }
}

void Constants::annotate_wasm(Annotations& notes) const
{
    const Range& section = m_image.header().section(Section::WebAssemblyDirectory);
    if (!section.size)
        return;
    auto directory = element_of<WasmDirectory>(m_image, 0, 0);
    auto add = [&](std::string_view type, uint64_t offset, uint32_t count, uint32_t size) {
        if (count)
            notes.data.push_back(
                { m_image.section_offset(Section::WebAssemblyDirectory, offset, uint64_t { count } * size), type, count });
    };
    add("AOTWasmDirectory", 0, 1, sizeof(WasmDirectory));
    add("AOTWasmModule", sizeof(WasmDirectory), directory.modules, sizeof(WasmModule));
    add("AOTWasmDeclinedModule", sizeof(WasmDirectory) + uint64_t { directory.modules } * sizeof(WasmModule),
        directory.declined_modules, size_of_declined_wasm_module);
    const std::vector<WasmModule> modules = read_wasm_modules(m_image, directory.modules);
    for (uint32_t number = 0; number < modules.size(); ++number) {
        const WasmModule& module = modules[number];
        std::string digest;
        for (uint8_t byte : module.digest)
            digest += std::format("{:02x}", byte);
        notes.lines.push_back({ section.offset + sizeof(WasmDirectory) + uint64_t { number } * sizeof(WasmModule),
            std::format("WebAssembly module {}: {} bytes, SHA-1 {}", number, module.source_size, digest) });

        uint32_t handlers = 0;
        uint32_t saved_registers = 0;
        for (uint32_t index = 0; index < module.function_count; ++index) {
            for (uint32_t functions : module.functions) {
                auto function = element_of<WasmFunction>(m_image, functions, index);
                if (function.handler_count)
                    handlers = std::max(handlers, function.first_handler + function.handler_count);
                saved_registers = std::max<uint32_t>(saved_registers, function.saved_registers + 1);
            }
        }
        for (uint32_t functions : module.functions)
            add("AOTWasmFunction", functions, module.function_count, sizeof(WasmFunction));
        add("AOTWasmHandler", module.handlers, handlers, sizeof(WasmHandler));
        add("dword", module.import_stubs, module.import_count, 4);
        add("dword", module.js_import_stubs, module.import_count, 4);
        add("AOTWasmSavedRegisters", module.saved_registers, saved_registers, 16);
        add("AOTWasmJSEntrypoint", module.js_entries, module.js_entry_count, sizeof(WasmEntry));
        add("AOTWasmFramelessRange", module.frameless_ranges, module.frameless_range_count, 8);
    }
}

// ---- Coded texts (image/AOTCodedTexts.cpp) -------------------------------------

// Names and other texts that code does not load are packed in groups of eight, so that nobody finds them in the image.
// The word that says where a group starts gets its texts. All other strings are there as they are.
void Constants::annotate_coded_texts(
    Annotations& notes, Section section, uint64_t start, uint32_t count, std::string_view what, uint64_t first_number) const
{
    constexpr uint32_t code_tables = 41;
    constexpr uint32_t texts_in_group = 8;
    constexpr size_t longest_text = 48;
    std::span<const uint8_t> bytes = m_image.section(section);
    if (!count || start >= bytes.size())
        return;
    std::span<const uint8_t> codes = bytes.subspan(start);
    const uint64_t index = load_from<uint32_t>(codes, code_tables * 4) >> 6;
    const uint32_t groups = count / texts_in_group + (count % texts_in_group != 0);
    if (index > codes.size() || (codes.size() - index) / 4 < groups)
        fail("the index of the coded texts ends behind their section");
    const uint64_t place = m_image.header().section(section).offset + start + index;
    const CodedTexts& texts = section == Section::Strings ? m_image.coded_strings() : m_image.inlined_strings();
    std::vector<Annotations> found(max_workers);
    std::atomic<uint32_t> bad_count = 0;
    parallel_for(groups, [&](size_t from, size_t to, unsigned worker) {
        for (size_t group = from; group < to; ++group) {
            const uint32_t first = static_cast<uint32_t>(group) * texts_in_group;
            const uint32_t last = std::min(first + texts_in_group, count) - 1;
            std::string text = std::format("{} 0x{:x} to 0x{:x}:", what, first_number + first, first_number + last);
            try {
                for (uint32_t number = first; number <= last; ++number) {
                    text += std::format("{} {}", number == first ? "" : ",", quoted(texts.text(number), longest_text));
                }
                found[worker].data.push_back({ place + group * 4, "dword", 1 });
                found[worker].comment(place + group * 4, Topic::Data, std::move(text));
            } catch (const FormatError&) {
                ++bad_count;
            }
        }
    });
    for (Annotations& part : found)
        notes.append(std::move(part));
    if (bad_count)
        fail("cannot read {} groups of coded texts", bad_count.load());
}

// ---- All of it ---------------------------------------------------------------

namespace {

// Runs all parts, whether or not others fail, and fails in the end if one did.
class Parts {
public:
    template<typename Part>
    void run(Part&& part)
    {
        try {
            part();
        } catch (const FormatError& error) {
            if (m_error.empty())
                m_error = error.what();
        }
    }

    void finish() const
    {
        if (!m_error.empty())
            fail("{}", m_error);
    }

private:
    std::string m_error;
};

} // namespace

void Constants::add_code(std::vector<CodeItem>& items) const
{
    Parts parts;
    for (auto add : { &Constants::add_native_calls, &Constants::add_wasm }) {
        parts.run([&] {
            std::vector<CodeItem> found; // all of a part or nothing
            (this->*add)(found);
            items.insert(items.end(), std::make_move_iterator(found.begin()), std::make_move_iterator(found.end()));
        });
    }
    parts.finish();
}

void Constants::annotate(Annotations& notes) const
{
    const Header& header = m_image.header();
    Parts parts;
    parts.run([&] { annotate_constants(notes); });
    parts.run([&] { annotate_native_calls(notes); });
    parts.run([&] { annotate_wasm(notes); });
    parts.run([&] {
        annotate_coded_texts(notes, Section::Strings, uint64_t { header.string_words } * 4, header.coded_texts, "strings",
            uint64_t { header.end_of_identifiers } + header.string_words);
    });
    parts.run([&] {
        if (header.section(Section::InlinedStrings).size > 4)
            annotate_coded_texts(notes, Section::InlinedStrings, 4, m_image.section_word(Section::InlinedStrings, 0),
                "texts in instructions", 0);
    });
    parts.finish();
}

void Constants::annotate_native_calls(Annotations& notes) const
{
    std::optional<NativeCalls> calls = read_native_calls();
    if (!calls)
        return;
    const uint64_t place = m_image.place_of_code(calls->directory);
    notes.names.push_back({ place, "ffi_directory" });
    notes.data.push_back({ place, "AOTFFIDirectory", 1 });
    if (!calls->entries.empty())
        notes.data.push_back({ place + NativeCalls::size_of_directory, "dword", static_cast<uint32_t>(calls->entries.size()) });
    const uint64_t ffi_base = m_image.header().ffi_code.offset;
    notes.comment(place, Topic::Data,
        std::format("FFI directory: invoke code+0x{:x}, context code+0x{:x} ({} bytes), {} callbacks at entries behind",
            calls->invoke, calls->context, calls->context_size, calls->entries.size()));
    notes.comment(place + 4, Topic::Data, std::format("FFI invoke stub at code+0x{:x}", calls->invoke));
    notes.comment(place + 8, Topic::Data,
        std::format("FFI callback context at code+0x{:x}, {} bytes", calls->context, calls->context_size));
    notes.comment(place + 12, Topic::Data, std::format("{} FFI callbacks", calls->entries.size()));
    for (uint32_t index = 0; index < calls->entries.size(); ++index) {
        const uint64_t entry_place = m_image.place_of_code(calls->directory + NativeCalls::size_of_directory + uint64_t { index } * 4);
        const uint32_t target = calls->entries[index];
        notes.names.push_back({ entry_place, std::format("ffi_entry_{}", index) });
        notes.comment(entry_place, Topic::Data,
            std::format("FFI callback {}: ffi_callback_{} at code+0x{:x}", index, index, target));
        notes.references.push_back({ entry_place, m_image.place_of_code(ffi_base + target), ReferenceKind::Data });
    }
    const uint64_t context_place = m_image.place_of_code(ffi_base + calls->context);
    notes.names.push_back({ context_place, "ffi_callback_context" });
    notes.comment(context_place, Topic::Data,
        std::format("FFI callback context, {} bytes", calls->context_size));
}

void Constants::annotate_constants(Annotations& notes) const
{
    std::unordered_set<std::string> names;
    auto name = [&](const Constant& constant, std::string_view prefix, std::string_view text) {
        std::string result = std::format("{}_{}", prefix, part_of_name(text));
        if (!names.insert(result).second)
            result += std::format("_{:x}", constant.start);
        notes.names.push_back({ m_image.place_of_code(constant.start), std::move(result) });
    };
    for (const Constant& constant : m_constants) {
        const uint64_t place = m_image.place_of_code(constant.start);
        auto type = [&](std::string_view type, uint32_t size) { notes.data.push_back({ place, type, constant.size / size }); };
        auto comment = [&](std::string text) { notes.comment(place, Topic::Data, std::move(text)); };
        switch (constant.kind) {
        case Kind::Text: {
            std::string text = this->text(constant.start).value_or("");
            type("qword", 8);
            name(constant, "text", text);
            comment(quoted(text));
            break;
        }
        case Kind::Double: {
            std::string text = describe(constant.start).value_or("");
            type("double", 8);
            name(constant, text.starts_with('-') ? "double_minus" : "double", text);
            break;
        }
        case Kind::Value: {
            std::string text = describe(constant.start).value_or("");
            type("JSValue", 8); // the enum has a name for it
            name(constant, text.starts_with('-') ? "number_minus" : "number", text);
            break;
        }
        case Kind::ValueOrDouble: {
            uint64_t bits = load_from<uint64_t>(m_image.code(), constant.start);
            type("qword", 8);
            comment(std::format("{} as a value, {} as a double", text_of_value(bits).value_or("?"),
                text_of_double(std::bit_cast<double>(bits))));
            break;
        }
        case Kind::Word:
            type("qword", 8);
            break;
        case Kind::StringSwitch: {
            constexpr size_t longest_list = 400;
            std::string text = "switch";
            uint32_t number = 0;
            for (const std::string& string : string_switch(constant.start).value_or(std::vector<std::string> {})) {
                if (text.size() > longest_list) {
                    text += ", ...";
                    break;
                }
                text += std::format("{} {}: {}", number ? "," : "", number, quoted(string, 40));
                ++number;
            }
            type("byte", 1);
            name(constant, "strsw", std::format("{:x}", constant.start));
            comment(std::move(text));
            break;
        }
        case Kind::JumpTable:
            type("dword", 4);
            break;
        case Kind::Unknown:
            if (constant.size)
                type("byte", 1);
            break;
        }
    }
}

} // namespace bunaot

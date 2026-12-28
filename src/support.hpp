// What every reader in here needs: checked access to bytes that may be hostile, text, and work on several threads.
#pragma once

#include <cstdint>
#include <cstring>
#include <format>
#include <functional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace bunaot {

// What images store for "there is no such thing".
inline constexpr uint32_t none = 0xffffffff;

// Thrown by everything that reads an image. A reader catches it at the smallest part that it can do without.
struct FormatError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

template<typename... Arguments>
[[noreturn]] void fail(std::format_string<Arguments...> format, Arguments&&... arguments)
{
    throw FormatError(std::format(format, std::forward<Arguments>(arguments)...));
}

template<typename T>
T load_from(std::span<const uint8_t> bytes, uint64_t offset)
{
    static_assert(std::is_trivially_copyable_v<T>);
    if (offset > bytes.size() || bytes.size() - offset < sizeof(T))
        fail("read of {} bytes at 0x{:x} is out of bounds", sizeof(T), offset);
    T value;
    std::memcpy(&value, bytes.data() + offset, sizeof(T));
    return value;
}

constexpr uint64_t round_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1) / alignment * alignment; }

constexpr int64_t zigzag(uint64_t value) { return static_cast<int64_t>(value >> 1) ^ -static_cast<int64_t>(value & 1); }

// Damaged code can move the stack pointer by any distance. It wraps around as the register does.
constexpr int32_t moved(int32_t place, int64_t distance)
{
    return static_cast<int32_t>(static_cast<uint32_t>(place) + static_cast<uint32_t>(distance));
}

void append_utf8(std::string& out, uint32_t code_point);

// Names in a program are arbitrary text; keep what a disassembler takes as an identifier.
std::string identifier_from(std::string_view prefix, std::string_view text);

// UTF-8 for a comment: one line, no control characters, cut off between characters.
std::string printable(std::string_view text, size_t longest = 512);

// The same in double quotes.
std::string quoted(std::string_view text, size_t longest = 120);

// Calls step(first, last, worker) for parts of [0, count) that cover it, on up to `max_workers` threads. An exception
// of one of them is thrown again here. Workers are numbered from 0; their results can be joined in that order, because
// the parts ascend with the number.
inline constexpr unsigned max_workers = 8;
void parallel_for(size_t count, const std::function<void(size_t first, size_t last, unsigned worker)>& step);

} // namespace bunaot

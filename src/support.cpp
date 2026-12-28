#include "support.hpp"

#include <algorithm>
#include <exception>
#include <thread>
#include <vector>

namespace bunaot {

void append_utf8(std::string& out, uint32_t code_point)
{
    if (code_point < 0x80)
        out += static_cast<char>(code_point);
    else if (code_point < 0x800) {
        out += static_cast<char>(0xc0 | code_point >> 6);
        out += static_cast<char>(0x80 | (code_point & 0x3f));
    } else if (code_point < 0x10000) {
        out += static_cast<char>(0xe0 | code_point >> 12);
        out += static_cast<char>(0x80 | (code_point >> 6 & 0x3f));
        out += static_cast<char>(0x80 | (code_point & 0x3f));
    } else {
        out += static_cast<char>(0xf0 | code_point >> 18);
        out += static_cast<char>(0x80 | (code_point >> 12 & 0x3f));
        out += static_cast<char>(0x80 | (code_point >> 6 & 0x3f));
        out += static_cast<char>(0x80 | (code_point & 0x3f));
    }
}

std::string identifier_from(std::string_view prefix, std::string_view text)
{
    constexpr size_t longest = 160;
    std::string result(prefix);
    for (unsigned char c : text.substr(0, longest)) {
        bool is_plain = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || c == '$';
        result += is_plain ? static_cast<char>(c) : '_';
    }
    return result;
}

namespace {

std::string escaped(std::string_view text, size_t longest, bool is_quoted)
{
    std::string result;
    for (const char next : text) {
        const unsigned char c = static_cast<unsigned char>(next);
        if (result.size() >= longest) {
            while (!result.empty() && (static_cast<unsigned char>(result.back()) & 0xc0) == 0x80)
                result.pop_back();
            if (!result.empty() && static_cast<unsigned char>(result.back()) >= 0xc0)
                result.pop_back();
            return result + "...";
        }
        if (c == '\n') {
            result += "\\n";
        } else if (c == '\r') {
            result += "\\r";
        } else if (c == '\t') {
            result += "\\t";
        } else if (c < 0x20 || c == 0x7f) {
            result += std::format("\\x{:02x}", c);
        } else {
            if (is_quoted && (c == '"' || c == '\\'))
                result += '\\';
            result += static_cast<char>(c);
        }
    }
    return result;
}

} // namespace

std::string printable(std::string_view text, size_t longest) { return escaped(text, longest, false); }

std::string quoted(std::string_view text, size_t longest) { return '"' + escaped(text, longest, true) + '"'; }

void parallel_for(size_t count, const std::function<void(size_t first, size_t last, unsigned worker)>& step)
{
    constexpr size_t smallest_part = 256;
    size_t limit = std::clamp<size_t>(std::thread::hardware_concurrency(), 1, max_workers);
    size_t workers = std::clamp<size_t>(count / smallest_part, 1, limit);
    if (workers == 1) {
        step(0, count, 0);
        return;
    }
    std::vector<std::exception_ptr> errors(workers);
    {
        std::vector<std::jthread> threads;
        for (size_t worker = 0; worker < workers; ++worker) {
            threads.emplace_back([&, worker] {
                try {
                    step(count * worker / workers, count * (worker + 1) / workers, static_cast<unsigned>(worker));
                } catch (...) {
                    errors[worker] = std::current_exception();
                }
            });
        }
    }
    for (const std::exception_ptr& error : errors) {
        if (error)
            std::rethrow_exception(error);
    }
}

} // namespace bunaot

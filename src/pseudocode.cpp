#include "pseudocode.hpp"

#include "arm64.hpp"
#include "numbers.hpp"
#include "support.hpp"
#include "x86.hpp"

#include <algorithm>
#include <cctype>
#include <iterator>
#include <tuple>

namespace bunaot {

namespace {

constexpr size_t longest_part = 60;

bool is_call(const Image& image, uint64_t code_offset)
{
    const std::span<const uint8_t> code = image.code();
    if (image.is_x86()) {
        const uint8_t opcode = code_offset < code.size() ? code[code_offset] : 0;
        return opcode == 0xe8 || opcode == 0xe9 || opcode == 0xff;
    }
    if (code_offset + 4 > code.size())
        return false;
    using arm64::Operation;
    const Operation operation = arm64::decode(load_from<uint32_t>(code, code_offset)).operation;
    return operation == Operation::Call || operation == Operation::CallRegister || operation == Operation::Jump
        || operation == Operation::JumpToRegister;
}

// The last link of a chain says which call it is: .sort() of items.filter(...).map(...).sort().
std::string_view last_link(std::string_view expression)
{
    int depth = 0;
    char quote = 0;
    for (size_t index = expression.size(); index-- > 1;) {
        const char c = expression[index];
        if (quote) {
            quote = c == quote && expression[index - 1] != '\\' ? 0 : quote;
        } else if (c == '"' || c == '\'' || c == '`') {
            quote = c;
        } else if (c == ')' || c == ']' || c == '}') {
            ++depth;
        } else if (c == '(' || c == '[' || c == '{') {
            if (!depth--)
                break;
        } else if (c == '.' && !depth) {
            return expression.substr(index);
        }
    }
    return expression;
}

// "main.ts:6:75 items.filter((i) => i.score > 1.5).sort()": the place stays, the expression only if it is short.
std::string short_source(std::string_view text)
{
    const size_t space = text.find(' ');
    if (space == text.npos)
        return std::string(text);
    std::string_view expression = text.substr(space + 1);
    if (expression.size() > longest_part)
        expression = last_link(expression);
    return std::format("{} {}", text.substr(0, space), printable(expression, longest_part));
}

// Nothing for what the pseudocode shows already or what only means something in the disassembly.
std::string short_text(const Comment& comment)
{
    const std::string& text = comment.text;
    switch (comment.topic) {
    case Topic::Source:
        return short_source(text);
    case Topic::Control:
        if (text.starts_with("await"))
            return "await";
        if (text.starts_with("case "))
            return printable(text, longest_part);
        return "";
    case Topic::Property:
        return printable(text, longest_part);
    case Topic::Data:
        if (text.starts_with("StringConstant[")) {
            const size_t end = text.find(']');
            if (end != std::string::npos)
                return printable(std::string_view(text).substr(end + 1), longest_part);
        }
        if (text.starts_with("\"") || text.starts_with("'") || text.starts_with("/"))
            return printable(text, longest_part);
        return "";
    case Topic::Call: {
        const bool is_wanted = !text.starts_with("inlined: ") && !text.starts_with("inside ") && text != "tail call";
        return is_wanted ? printable(text, longest_part) : "";
    }
    case Topic::Argument:
        return printable(text, longest_part);
    default:
        return {};
    }
}

// Of a direct call or jump; `none` for another one.
uint32_t target_of_call(const Image& image, uint32_t at)
{
    const std::span<const uint8_t> code = image.code();
    if (!image.is_x86()) {
        const arm64::Instruction call = arm64::decode(load_from<uint32_t>(code, at));
        const bool is_direct = call.operation == arm64::Operation::Call || call.operation == arm64::Operation::Jump;
        return is_direct ? static_cast<uint32_t>(call.target(at)) : none;
    }
    x86::Instruction call;
    const bool is_direct = x86::decode(code.subspan(at), call) && (call.is_call() || call.is_jump());
    return is_direct ? static_cast<uint32_t>(call.target(at)) : none;
}

bool is_quoted_identifier(std::string_view text)
{
    auto is_plain = [](unsigned char c) { return std::isalnum(c) || c == '_' || c == '$'; };
    const bool is_quoted = text.size() > 2 && text.front() == '"' && text.back() == '"';
    return is_quoted && std::ranges::all_of(text.substr(1, text.size() - 2), is_plain);
}

struct Part {
    uint32_t at;
    Topic topic;
    std::string text;
};

// The item or piece that a place is in: the start of its function, or `none`.
uint32_t function_at(std::span<const CodeItem> code, std::span<const CodeTail> tails, uint32_t place)
{
    auto tail = std::ranges::upper_bound(tails, place, {}, &CodeTail::code_start);
    if (tail != tails.begin() && place < std::prev(tail)->code_end)
        return std::prev(tail)->function;
    auto item = std::ranges::upper_bound(code, place, {}, &CodeItem::code_start);
    if (item == code.begin())
        return none;
    const CodeItem& last = *std::prev(item);
    return !last.code_end || place < last.code_end ? last.code_start : none;
}

std::vector<Part> parts_at_calls(const Image& image, std::span<const Comment> comments)
{
    std::vector<std::vector<Part>> results(max_workers);
    parallel_for(comments.size(), [&](size_t first, size_t last, unsigned worker) {
        const uint64_t start = image.header().code_offset;
        for (const Comment& comment : comments.subspan(first, last - first)) {
            if (comment.at < start)
                continue;
            const bool call = is_call(image, comment.at - start);
            if (!call && comment.topic != Topic::Property && comment.topic != Topic::Data
                && !(comment.topic == Topic::Control && comment.text.starts_with("case ")))
                continue;
            if (std::string text = short_text(comment); !text.empty())
                results[worker].push_back({ static_cast<uint32_t>(comment.at - start), comment.topic, std::move(text) });
        }
    });
    std::vector<Part> parts;
    for (std::vector<Part>& result : results)
        parts.insert(parts.end(), std::make_move_iterator(result.begin()), std::make_move_iterator(result.end()));
    std::ranges::stable_sort(parts, {}, [](const Part& part) { return std::pair(part.at, part.topic); });
    return parts;
}

} // namespace

void complete_prototypes(const Image& image, std::span<CodeItem> items)
{
    for (CodeItem& item : items) {
        const bool is_poll = item.kind == ItemKind::Stub && item.name.starts_with("stub_Poll") && !item.noreturn;
        if (is_poll && !item.prototype.contains("__spoils"))
            item.prototype = std::format("void __usercall __spoils<{}> f()", image.is_x86() ? "r11" : "X16,X17,X30");
    }
}

std::vector<PseudocodeComment> comments_for_pseudocode(const Image& image, std::span<const CodeItem> code,
    std::span<const CodeTail> tails, std::span<const CodeExit> exits, std::span<const Comment> comments,
    std::span<const Line> lines)
{
    auto item_at = [&](uint32_t start) -> const CodeItem* {
        auto item = std::ranges::lower_bound(code, start, {}, &CodeItem::code_start);
        return item != code.end() && item->code_start == start ? &*item : nullptr;
    };
    // The name of a constant says the same as a string that is a word.
    auto shows_string = [&](uint32_t call) {
        const CodeItem* callee = item_at(target_of_call(image, call));
        return callee && callee->prototype.contains(enum_of(Space::StringCell));
    };
    std::vector<PseudocodeComment> result;
    for (Part& part : parts_at_calls(image, comments)) {
        if (is_quoted_identifier(part.text) && shows_string(part.at))
            continue;
        if (!result.empty() && result.back().code_offset == part.at) {
            // The source of a call says what is called.
            std::string& text = result.back().text;
            const std::string_view callee = std::string_view(part.text).substr(0, part.text.size() - part.text.ends_with("()"));
            if (!text.contains(callee))
                (text += ", ") += part.text;
            continue;
        }
        // Those in stubs repeat the names of what they call.
        const CodeItem* function = item_at(function_at(code, tails, part.at));
        if (function && function->kind != ItemKind::Stub && function->kind != ItemKind::Thunk)
            result.push_back({ function->code_start, part.at, std::move(part.text) });
    }
    for (const CodeExit& exit : exits) {
        const CodeItem* function = item_at(function_at(code, tails, exit.from));
        const CodeItem* target = exit.is_unreachable ? nullptr : item_at(function_at(code, tails, exit.to));
        if (!function || function == target || (target && exit.to == target->code_start))
            continue;
        if (exit.is_unreachable)
            result.push_back({ function->code_start, exit.to, "unreachable" });
        else if (target && !target->name.empty())
            result.push_back({ function->code_start, exit.to, "goes on in " + target->name });
    }
    const uint64_t code_start = image.header().code_offset;
    for (const Line& line : lines) {
        if (line.at < code_start)
            continue;
        const uint32_t place = static_cast<uint32_t>(line.at - code_start);
        const CodeItem* function = item_at(function_at(code, tails, place));
        if (function && function->kind != ItemKind::Stub && function->kind != ItemKind::Thunk
            && !line.text.empty())
            result.push_back({ function->code_start, place, printable(line.text, longest_part) });
    }
    auto place = [](const PseudocodeComment& comment) { return std::pair(comment.function, comment.code_offset); };
    std::ranges::stable_sort(result, {}, place);
    auto repeated = std::ranges::unique(result, {}, place);
    result.erase(repeated.begin(), repeated.end());
    return result;
}

std::vector<StackArray> arrays_for_pseudocode(
    std::span<const CodeItem> code, std::span<const CodeTail> tails, std::vector<StackArray> arrays)
{
    std::erase_if(arrays, [&](const StackArray& array) { return function_at(code, tails, array.call) != array.function; });
    std::ranges::sort(arrays, {}, [](const StackArray& array) { return std::tuple(array.function, array.offset, ~array.count); });
    std::vector<StackArray> result;
    for (const StackArray& array : arrays) {
        const bool is_free = result.empty() || result.back().function != array.function
            || array.offset >= result.back().offset + uint64_t { result.back().count } * 8;
        if (is_free)
            result.push_back(array);
    }
    return result;
}

} // namespace bunaot

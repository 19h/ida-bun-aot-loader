#include "source_text.hpp"

#include <cctype>

namespace bunaot {

namespace {

bool is_part_of_word(char character)
{
    const auto byte = static_cast<unsigned char>(character);
    return byte >= 0x80 || std::isalnum(byte) || character == '_' || character == '$' || character == '#';
}

// Steps through a text by words, signs and whole literals, so that brackets in strings and comments do not count.
class Scanner {
public:
    explicit Scanner(std::string_view text)
        : m_text(text.substr(0, longest))
    {
    }

    // Empty at the end.
    std::string_view next()
    {
        skip_spaces();
        const size_t start = m_at;
        if (start == m_text.size())
            return {};
        const char first = m_text[m_at++];
        if (is_part_of_word(first)) {
            while (m_at < m_text.size() && is_part_of_word(m_text[m_at]))
                ++m_at;
        } else if (first == '"' || first == '\'' || first == '`')
            skip_literal(first);
        else if (first == '/' && !m_is_behind_value)
            skip_regexp();
        else if (first == '=' && peek() == '>')
            ++m_at;
        else if (first == '.' && m_text.substr(m_at).starts_with(".."))
            m_at += 2;
        const std::string_view token = m_text.substr(start, m_at - start);
        m_is_behind_value = first == ')' || first == ']' || first == '}' || token.size() > 1 || is_part_of_word(first);
        // Behind these words a slash starts an expression.
        for (std::string_view word : { "return", "typeof", "case", "in", "of", "=>", "..." })
            m_is_behind_value &= token != word;
        return token;
    }
    // Goes to the end of the brackets that `open` has begun; false if they do not end.
    bool skip_group()
    {
        for (size_t depth = 1; depth;) {
            const std::string_view token = next();
            if (token.empty())
                return false;
            if (token == "(" || token == "[" || token == "{")
                ++depth;
            else if (token == ")" || token == "]" || token == "}")
                --depth;
        }
        return true;
    }

    size_t at() const { return m_at; }

private:
    static constexpr size_t longest = 0x10000;

    char peek(size_t distance = 0) const { return m_at + distance < m_text.size() ? m_text[m_at + distance] : '\0'; }
    void skip_to_behind(std::string_view end)
    {
        const size_t found = m_text.find(end, m_at);
        m_at = found == m_text.npos ? m_text.size() : found + end.size();
    }
    void skip_spaces()
    {
        while (m_at < m_text.size()) {
            if (std::isspace(static_cast<unsigned char>(m_text[m_at])))
                ++m_at;
            else if (m_text[m_at] == '/' && peek(1) == '/')
                skip_to_behind("\n");
            else if (m_text[m_at] == '/' && peek(1) == '*')
                m_at += 2, skip_to_behind("*/");
            else
                break;
        }
    }
    void skip_literal(char quote)
    {
        while (m_at < m_text.size()) {
            const char next = m_text[m_at++];
            if (next == quote)
                return;
            if (next == '\\')
                m_at += m_at < m_text.size();
            else if (quote == '`' && next == '$' && peek() == '{') {
                // What is in the braces can hold such a literal again.
                for (size_t depth = 0; m_at < m_text.size();) {
                    const char inner = m_text[m_at++];
                    if (inner == '`' || inner == '"' || inner == '\'')
                        skip_simple_literal(inner);
                    else if (inner == '{')
                        ++depth;
                    else if (inner == '}' && !--depth)
                        break;
                }
            }
        }
    }
    void skip_simple_literal(char quote)
    {
        for (; m_at < m_text.size() && m_text[m_at] != quote; ++m_at)
            m_at += m_text[m_at] == '\\' && m_at + 1 < m_text.size();
        m_at += m_at < m_text.size();
    }
    void skip_regexp()
    {
        for (bool is_in_class = false; m_at < m_text.size() && m_text[m_at] != '\n';) {
            const char next = m_text[m_at++];
            if (next == '\\')
                m_at += m_at < m_text.size();
            else if (next == '[' || next == ']')
                is_in_class = next == '[';
            else if (next == '/' && !is_in_class)
                return;
        }
    }

    std::string_view m_text;
    size_t m_at { 0 };
    bool m_is_behind_value { false };
};

std::string_view trimmed(std::string_view text)
{
    auto is_space = [](char character) { return std::isspace(static_cast<unsigned char>(character)) != 0; };
    while (!text.empty() && is_space(text.front()))
        text.remove_prefix(1);
    while (!text.empty() && is_space(text.back()))
        text.remove_suffix(1);
    return text;
}

// The list behind an open bracket.
std::optional<std::vector<SourceParameter>> read_list(std::string_view text, Scanner& scanner)
{
    std::vector<SourceParameter> result;
    size_t start = scanner.at();
    SourceParameter parameter;
    size_t words = 0;
    for (;;) {
        const size_t end = scanner.at();
        const std::string_view token = scanner.next();
        if (token.empty())
            return std::nullopt;
        if (token == "," || token == ")") {
            parameter.text = trimmed(text.substr(start, end - start));
            if (!parameter.text.empty())
                result.push_back(parameter);
            if (token == ")")
                return result;
            parameter = {};
            words = 0;
            start = scanner.at();
        } else if (token == "...") {
            parameter.is_rest = true;
        } else if (token == "=") {
            parameter.has_default = true;
        } else if (token == "(" || token == "[" || token == "{") {
            ++words;
            if (!scanner.skip_group())
                return std::nullopt;
        } else if (!words++ && is_part_of_word(token.front()))
            parameter.name = token;
    }
}

// Goes to behind the bracket in front of the parameters of the constructor.
bool find_constructor(Scanner& scanner)
{
    for (std::string_view token = scanner.next(); token != "{"; token = scanner.next()) {
        if (token.empty() || ((token == "(" || token == "[") && !scanner.skip_group()))
            return false;
    }
    std::string_view last;
    for (std::string_view token = scanner.next(); !token.empty() && token != "}"; token = scanner.next()) {
        if (token == "(" && last == "constructor")
            return true;
        if ((token == "(" || token == "[" || token == "{") && !scanner.skip_group())
            return false;
        // `static constructor() {}` is a method, and `this.constructor()` in a field a call.
        last = last == "static" || last == "." ? "" : token;
    }
    return false;
}

} // namespace

std::optional<std::vector<SourceParameter>> parameters_in(std::string_view text, bool is_class)
{
    Scanner scanner(text);
    if (is_class)
        return find_constructor(scanner) ? read_list(text, scanner) : std::nullopt;
    std::string_view last;
    for (std::string_view token = scanner.next(); !token.empty(); token = scanner.next()) {
        if (token == "(")
            return read_list(text, scanner);
        if (token == "=>")
            return std::vector { SourceParameter { last, last } };
        if (token == "{" || (token == "[" && !scanner.skip_group()))
            return std::nullopt;
        last = token;
    }
    return std::nullopt;
}

} // namespace bunaot

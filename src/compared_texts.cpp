#include "compared_texts.hpp"

#include <algorithm>
#include <cstring>

namespace bunaot {

using walk::Condition;
using walk::Step;

namespace {

constexpr uint64_t short_text(uint32_t characters, unsigned count) { return uint64_t { count } << 32 | characters; }

bool is_same_text(const ComparedTexts::Comparison& first, const ComparedTexts::Comparison& second)
{
    // Several ways can lead to the second one, so that all that is known is the register.
    if (first.object != second.object && (first.base != second.base || first.base == walk::no_register))
        return false;
    return first.index == second.index && first.scale == second.scale;
}

} // namespace

std::vector<uint64_t> read_short_texts(const Image& image, const Numbers& numbers)
{
    const uint64_t strings = image.end_of_strings();
    const uint64_t rows = image.header().section(Section::StringConstants).size / 4;
    const uint64_t others = image.inlined_strings().count();
    std::array<std::vector<uint64_t>, max_workers> parts;
    parallel_for(strings + rows + others, [&](size_t first, size_t last, unsigned worker) {
        for (uint64_t index = first; index < last; ++index) {
            std::optional<std::string> text;
            try {
                if (index < strings)
                    text = image.string(static_cast<uint32_t>(index));
                else if (index < strings + rows)
                    text = numbers.string_constant(static_cast<uint32_t>(index - strings));
                else
                    text = image.inlined_strings().text(static_cast<uint32_t>(index - strings - rows));
            } catch (const FormatError&) {
                continue; // others warn about it
            }
            if (!text || text->size() < 2 || text->size() > 4
                || !std::ranges::all_of(*text, [](char next) { return next > 0; }))
                continue;
            uint32_t characters = 0;
            std::memcpy(&characters, text->data(), text->size());
            parts[worker].push_back(short_text(characters, static_cast<unsigned>(text->size())));
        }
    });
    std::vector<uint64_t> result;
    for (const std::vector<uint64_t>& part : parts)
        result.insert(result.end(), part.begin(), part.end());
    std::ranges::sort(result);
    const auto repeated = std::ranges::unique(result);
    result.erase(repeated.begin(), repeated.end());
    return result;
}

void ComparedTexts::add(const Step& step, const bunaot::Comparison& comparison, uint64_t constant, const Step* jump)
{
    const bool branches
        = jump && (jump->condition == Condition::Equal || jump->condition == Condition::NotEqual) && jump->value >= 0;
    const uint32_t target = branches ? static_cast<uint32_t>(jump->value) : none;
    const uint32_t next = branches ? jump->next : none;
    const bool is_equal = branches && jump->condition == Condition::Equal;
    m_compared.push_back({ step.at, is_equal ? target : next, is_equal ? next : target, comparison.object,
        comparison.index, comparison.displacement, constant, comparison.scale, comparison.width, step.value_number,
        comparison.base, false, comparison.place.value_or(none) });
}

void ComparedTexts::find(
    const std::function<void(const Comparison&, const std::optional<std::string>& text, bool is_part)>& visit)
{
    std::ranges::sort(m_compared, {}, &Comparison::at);
    for (size_t first = 0; first < m_compared.size(); ++first) {
        if (m_compared[first].is_used)
            continue;
        follow(first);
        const std::optional<std::string> text = text_of_bytes();
        visit(m_compared[first], text, m_bytes.empty());
        // The first piece can be a guess that a comparison of everything follows; that one has the same comment.
        const bool is_guess = m_chain.size() > 1 && m_compared[m_chain[1]].displacement == m_compared[first].displacement;
        for (size_t index = 1; text && index < m_chain.size() && !is_guess; ++index)
            m_compared[m_chain[index]].is_used = true;
    }
}

void ComparedTexts::follow(size_t first)
{
    const uint32_t most_bytes_between = m_is_x86 ? 12 : 24; // to load the next piece, and on ARM64 the constant
    constexpr size_t longest = 256;
    m_bytes.clear();
    m_chain.assign(1, first);
    append_piece(m_compared[first], 0);
    const int64_t start = m_compared[first].displacement;
    for (size_t last = first; m_bytes.size() < longest;) {
        const Comparison& piece = m_compared[last];
        if (piece.equal == none)
            break;
        auto next = std::ranges::lower_bound(m_compared, piece.equal, {}, &Comparison::at);
        auto is_near = [&] { return next != m_compared.end() && next->at - piece.equal <= most_bytes_between; };
        while (is_near() && !continues(piece, *next, start)) {
            // To find one of many texts, code looks at a part of it first and then at all of it.
            if (is_same_text(piece, *next) && next->displacement < start && next->displacement >= 0
                && next->width > 1) {
                m_bytes.clear();
                break;
            }
            ++next;
        }
        // Regular expressions have characters that must not be there: equality leads to where a difference did
        // before.
        const unsigned character = m_bytes.size() > 1 && !m_bytes[1] ? 2 : 1;
        const bool must_differ = is_near() && next->width == character && next->equal != next->different
            && !uses_comparison(next->equal) && std::ranges::any_of(m_chain, [&](size_t index) {
                   return m_compared[index].different == next->equal;
               });
        if (m_bytes.empty() || !is_near() || must_differ
            || !append_piece(*next, static_cast<size_t>(next->displacement - start)))
            break;
        last = static_cast<size_t>(next - m_compared.begin());
        m_chain.push_back(last);
    }
}

bool ComparedTexts::uses_comparison(uint32_t at) const
{
    if (at + uint64_t { 4 } > m_code.size())
        return false;
    if (!m_is_x86)
        return (load_from<uint32_t>(m_code, at) & 0x1fe00000) == 0x1a800000; // csel and others
    return m_code[at] == 0x0f && ((m_code[at + 1] & 0xf0) == 0x90 || (m_code[at + 1] & 0xf0) == 0x40); // setcc, cmovcc
}

bool ComparedTexts::continues(const Comparison& piece, const Comparison& next, int64_t start) const
{
    const int64_t end = start + static_cast<int64_t>(m_bytes.size());
    return is_same_text(piece, next) && next.displacement >= std::max(start, end - 7) && next.displacement <= end
        && next.displacement + next.width > end;
}

bool ComparedTexts::append_piece(const Comparison& piece, size_t offset)
{
    for (unsigned index = 0; index < piece.width; ++index) {
        const uint8_t byte = static_cast<uint8_t>(piece.constant >> 8 * index);
        if (offset + index < m_bytes.size()) {
            if (m_bytes[offset + index] != byte)
                return false;
        } else
            m_bytes.push_back(byte);
    }
    return true;
}

std::optional<std::string> ComparedTexts::text_of_bytes() const
{
    constexpr size_t surely_a_text = 5; // characters
    const bool is_wide = m_bytes.size() >= 4 && m_bytes.size() % 2 == 0 && !m_bytes[1];
    std::string text;
    for (size_t index = 0; index < m_bytes.size(); index += is_wide ? 2 : 1) {
        const uint8_t byte = m_bytes[index];
        const bool is_space = byte == '\t' || byte == '\n' || byte == '\r';
        if ((byte < 0x20 && !is_space) || byte > 0x7e || (is_wide && m_bytes[index + 1]))
            return std::nullopt;
        text += static_cast<char>(byte);
    }
    if (text.size() < 2)
        return std::nullopt;
    if (text.size() >= surely_a_text)
        return text;
    uint32_t characters = 0;
    std::memcpy(&characters, text.data(), text.size());
    if (!std::ranges::binary_search(m_short_texts, short_text(characters, static_cast<unsigned>(text.size()))))
        return std::nullopt;
    return text;
}

} // namespace bunaot

#include "annotations.hpp"

#include <algorithm>
#include <future>
#include <iterator>
#include <tuple>

namespace bunaot {

namespace {

template<typename T>
void move_to(std::vector<T>& target, std::vector<T>& source)
{
    if (target.empty())
        target = std::move(source);
    else
        target.insert(target.end(), std::make_move_iterator(source.begin()), std::make_move_iterator(source.end()));
    source.clear();
}

template<typename T, typename Key>
void sort_and_unite(std::vector<T>& items, Key key)
{
    std::ranges::stable_sort(items, {}, key);
    auto repeated = std::ranges::unique(items, {}, key);
    items.erase(repeated.begin(), repeated.end());
}

// By address and topic; those that are equal in both stay in their order. There are millions, so what is sorted are small
// keys, and each comment moves once.
void sort_comments(std::vector<Comment>& comments)
{
    struct Key {
        uint64_t at;
        uint32_t topic_and_index_high;
        uint32_t index;
        auto operator<=>(const Key&) const = default;
    };
    std::vector<Key> keys;
    keys.reserve(comments.size());
    for (size_t index = 0; index < comments.size(); ++index) {
        const uint32_t topic = static_cast<uint32_t>(comments[index].topic) << 24;
        keys.push_back({ comments[index].at, topic | static_cast<uint32_t>(uint64_t { index } >> 32), static_cast<uint32_t>(index) });
    }
    if (std::ranges::is_sorted(keys))
        return;
    std::ranges::sort(keys);
    auto source_of = [&](size_t place) { return uint64_t { keys[place].topic_and_index_high & 0xffffff } << 32 | keys[place].index; };
    // Along each cycle of places. A key that is done names its own place.
    for (size_t first = 0; first < keys.size(); ++first) {
        if (source_of(first) == first)
            continue;
        Comment moved = std::move(comments[first]);
        size_t place = first;
        for (size_t source = source_of(place); source != first; source = source_of(place)) {
            comments[place] = std::move(comments[source]);
            keys[place] = { 0, static_cast<uint32_t>(uint64_t { place } >> 32), static_cast<uint32_t>(place) };
            place = source;
        }
        comments[place] = std::move(moved);
        keys[place] = { 0, static_cast<uint32_t>(uint64_t { place } >> 32), static_cast<uint32_t>(place) };
    }
}

} // namespace

void Annotations::append(Annotations&& other)
{
    move_to(comments, other.comments);
    move_to(lines, other.lines);
    move_to(names, other.names);
    move_to(references, other.references);
    move_to(data, other.data);
    move_to(operands, other.operands);
    m_texts.merge(other.m_texts); // moves the nodes, so that views of the texts stay valid
}

void Annotations::finish()
{
    std::future<void> others = std::async(std::launch::async, [this] {
        std::ranges::stable_sort(lines, {}, &Line::at);
        // A specific row name (str_..., longstr_..., strconst_...) wins over the generic aot_* name of its section.
        std::ranges::stable_sort(names, {}, [](const DataName& name) {
            return std::pair(name.at, name.name.starts_with("aot_") ? 1 : 0);
        });
        auto repeated_names = std::ranges::unique(names, {}, &DataName::at);
        names.erase(repeated_names.begin(), repeated_names.end());
        sort_and_unite(references, [](const Reference& reference) { return std::tuple(reference.from, reference.to, reference.kind); });
        sort_and_unite(data, &DataItem::at);
        // A call through the table of the runtime has both a member and a type of what it calls.
        sort_and_unite(operands, [](const Operand& operand) { return std::tuple(operand.at, operand.number, operand.kind); });
    });
    sort_comments(comments);
    size_t count = 0;
    for (size_t index = 0; index < comments.size(); ++index) {
        Comment& next = comments[index];
        if (next.text.empty())
            continue;
        if (count && comments[count - 1].at == next.at) {
            // "d.slice()" says ".slice" as well.
            std::string& text = comments[count - 1].text;
            if (text.find(next.text) == std::string::npos)
                (text += " | ") += next.text;
        } else {
            if (count != index)
                comments[count] = std::move(next);
            ++count;
        }
    }
    comments.resize(count);
    others.get();
}

} // namespace bunaot

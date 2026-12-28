#include "stub_recognition.hpp"

#include <ranges>
#include <unordered_map>

namespace bunaot {

namespace {

// Shorter code is that of many stubs, and also occurs inside of others.
constexpr uint32_t least_length_to_trust = 8; // in instructions

// The longest ascending sequences of numbers.
class Sequences {
public:
    uint32_t length_before(int64_t number, bool can_repeat) const
    {
        const auto end =
            can_repeat ? std::ranges::upper_bound(m_lowest, number) : std::ranges::lower_bound(m_lowest, number);
        return static_cast<uint32_t>(end - m_lowest.begin());
    }
    void add(uint32_t length_before, int64_t number)
    {
        if (length_before == m_lowest.size())
            m_lowest.push_back(number);
        else
            m_lowest[length_before] = std::min(m_lowest[length_before], number);
    }
    size_t longest() const { return m_lowest.size(); }

private:
    std::vector<int64_t> m_lowest; // by length: the lowest number that a sequence ends with
};

class Recogniser {
public:
    Recogniser(const StubTables& tables, const CodeOfStubs& code, bool is_same_build, SharedCodeReader& reader,
        std::map<uint32_t, KnownStub>& known);

    // Whether the code of the stubs that the image lists is what the table says. A key that moved to another family
    // would give wrong names.
    bool fits() const;
    void run();

private:
    struct Candidate {
        uint32_t row;
        uint32_t end; // of the code
    };
    struct Place {
        uint32_t at;
        uint32_t end { 0 }; // of its code, if that is known
        std::optional<KnownStub> stub {};
        uint32_t row { 0 }; // that it is known by, if it is not listed
        bool is_only_key { false }; // that has this code at this place of the order
        bool is_listed { false };
        std::vector<Candidate> candidates {}; // by row
    };

    void add_places();
    std::pair<uint32_t, uint32_t> limits_around(StubKey) const;
    void limit_rows();
    template<typename Visit> void for_each_row(size_t place, uint32_t at, Visit&&) const;
    bool can_continue(size_t place, const Candidate&) const;
    void find_candidates(size_t place, uint32_t least_length);
    void recognise(uint32_t least_length, uint8_t marks);
    // What the places can be that have to be at one position of the sequence of keys.
    struct Choice {
        size_t place { 0 };
        bool is_one_place { true };
        std::vector<Candidate> candidates {};
    };
    std::vector<Choice> choices() const;
    const Place* entry_behind(const Place&) const;
    bool share_code(StubKey, StubKey other) const;
    bool can_be_unknown_key(size_t place) const;
    bool is_inside_of_stub(size_t place) const;
    bool add_places_behind();
    void trust_rows_of_one_program();

    // None for most.
    std::span<const uint32_t> rows_of_code(uint64_t code, uint32_t length) const
    {
        if (!m_has_code[code % m_has_code.size()])
            return {};
        const auto found = m_rows_by_code.find(code);
        return found == m_rows_by_code.end() || rows()[found->second.front()].length != length
            ? std::span<const uint32_t> {}
            : found->second;
    }
    std::span<const CodeOfStub> rows() const { return m_code.stubs; }
    bool shares_code(uint32_t row) const
    {
        const CodeOfStub& stub = rows()[row];
        return std::ranges::any_of(
            rows_of_code(stub.code, stub.length), [&](uint32_t other) { return rows()[other].key != stub.key; });
    }
    bool lacks_immediate(uint32_t row) const { return rows()[row].certainty == Certainty::AllButImmediate; }
    // The place among all stubs. Those of one body have the same, and those that differ only in an immediate that the rows
    // of the family lack.
    std::pair<bool, uint64_t> order(StubKey key) const
    {
        return order_of(m_tables, m_lacks_immediate[key.family()] ? key.without_immediate() : key);
    }
    static bool is_certain(const Place& place) { return place.stub && place.stub->certainty > Certainty::Family; }
    static bool is_same(const CodeOfStub& row, StubKey key)
    {
        return row.key == (row.certainty == Certainty::AllButImmediate ? key.without_immediate() : key).bits;
    }

    const StubTables& m_tables;
    const CodeOfStubs& m_code;
    bool m_is_same_build;
    SharedCodeReader& m_reader;
    std::map<uint32_t, KnownStub>& m_known;
    std::unordered_map<uint64_t, std::vector<uint32_t>> m_rows_by_code;
    std::vector<bool> m_has_code; // by the low bits of the hash: most codes are those of no stub
    // By row; ascending. Rows without an immediate have the same number if their stubs can be in any order.
    std::vector<uint32_t> m_number_of_key;
    std::vector<bool> m_lacks_immediate;   // by family
    std::vector<uint64_t> m_keys;          // ascending
    std::vector<bool> m_has_variants;      // by family: a key has more than one code
    // By family: whether the code need not tell which one of the family it is, and whether that is an exception.
    std::vector<bool> m_shares_code;
    std::vector<bool> m_rarely_shares_code;
    uint32_t m_longest { 0 };              // in instructions
    uint32_t m_longest_to_compare { 0 };
    std::vector<Place> m_places;           // ascending
    // By place: the rows that the stubs with a key around it leave, and where the next of those starts.
    std::vector<std::array<uint32_t, 3>> m_limits;
};

Recogniser::Recogniser(const StubTables& tables, const CodeOfStubs& code, bool is_same_build, SharedCodeReader& reader,
    std::map<uint32_t, KnownStub>& known)
    : m_tables(tables)
    , m_code(code)
    , m_is_same_build(is_same_build)
    , m_reader(reader)
    , m_known(known)
{
    m_reader.hash_code();
    m_rows_by_code.reserve(rows().size());
    m_has_code.resize(size_t { 1 } << 20);
    m_number_of_key.reserve(rows().size());
    m_lacks_immediate.resize(m_tables.details.size());
    for (uint32_t row = 0; row < rows().size(); ++row) {
        const StubKey key { rows()[row].key };
        m_rows_by_code[rows()[row].code].push_back(row);
        m_has_code[rows()[row].code % m_has_code.size()] = true;
        if (lacks_immediate(row))
            m_lacks_immediate[key.family()] = true;
        const bool is_same_number = row && (lacks_immediate(row) && lacks_immediate(row - 1)
            ? order(key) == order({ rows()[row - 1].key }) : key.bits == rows()[row - 1].key);
        m_number_of_key.push_back(row ? m_number_of_key.back() + !is_same_number : 0);
        m_longest = std::max<uint32_t>(m_longest, rows()[row].length);
        m_keys.push_back(key.bits);
    }
    m_longest_to_compare = m_longest;
    std::ranges::sort(m_keys);
    // Only rows for several forms, each with code of its own, say that the code of a family tells its form.
    m_has_variants.resize(m_tables.details.size());
    m_shares_code.resize(m_tables.details.size(), true);
    for (size_t row = 1; row < rows().size(); ++row) {
        const StubKey key { rows()[row].key };
        const StubKey before { rows()[row - 1].key };
        if (key.family() == before.family() && (key.form() != before.form() || key.count() != before.count()))
            m_shares_code[key.family()] = false;
        if (key.bits == before.bits)
            m_has_variants[key.family()] = true;
    }
    std::vector<std::array<uint32_t, 2>> counts(m_tables.details.size()); // of rows, all and those that share their code
    for (uint32_t row = 0; row < rows().size(); ++row) {
        const unsigned family = StubKey { rows()[row].key }.family();
        ++counts[family][0];
        if (shares_code(row)) {
            ++counts[family][1];
            m_shares_code[family] = true;
        }
    }
    constexpr uint32_t least_count = 20;
    m_rarely_shares_code.resize(counts.size());
    for (size_t family = 0; family < counts.size(); ++family)
        m_rarely_shares_code[family] = counts[family][0] >= least_count && counts[family][1] * 2 < counts[family][0];
    add_places();
    limit_rows();
}

void Recogniser::add_places()
{
    for (uint32_t at : m_reader.entries_of_stubs()) {
        if (!m_known.contains(at) && !m_reader.has(at, SharedCodeReader::is_front))
            m_reader.add_possible_entries_behind(at);
    }
    std::vector<Place> places;
    size_t before = 0;
    for (uint32_t at : m_reader.entries_of_stubs()) {
        while (before < m_places.size() && m_places[before].at < at)
            ++before;
        if (before < m_places.size() && m_places[before].at == at) {
            places.push_back(std::move(m_places[before]));
            continue;
        }
        Place place { .at = at };
        if (const auto found = m_known.find(at); found != m_known.end()) {
            place.stub = found->second;
            place.is_listed = true;
        }
        places.push_back(std::move(place));
    }
    m_places = std::move(places);
}

// Where the rows end that a stub in front of one with this key can have, and where those start for a stub behind it. One
// that the table lacks can be anywhere among the entries of the same body.
std::pair<uint32_t, uint32_t> Recogniser::limits_around(StubKey key) const
{
    const bool can_repeat = m_lacks_immediate[key.family()] && key.has_immediate();
    const auto same_order = std::ranges::equal_range(
        rows(), order(key), {}, [&](const CodeOfStub& row) { return order({ row.key }); });
    auto number_of = [&](auto row) { return static_cast<uint32_t>(row - rows().begin()); };
    auto is_key = [&](const CodeOfStub& row) { return row.key == key.bits; };
    const auto found = std::ranges::find_if(same_order, is_key);
    if (found == same_order.end() || can_repeat)
        return { number_of(same_order.end()), number_of(same_order.begin()) };
    return { number_of(found), number_of(std::ranges::find_if_not(found, same_order.end(), is_key)) };
}

void Recogniser::limit_rows()
{
    m_limits.assign(m_places.size(), { 0, static_cast<uint32_t>(rows().size()), m_reader.start_of_thunks() });
    for (size_t index = 1; index < m_places.size(); ++index) {
        m_limits[index][0] = m_limits[index - 1][0];
        if (const Place& before = m_places[index - 1]; is_certain(before))
            m_limits[index][0] = std::max(m_limits[index][0], limits_around(before.stub->key).second);
    }
    for (size_t index = m_places.size(); index-- > 1;) {
        std::array<uint32_t, 3>& limits = m_limits[index - 1];
        limits[1] = m_limits[index][1];
        limits[2] = m_limits[index][2];
        const Place& behind = m_places[index];
        if (is_certain(behind))
            limits[1] = std::min(limits[1], limits_around(behind.stub->key).first);
        if (behind.stub)
            limits[2] = behind.at;
    }
}

// Visits the rows between the limits of a place whose code starts at `at`, from the shortest code.
template<typename Visit> void Recogniser::for_each_row(size_t index, uint32_t at, Visit&& visit) const
{
    const auto [first_row, end_row, end] = m_limits[index];
    if (first_row >= end_row)
        return;
    m_reader.for_each_fingerprint(at, end, m_longest_to_compare,
        [&](uint32_t length, uint32_t end_of_code, uint64_t code, uint64_t code_without_numbers) {
            for (bool is_without_numbers : { false, true }) {
                for (uint32_t row : rows_of_code(is_without_numbers ? code_without_numbers : code, length)) {
                    if (row >= first_row && row < end_row && rows()[row].is_without_numbers == is_without_numbers)
                        visit(row, end_of_code);
                }
            }
        });
}

// Code that does not end is followed by another entry of the same body.
bool Recogniser::can_continue(size_t index, const Candidate& candidate) const
{
    if (m_reader.has(candidate.end, SharedCodeReader::is_behind_end))
        return true;
    const StubKey key { rows()[candidate.row].key };
    const auto expected = order(key);
    const auto behind = std::ranges::lower_bound(m_places, candidate.end, {}, &Place::at);
    if (behind != m_places.end() && behind->at == candidate.end && behind->stub) {
        const StubKey other = behind->stub->key;
        return is_certain(*behind) ? order(other) == expected
                                   : m_tables.details[other.family()].body == m_tables.details[key.family()].body;
    }
    bool is_found = false;
    for_each_row(index, candidate.end, [&](uint32_t row, uint32_t) {
        is_found |= order({ rows()[row].key }) == expected;
    });
    return is_found;
}

// The code of one stub can start with all of that of another. What is behind the shorter one shows then whether it can be
// that one: the code of a stub.
void Recogniser::find_candidates(size_t index, uint32_t least_length)
{
    Place& place = m_places[index];
    place.candidates.clear();
    for_each_row(index, place.at, [&](uint32_t row, uint32_t end) {
        if (rows()[row].length >= least_length && (!place.is_listed || is_same(rows()[row], place.stub->key)))
            place.candidates.push_back({ row, end });
    });
    std::erase_if(place.candidates, [&](const Candidate& candidate) { return !can_continue(index, candidate); });
    if (place.candidates.empty())
        return;
    const uint32_t end = place.candidates.back().end;
    uint32_t last_end = 0;
    bool is_stub_behind = false;
    std::erase_if(place.candidates, [&](const Candidate& candidate) {
        if (candidate.end == end)
            return false;
        if (candidate.end != last_end) {
            last_end = candidate.end;
            is_stub_behind = false;
            for_each_row(index, last_end, [&](uint32_t row, uint32_t) {
                is_stub_behind |= rows()[row].length >= least_length_to_trust;
            });
        }
        return !is_stub_behind;
    });
    std::ranges::sort(place.candidates, {}, &Candidate::row);
}

bool Recogniser::is_inside_of_stub(size_t index) const
{
    constexpr size_t farthest = 64;
    for (size_t before = index; before-- > 0 && index - before < farthest;) {
        if (m_places[before].stub)
            return m_places[before].end > m_places[index].at;
    }
    return false;
}

// The places are in the order of the keys, so that they are a longest ascending sequence among the rows that have their
// code. Stubs with the same code are told apart by that alone, if only one of them can be in such a sequence.
std::vector<Recogniser::Choice> Recogniser::choices() const
{
    struct Link {
        size_t place;
        Candidate candidate;
        uint32_t position; // in the longest sequence that this can be in
        uint32_t rest;     // of that sequence behind this
    };
    std::vector<Link> links;
    for (size_t place = 0; place < m_places.size(); ++place) {
        for (const Candidate& candidate : m_places[place].candidates)
            links.push_back({ place, candidate, 0, 0 });
    }
    // A place is in a sequence only once, so that its links are added after all of them were looked up.
    auto same_place = [](const Link& a, const Link& b) { return a.place == b.place; };
    Sequences sequences;
    for (auto same : links | std::views::chunk_by(same_place)) {
        for (Link& link : same) {
            const uint32_t row = link.candidate.row;
            link.position = sequences.length_before(m_number_of_key[row], lacks_immediate(row));
        }
        for (const Link& link : same)
            sequences.add(link.position, m_number_of_key[link.candidate.row]);
    }
    const size_t longest = sequences.longest();
    sequences = {};
    for (auto same : links | std::views::reverse | std::views::chunk_by(same_place)) {
        for (Link& link : same) {
            const uint32_t row = link.candidate.row;
            link.rest = sequences.length_before(-int64_t { m_number_of_key[row] }, lacks_immediate(row));
        }
        for (const Link& link : same)
            sequences.add(link.rest, -int64_t { m_number_of_key[link.candidate.row] });
    }
    std::vector<Choice> result(longest);
    for (const Link& link : links) {
        if (link.position + 1 + link.rest != longest)
            continue;
        Choice& choice = result[link.position];
        if (choice.candidates.empty())
            choice.place = link.place;
        choice.is_one_place &= choice.place == link.place;
        choice.candidates.push_back(link.candidate);
    }
    return result;
}

// The stub that this one runs into.
const Recogniser::Place* Recogniser::entry_behind(const Place& place) const
{
    if (!place.end || m_reader.has(place.end, SharedCodeReader::is_behind_end))
        return nullptr;
    const auto behind = std::ranges::lower_bound(m_places, place.end, {}, &Place::at);
    return behind != m_places.end() && behind->at == place.end && behind->stub ? &*behind : nullptr;
}

// Whether two keys are ones that a row for the same code exists for.
bool Recogniser::share_code(StubKey key, StubKey other) const
{
    const auto same_order =
        std::ranges::equal_range(rows(), order(key), {}, [&](const CodeOfStub& row) { return order({ row.key }); });
    return std::ranges::any_of(same_order, [&](const CodeOfStub& row) {
        return row.key == key.bits && std::ranges::any_of(rows_of_code(row.code, row.length), [&](uint32_t same) {
            return rows()[same].key == other.bits;
        });
    });
}

// Whether the program can have a stub that no row is known for, with the same code and between the same two keys: one
// whose key no program had, or one whose code depends on what is next to it.
bool Recogniser::can_be_unknown_key(size_t index) const
{
    const StubKey key = m_places[index].stub->key;
    const StubFamily& family = m_tables.family(key);
    const bool is_told_by_operation = key.has_immediate() && family.flags & StubFamily::immediate_is_operation;
    if (!m_shares_code[key.family()] || is_told_by_operation)
        return false;
    const uint32_t row = m_places[index].row;
    if (m_rarely_shares_code[key.family()] && !shares_code(row) && rows()[row].length >= least_length_to_trust)
        return false;
    auto has_certain_form = [](const Place& place) { return place.stub && place.stub->certainty > Certainty::AllButFrame; };
    std::pair<bool, uint64_t> first {};
    std::pair<bool, uint64_t> last { true, UINT64_MAX };
    for (size_t before = index; before-- > 0;) {
        if (has_certain_form(m_places[before])) {
            first = order(m_places[before].stub->key);
            break;
        }
    }
    for (size_t behind = index + 1; behind < m_places.size(); ++behind) {
        if (has_certain_form(m_places[behind])) {
            last = order(m_places[behind].stub->key);
            break;
        }
    }
    for (unsigned form = 0; form < std::max<unsigned>(family.form_count, 1); ++form) {
        for (unsigned count = family.min_count; count <= family.max_count; ++count) {
            const StubKey other = key.with_form_and_count(form, count);
            const auto place = order(other);
            if (place > first && place < last && other.bits != key.bits
                && (!std::ranges::binary_search(m_keys, other.bits)
                    || (m_has_variants[key.family()] && share_code(key, other)))
                && m_tables.signature(other))
                return true;
        }
    }
    return false;
}

void Recogniser::recognise(uint32_t least_length, uint8_t marks)
{
    std::vector<size_t> open;
    uint64_t steps = 0; // at most, in instructions
    for (size_t index = 0; index < m_places.size(); ++index) {
        Place& place = m_places[index];
        place.candidates.clear();
        const bool is_open = place.is_listed ? !place.end : !is_certain(place);
        if (!is_open || !m_reader.has(place.at, marks) || m_reader.has(place.at, SharedCodeReader::is_front)
            || is_inside_of_stub(index))
            continue;
        open.push_back(index);
        steps += std::min(m_longest, m_limits[index][2] - place.at);
    }
    // For each byte of the stubs. Images of the compiler have a known stub behind most places and need less than 40.
    constexpr uint64_t most_steps = 200;
    m_longest_to_compare = static_cast<uint32_t>(
        std::min<uint64_t>(m_longest, m_longest * (most_steps * m_reader.size()) / std::max<uint64_t>(steps, 1)));
    parallel_for(open.size(), [&](size_t first, size_t last, unsigned) {
        for (size_t index = first; index < last; ++index)
            find_candidates(open[index], least_length);
    });
    std::vector<size_t> found;
    for (const Choice& choice : choices()) {
        if (!choice.is_one_place)
            continue;
        Place& place = m_places[choice.place];
        const Candidate& first = choice.candidates.front();
        const CodeOfStub& row = rows()[first.row];
        const StubKey key { row.key };
        const bool is_one_key = std::ranges::all_of(
            choice.candidates, [&](const Candidate& other) { return rows()[other.row].key == key.bits; });
        const bool is_one_family = std::ranges::all_of(choice.candidates,
            [&](const Candidate& other) { return StubKey { rows()[other.row].key }.family() == key.family(); });
        if (!is_one_family)
            continue;
        if (std::ranges::all_of(choice.candidates, [&](const Candidate& other) { return other.end == first.end; }))
            place.end = first.end;
        if (!place.is_listed) {
            place.stub = { key, is_one_key ? row.certainty : Certainty::Family };
            place.row = first.row;
            place.is_only_key = is_one_key;
            found.push_back(choice.place);
        }
    }
    std::vector<size_t> uncertain;
    std::ranges::copy_if(found, std::back_inserter(uncertain),
        [&](size_t index) { return !entry_behind(m_places[index]) && can_be_unknown_key(index); });
    for (size_t index : uncertain)
        m_places[index].stub->certainty = Certainty::Family;
    // What another entry of the same body follows is as certain as that one.
    for (size_t index : found | std::views::reverse) {
        const Place* behind = entry_behind(m_places[index]);
        if (behind && !is_certain(*behind) && can_be_unknown_key(index))
            m_places[index].stub->certainty = Certainty::Family;
    }
    for (size_t index : found) {
        Place& place = m_places[index];
        if (!m_is_same_build && place.stub->certainty == Certainty::Family) {
            place.stub.reset();
            continue;
        }
        m_known.insert_or_assign(place.at, *place.stub);
        m_reader.add_entry(place.at);
    }
    limit_rows();
}

// A stub that ends with a jump to the next one has none, so that nothing shows that the next one starts there.
bool Recogniser::add_places_behind()
{
    bool has_new = false;
    for (const Place& place : m_places) {
        if (place.end && place.end < m_reader.start_of_thunks()
            && m_reader.has(place.end, SharedCodeReader::is_instruction)
            && !m_reader.has(place.end, SharedCodeReader::is_behind_end)
            && !std::ranges::binary_search(m_places, place.end, {}, &Place::at)) {
            m_reader.add_possible_entry(place.end);
            has_new = true;
        }
    }
    if (has_new) {
        add_places();
        limit_rows();
    }
    return has_new;
}

// If the image has nearly all rows, it is the program that they were made from, and has no stub that they lack.
void Recogniser::trust_rows_of_one_program()
{
    const auto found = static_cast<size_t>(std::ranges::count_if(m_places, [](const Place& place) { return place.end; }));
    if (!m_is_same_build || found * 100 < rows().size() * 99)
        return;
    for (Place& place : m_places) {
        if (place.is_only_key && !place.is_listed) {
            place.stub->certainty = rows()[place.row].certainty;
            m_known.insert_or_assign(place.at, *place.stub);
        }
    }
}

bool Recogniser::fits() const
{
    uint32_t wrong_count = 0;
    uint32_t right_count = 0;
    for (const Place& place : m_places) {
        if (!place.is_listed)
            continue;
        bool has_code_of_other = false;
        uint32_t right_length = 0;
        m_reader.for_each_fingerprint(place.at, m_reader.start_of_thunks(), m_longest,
            [&](uint32_t length, uint32_t, uint64_t code, uint64_t code_without_numbers) {
                for (uint64_t hash : { code, code_without_numbers }) {
                    const std::span<const uint32_t> same = rows_of_code(hash, length);
                    has_code_of_other |= !same.empty() && length >= least_length_to_trust;
                    if (std::ranges::any_of(same, [&](uint32_t row) { return is_same(rows()[row], place.stub->key); }))
                        right_length = length;
                }
            });
        right_count += right_length >= least_length_to_trust;
        wrong_count += has_code_of_other && !right_length;
    }
    // The rows of a build can lack those that images list.
    constexpr uint32_t least_right = 20;
    return wrong_count * 50 <= right_count && (m_is_same_build || right_count >= least_right);
}

void Recogniser::run()
{
    recognise(least_length_to_trust, 0);
    const uint32_t least = m_is_same_build ? 1 : least_length_to_trust;
    recognise(least, SharedCodeReader::is_entry);
    recognise(least, 0);
    while (add_places_behind())
        recognise(least, 0);
    trust_rows_of_one_program();
}

} // namespace

std::pair<bool, uint64_t> order_of(const StubTables& tables, StubKey key)
{
    const StubDetails& details = tables.details[key.family()];
    return { details.binds_every_immediate && key.has_immediate(), key.with_family(details.body).bits };
}

void recognise_stubs(
    const Image& image, const StubTables& tables, SharedCodeReader& reader, std::map<uint32_t, KnownStub>& known)
{
    if (!tables)
        return;
    const Header& header = image.header();
    for (const CodeOfStubs& code : codes_of_stubs()) {
        // Format 10 has no code fingerprints of its own yet; format 8 has the same family and form numbers, so its
        // rows are tried and fits() says whether they still describe the code. Format 7 numbers its families
        // differently (the 381 families have another order than format 8's 382), so it needs rows of its own.
        const bool version_matches = code.format_version == tables.names->format_version
            || (tables.names->format_version == 9 && code.format_version == 8)
            || (tables.names->format_version == 10 && code.format_version == 8);
        if (!version_matches || code.architecture != header.architecture)
            continue;
        Recogniser recogniser(tables, code, code.identity == header.identity, reader, known);
        if (recogniser.fits()) {
            recogniser.run();
            return;
        }
    }
}

} // namespace bunaot

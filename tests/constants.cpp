// Small in-memory images. No Bun installation or running IDA required.
#include "aot_image.hpp"
#include "engine.hpp"
#include "find_image.hpp"
#include "packed_numbers.hpp"

#include <algorithm>
#include <cstring>
#include <source_location>
#include <cstdio>
#include <stdexcept>

using namespace bunaot;

namespace {

void check(bool condition, const char* what = "string constant test failed", std::source_location where = std::source_location::current())
{
    if (!condition)
        throw std::runtime_error(std::format("line {}: {}", where.line(), what));
}

using Bytes = std::vector<uint8_t>;

void put(Bytes& bytes, size_t offset, uint32_t value)
{
    std::memcpy(&bytes.at(offset), &value, 4);
}

void put64(Bytes& bytes, size_t offset, uint64_t value)
{
    std::memcpy(&bytes.at(offset), &value, 8);
}

constexpr size_t constants = 816;
constexpr size_t text = 784;

Bytes fixture(uint32_t version)
{
    // Format 6 only has records when position independent; format 10 always has them.
    const bool records = version == 6 || version >= 10;
    Bytes b(1024);
    std::memcpy(b.data(), "BUNAOT01", 8);
    put(b, 32, b.size());
    put(b, 40, b.size());
    put(b, 56, version >= 10 ? 0 : 0x10000);
    put(b, 72, version);
    if (version == 6)
        b[93] = 1;
    uint32_t end = 512;
    for (unsigned i = 0; i < section_count; ++i) {
        uint32_t length = 0;
        switch (Section(i)) {
        case Section::Strings: length = 256; break;
        case Section::LongStrings: length = 16; break;
        case Section::Text: length = 32; break;
        case Section::StringConstants: length = 24; break;
        case Section::StringHeaders: length = records ? 16 : 48; break;
        default: break;
        }
        put(b, 112 + i * 8, end);
        put(b, 116 + i * 8, length);
        end += length;
    }
    // One word of entriesUsed, twenty return sites and eight counts.
    put(b, 488, 2); // string headers
    put(b, 496, 1); // coded texts
    put(b, 500, 1); // placed constants

    // Two one-bit symbols, 'a' and end, followed by the group directory.
    for (unsigned i = 0; i < 41; ++i)
        put(b, 512 + 4 * i, (176 << 6) | 63);
    put(b, 512 + 41 * 4, 192 << 6);
    put(b, 512 + 176, 0x01000161);
    b[512 + 196] = 0x40;

    put(b, 768, 2 << 8); // extended LongStrings range at word zero
    put(b, 772, 2);
    put(b, 776, 2);
    put(b, 780, (6 << 8) | 3);
    std::memcpy(b.data() + text, "A\xe9\x3d\xd8\x00\xde" "XYZ", 9);
    put(b, constants, 2);
    put(b, constants + 4, 0x19000000); // UTF-16, long
    put(b, constants + 8, 0x10000001); // header 1
    put(b, constants + 12, 0x98000000); // coded
    put(b, constants + 16, 0x18000003); // short LongStrings range
    put(b, constants + 20, 0x10000001); // hash that looks like a header reference
    if (records) {
        put(b, 848, (6 << 8) | 3);
        put(b, 852, 0x10000000);
    } else {
        put(b, 868, 3);
        put(b, 872, 0x10000 + text + 6);
        put(b, 880, 4);
    }
    return b;
}

} // namespace

int main()
{
    for (uint32_t version : { 6u, 7u, 8u, 10u }) {
        auto created = Image::create(fixture(version));
        if (!created)
            throw std::runtime_error(created.error());
        auto image = std::move(*created);
        check(image.header().format_version == version);
        check(image.header().string_records() == (version == 6 || version >= 10));
        check(image.constant_count() == 5);
        auto placed = image.string_constant(0).value();
        check(placed.value == "A\xc3\xa9" && placed.range.value().offset == text);
        auto wide = image.string_constant(1).value();
        check(wide.value == "\xf0\x9f\x98\x80" && wide.range.value().size == 4 && wide.range->is_16bit);
        check(image.string_constant(2).value().value == "XYZ");
        auto coded = image.string_constant(3).value();
        check(coded.value == "a" && !coded.range && coded.word_offset == constants + 12);
        check(image.string_constant(4).value().value == "XYZ");
        check(!image.string_constant(5) && !image.string_constant(UINT32_MAX));
        check(image.texts().size() == 3);

        for (auto invalid : { 0u, 0x10000002u, 0x18000004u, 0x98000001u, 0xb8000001u }) {
            auto bytes = fixture(version);
            put(bytes, constants + 4, invalid);
            auto damaged = Image::create(std::move(bytes)).value();
            check(!damaged.string_constant(1));
            check(damaged.string_constant(2).value().value == "XYZ");
        }
        auto bytes = fixture(version);
        put(bytes, constants, 0xffffffff);
        check(!Image::create(bytes).value().string_constant(0));
        put(bytes, 500, 4); // no space for all four hashes
        check(!Image::create(bytes));
        bytes = fixture(version);
        bytes.resize(constants + 1);
        check(!Image::create(bytes));
    }

    {
        Bytes bytes = fixture(8);
        bytes[88] = 1; // validates
        bytes[89] = 1; // omitsFunctionSource
        bytes[90] = 1; // ASCII x86-64
        bytes[91] = 1; // wide references
        bytes[92] = 1; // admitted code
        bytes[94] = 1; // verifiesFastPathAnswers
        put(bytes, 96, 0); // zero double
        put(bytes, 104, 5); // markedBlockCageShift
        put(bytes, 340, 7); // maxRegExpOutputSize
        put(bytes, 348, 15); // codeGranuleShift
        auto image = Image::create(bytes).value();
        const Header& header = image.header();
        check(header.uses_wide_references());
        check(header.validates && header.omits_function_source && header.admitted_code && header.verifies_fast_path_answers);
        check(header.architecture == static_cast<Architecture>(1));
        check(header.reference_width == 1 && header.image_form == 0);
        check(header.marked_block_cage_shift == 5 && header.max_regexp_output_size == 7 && header.code_granule_shift == 15);
        check(header.size_class_progression == 0.0);
    }

    {
        // Format 10 ignores the old address field and is always position independent.
        Bytes bytes = fixture(10);
        put64(bytes, 56, 0x123456789abcdef0ull);
        bytes[93] = 1; // unused image form
        auto image = Image::create(bytes).value();
        const Header& header = image.header();
        check(header.format_version == 10 && header.position_independent && header.address == 0);
        check(header.uses_wide_references() == (header.reference_width == 1));
    }

    {
        // Numbers wider than 32 bits survive the packed reader, and read() still refuses them.
        const uint64_t value = 0x1234567890ull;
        Bytes packed;
        uint64_t rest = value;
        while (rest >= 0x80) {
            packed.push_back(static_cast<uint8_t>(rest | 0x80));
            rest >>= 7;
        }
        packed.push_back(static_cast<uint8_t>(rest));
        VarintReader reader(packed);
        check(reader.read64() == value);
        check(reader.at_end());
        VarintReader narrow(packed);
        bool refused = false;
        try {
            (void)narrow.read();
        } catch (const FormatError&) {
            refused = true;
        }
        check(refused);
    }

    {
        // An image embedded behind a container that names no section is found by the bounded scan.
        Bytes file(96, 0xaa);
        Bytes image = fixture(8);
        file.insert(file.end(), image.begin(), image.end());
        auto reader = [&](uint64_t offset, void* buffer, size_t size) {
            if (offset > file.size() || size > file.size() - offset)
                return false;
            std::memcpy(buffer, file.data() + offset, size);
            return true;
        };
        auto found = find_image(reader, file.size()).value();
        check(found.offset == 96 && found.size == image.size() && found.container == "scan");
    }

    {
        // The generated tables cover each supported format, with format 9 reusing format 8's.
        const auto tables = engine_tables();
        check(tables.size() == 5);
        const auto find = [&](uint32_t version) -> const EngineTables& {
            const auto found = std::ranges::find(tables, version, &EngineTables::format_version);
            check(found != tables.end());
            return *found;
        };
        const EngineTables& v6 = find(6);
        const EngineTables& v7 = find(7);
        const EngineTables& v8 = find(8);
        const EngineTables& v9 = find(9);
        const EngineTables& v10 = find(10);
        check(v6.families.size() == 378 && v6.forms.size() == 2128 && v6.entries.size() == 651 && v6.program_tables.size() == 103);
        check(v7.families.size() == 381 && v7.forms.size() == 2128 && v7.entries.size() == 652 && v7.program_tables.size() == 102);
        check(v8.families.size() == 382 && v8.forms.size() == 2130 && v8.entries.size() == 655 && v8.program_tables.size() == 103);
        check(v9.families.data() == v8.families.data() && v9.forms.data() == v8.forms.data()
            && v9.entries.data() == v8.entries.data() && v9.program_tables.data() == v8.program_tables.data());
        check(v10.families.size() == 382 && v10.forms.size() == 2130 && v10.entries.size() == 655 && v10.program_tables.size() == 102);
        const auto has_table = [](const EngineTables& engine, std::string_view name) {
            return std::ranges::find(engine.program_tables, name) != engine.program_tables.end();
        };
        check(has_table(v6, "staticsLayout") && !has_table(v6, "identifiersOfEngineNames"));
        check(!has_table(v7, "staticsLayout") && !has_table(v7, "identifiersOfEngineNames"));
        check(!has_table(v8, "staticsLayout") && has_table(v8, "identifiersOfEngineNames"));
        check(!has_table(v10, "staticsLayout") && !has_table(v10, "identifiersOfEngineNames"));
        check(v7.program_tables.size() == v10.program_tables.size()
            && std::ranges::equal(v7.program_tables, v10.program_tables));
    }
}

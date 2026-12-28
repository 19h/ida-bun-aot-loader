#include "find_image.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <vector>

namespace bunaot {

namespace {

constexpr std::array<char, 8> image_magic { 'B', 'U', 'N', 'A', 'O', 'T', '0', '1' };

// The largest executable seen has 34 sections. Counts of hostile files must not cost time.
constexpr unsigned most_headers = 512;
constexpr unsigned most_sections_of_segment = 64;
constexpr unsigned most_slices = 16; // also tells a universal file from a Java class, whose version stands in the same place

template<typename T>
std::optional<T> get(const Reader& read, uint64_t offset)
{
    T value;
    return read(offset, &value, sizeof(value)) ? std::optional(value) : std::nullopt;
}

// Names in headers fill their field with zeros, but need not end with one.
template<size_t size>
bool is_name(const char (&field)[size], std::string_view name)
{
    return name == std::string_view(field, strnlen(field, size));
}

struct Payload {
    uint64_t offset;
    uint64_t address; // 0 if the container has no addresses
    std::string_view container;
};

struct ElfHeader {
    uint8_t ident[16];
    uint16_t type;
    uint16_t machine;
    uint32_t version;
    uint64_t entry;
    uint64_t segments;
    uint64_t sections;
    uint32_t flags;
    uint16_t size;
    uint16_t size_of_segment;
    uint16_t segment_count;
    uint16_t size_of_section;
    uint16_t section_count;
    uint16_t section_of_names;
};
static_assert(sizeof(ElfHeader) == 64);

struct ElfSegment {
    uint32_t type;
    uint32_t flags;
    uint64_t offset;
    uint64_t address;
    uint64_t physical_address;
    uint64_t file_size;
    uint64_t memory_size;
    uint64_t alignment;
};
static_assert(sizeof(ElfSegment) == 56);

struct ElfSection {
    uint32_t name;
    uint32_t type;
    uint64_t flags;
    uint64_t address;
    uint64_t offset;
    uint64_t size;
    uint32_t link;
    uint32_t info;
    uint64_t alignment;
    uint64_t size_of_entry;
};
static_assert(sizeof(ElfSection) == 64);

std::optional<Payload> find_in_elf(const Reader& read)
{
    constexpr uint8_t ident_64bit_little_endian[] { 0x7f, 'E', 'L', 'F', 2, 1 };
    constexpr uint32_t type_of_bun_payload = 0x6fb00002; // PT_BUN_PAYLOAD
    constexpr uint32_t type_with_content = 1;            // SHT_PROGBITS
    auto header = get<ElfHeader>(read, 0);
    if (!header || std::memcmp(header->ident, ident_64bit_little_endian, sizeof(ident_64bit_little_endian)))
        return std::nullopt;
    if (header->size_of_segment == sizeof(ElfSegment) && header->segment_count <= most_headers) {
        std::vector<ElfSegment> segments(header->segment_count);
        if (read(header->segments, segments.data(), segments.size() * sizeof(ElfSegment))) {
            for (const ElfSegment& segment : segments) {
                if (segment.type == type_of_bun_payload)
                    return Payload { segment.offset, segment.address, "ELF" };
            }
        }
    }

    // An executable whose template reserved no segments has the payload in section .bun of a writable segment.
    if (header->size_of_section != sizeof(ElfSection) || header->section_count > most_headers || header->section_of_names >= header->section_count)
        return std::nullopt;
    std::vector<ElfSection> sections(header->section_count);
    if (!read(header->sections, sections.data(), sections.size() * sizeof(ElfSection)))
        return std::nullopt;
    const uint64_t names = sections[header->section_of_names].offset;
    for (const ElfSection& section : sections) {
        char name[5];
        if (section.type == type_with_content && read(names + section.name, name, sizeof(name)) && !std::memcmp(name, ".bun", sizeof(name)))
            return Payload { section.offset, section.address, "ELF" };
    }
    return std::nullopt;
}

struct PeHeader {
    uint32_t signature;
    uint16_t machine;
    uint16_t section_count;
    uint32_t time;
    uint32_t symbols;
    uint32_t symbol_count;
    uint16_t size_of_optional;
    uint16_t flags;
};
static_assert(sizeof(PeHeader) == 24);

struct PeSection {
    char name[8];
    uint32_t virtual_size;
    uint32_t virtual_address;
    uint32_t raw_size;
    uint32_t raw_offset;
};
constexpr uint64_t distance_of_pe_sections = 40;

std::optional<Payload> find_in_pe(const Reader& read)
{
    constexpr uint32_t signature_of_pe = 0x4550;
    constexpr uint16_t magic_64bit = 0x20b;
    auto start = get<uint32_t>(read, 0x3c);
    if (!start)
        return std::nullopt;
    const uint64_t optional = uint64_t { *start } + sizeof(PeHeader);
    auto header = get<PeHeader>(read, *start);
    auto magic = get<uint16_t>(read, optional);
    auto image_base = get<uint64_t>(read, optional + 24);
    if (!header || header->signature != signature_of_pe || header->section_count > most_headers || !magic || *magic != magic_64bit || !image_base)
        return std::nullopt;
    for (uint64_t index = 0; index < header->section_count; ++index) {
        auto section = get<PeSection>(read, optional + header->size_of_optional + index * distance_of_pe_sections);
        if (!section)
            return std::nullopt;
        // The payload is one section .bun, or .bundata, .buncode, .bundata without gaps; it starts with the first.
        if (is_name(section->name, ".bun") || is_name(section->name, ".bundata"))
            return Payload { section->raw_offset, *image_base + section->virtual_address, "PE" };
    }
    return std::nullopt;
}

struct MachHeader {
    uint32_t magic;
    uint32_t cpu;
    uint32_t cpu_kind;
    uint32_t file_type;
    uint32_t command_count;
    uint32_t size_of_commands;
    uint32_t flags;
    uint32_t reserved;
};
static_assert(sizeof(MachHeader) == 32);

struct MachCommand {
    uint32_t type;
    uint32_t size;
};

struct MachSegment {
    MachCommand command;
    char name[16];
    uint64_t address;
    uint64_t size;
    uint64_t file_offset;
    uint64_t file_size;
    uint32_t most_protection;
    uint32_t first_protection;
    uint32_t section_count;
    uint32_t flags;
};
static_assert(sizeof(MachSegment) == 72);

struct MachSection {
    char name[16];
    char segment[16];
    uint64_t address;
    uint64_t size;
    uint32_t offset;
    uint32_t others[7];
};
static_assert(sizeof(MachSection) == 80);

std::optional<Payload> find_in_macho(const Reader& read)
{
    constexpr uint32_t segment_64bit = 0x19;
    auto header = get<MachHeader>(read, 0);
    if (!header || header->command_count > most_headers)
        return std::nullopt;
    uint64_t at = sizeof(MachHeader);
    const uint64_t end = at + header->size_of_commands;
    for (uint32_t index = 0; index < header->command_count && at + sizeof(MachCommand) <= end; ++index) {
        auto command = get<MachCommand>(read, at);
        if (!command || command->size < sizeof(MachCommand))
            return std::nullopt;
        auto segment = command->type == segment_64bit ? get<MachSegment>(read, at) : std::nullopt;
        if (segment && is_name(segment->name, "__BUN")) {
            for (uint64_t number = 0; number < std::min(segment->section_count, most_sections_of_segment); ++number) {
                auto section = get<MachSection>(read, at + sizeof(MachSegment) + number * sizeof(MachSection));
                if (!section)
                    return std::nullopt;
                // The rest of a payload in __bun_data is in the segments behind this one.
                if (is_name(section->name, "__bun") || is_name(section->name, "__bun_data"))
                    return Payload { section->offset, section->address, "Mach-O" };
            }
        }
        at += command->size;
    }
    return std::nullopt;
}

// The end of a payload, as StandaloneModuleGraph.rs of Bun writes it.
struct ProgramTail {
    uint64_t byte_count;
    uint32_t modules_offset;
    uint32_t modules_size;
    uint32_t entry_point;
    uint32_t arguments_offset;
    uint32_t arguments_size;
    uint32_t flags;
    char trailer[16];
};
static_assert(sizeof(ProgramTail) == 48);

// A payload is its length, a graph of modules, optional records in a fixed order, and the tail that says which there are.
std::optional<EmbeddedImage> read_payload(const Reader& read, uint64_t file_size, const Payload& payload)
{
    constexpr std::string_view trailer { "\n---- Bun! ----\n", 16 };
    constexpr uint32_t size_of_module = 52;
    constexpr uint64_t size_of_image_record = 16;
    constexpr uint64_t regions_of_linked_bytecode = 6;
    if (payload.offset > file_size || file_size - payload.offset < sizeof(uint64_t))
        return std::nullopt;
    const uint64_t graph = payload.offset + sizeof(uint64_t);
    auto length = get<uint64_t>(read, payload.offset);
    if (!length || *length < sizeof(ProgramTail) + size_of_image_record || *length > file_size - graph)
        return std::nullopt;
    const uint64_t end = *length - sizeof(ProgramTail);
    auto tail = get<ProgramTail>(read, graph + end);
    if (!tail || std::string_view(tail->trailer, sizeof(tail->trailer)) != trailer || tail->modules_size % size_of_module)
        return std::nullopt;

    auto word = [&](uint64_t offset) -> uint64_t {
        auto value = offset <= end - sizeof(uint32_t) ? get<uint32_t>(read, graph + offset) : std::nullopt;
        return value.value_or(UINT32_MAX); // leads behind the end, which is refused below
    };
    uint64_t at = uint64_t { tail->modules_offset } + tail->modules_size;
    auto skip_if = [&](unsigned bit, auto&& size) {
        if (tail->flags >> bit & 1)
            at += size();
    };
    skip_if(5, [&] { return uint64_t { tail->modules_size / size_of_module } * 4; }); // hashes of sources
    skip_if(6, [&] { return 4 + 12 * word(at); });                                   // bytecode of builtins
    skip_if(7, [] { return 8; });                                                    // strings of bytecode
    skip_if(8, [] { return 4; });                                                    // number of startup modules
    skip_if(9, [] { return 8; });                                                    // strings of module information
    skip_if(11, [&] { return 12 + 4 * word(at + 8); });                              // prelinked module graph
    skip_if(12, [] { return 8; });                                                   // runtime options
    skip_if(13, [] { return 8 + 4 * regions_of_linked_bytecode; });                  // linked bytecode
    constexpr unsigned has_image = 14;
    if (!(tail->flags >> has_image & 1) || at > end - size_of_image_record)
        return std::nullopt;

    const uint64_t offset = word(at);
    const uint64_t size = word(at + 4);
    if (offset > end || size > end - offset || get<std::array<char, 8>>(read, graph + offset) != image_magic)
        return std::nullopt;
    const uint64_t address = payload.address ? payload.address + sizeof(uint64_t) + offset : 0;
    return EmbeddedImage { graph + offset, size, address, payload.container };
}

// A file with an executable for each processor. All numbers in its header are big-endian.
std::optional<EmbeddedImage> find_in_universal(const Reader& read, uint64_t file_size, bool has_wide_offsets)
{
    const uint64_t size_of_entry = has_wide_offsets ? 32 : 20;
    auto count = get<uint32_t>(read, 4);
    if (!count || std::byteswap(*count) > most_slices)
        return std::nullopt;
    for (uint64_t index = 0; index < std::byteswap(*count); ++index) {
        const uint64_t entry = 8 + index * size_of_entry;
        std::optional<uint64_t> start;
        if (has_wide_offsets) {
            if (auto wide = get<uint64_t>(read, entry + 8))
                start = std::byteswap(*wide);
        } else if (auto narrow = get<uint32_t>(read, entry + 8)) {
            start = std::byteswap(*narrow);
        }
        if (!start || !*start || *start >= file_size)
            continue;
        auto read_slice = [&](uint64_t offset, void* buffer, size_t size) { return offset <= file_size - *start && read(*start + offset, buffer, size); };
        constexpr uint32_t magic_64bit = 0xfeedfacf;
        if (get<uint32_t>(read_slice, 0) != magic_64bit)
            continue;
        std::optional<Payload> payload = find_in_macho(read_slice);
        std::optional<EmbeddedImage> image = payload ? read_payload(read_slice, file_size - *start, *payload) : std::nullopt;
        if (image) {
            image->offset += *start;
            return image;
        }
    }
    return std::nullopt;
}

// Looks for the magic behind a container that no header names. Bounded, so that a large file costs little.
std::optional<EmbeddedImage> scan_for_image(const Reader& read, uint64_t file_size)
{
    constexpr uint64_t most_scanned = 512ull * 1024 * 1024;
    constexpr uint64_t chunk = 1ull * 1024 * 1024;
    constexpr unsigned most_candidates = 64;
    const uint64_t limit = std::min(file_size, most_scanned);
    std::vector<char> bytes(chunk + image_magic.size() - 1);
    unsigned candidates = 0;
    for (uint64_t base = 0; base < limit; base += chunk) {
        const uint64_t size = std::min<uint64_t>(chunk + image_magic.size() - 1, file_size - base);
        if (!read(base, bytes.data(), size))
            break;
        const char* data = bytes.data();
        const size_t length = static_cast<size_t>(size);
        for (size_t found = 0; found + image_magic.size() <= length; ++found) {
            if (std::memcmp(data + found, image_magic.data(), image_magic.size()))
                continue;
            const uint64_t offset = base + found;
            if (found >= chunk && base + chunk < limit)
                break; // picked up at the start of the next chunk
            if (++candidates > most_candidates)
                return std::nullopt;
            const uint64_t size_at = offset + 32;
            const uint64_t format_at = offset + 72;
            uint64_t image_size = 0;
            uint32_t format = 0;
            if (size_at + 8 <= file_size && format_at + 4 <= file_size
                && read(size_at, &image_size, sizeof(image_size)) && read(format_at, &format, sizeof(format))
                && image_size >= 584 && image_size <= file_size - offset && format >= 5 && format <= 10)
                return EmbeddedImage { offset, image_size, 0, "scan" };
            if (candidates == most_candidates)
                return std::nullopt;
        }
    }
    return std::nullopt;
}

} // namespace

std::optional<EmbeddedImage> find_image(const Reader& read, uint64_t file_size)
{
    auto start = get<std::array<char, 8>>(read, 0);
    if (!start)
        return std::nullopt;
    if (*start == image_magic)
        return EmbeddedImage { 0, file_size, 0, "image" };

    const uint64_t first_word = std::bit_cast<uint64_t>(*start);
    std::optional<Payload> payload;
    switch (static_cast<uint32_t>(first_word)) {
    case 0x464c457f: // 7f "ELF"
        payload = find_in_elf(read);
        break;
    case 0xfeedfacf:
        payload = find_in_macho(read);
        break;
    case 0xbebafeca:
        if (auto image = find_in_universal(read, file_size, false))
            return image;
        return scan_for_image(read, file_size);
    case 0xbfbafeca:
        if (auto image = find_in_universal(read, file_size, true))
            return image;
        return scan_for_image(read, file_size);
    default:
        if (static_cast<uint16_t>(first_word) == 0x5a4d) // "MZ"
            payload = find_in_pe(read);
        else if (first_word < file_size) // the length of what `bun build --compile --no-compile-runtime` writes
            payload = Payload { 0, 0, "program" };
        break;
    }
    if (payload) {
        if (auto image = read_payload(read, file_size, *payload))
            return image;
    }
    return scan_for_image(read, file_size);
}

} // namespace bunaot

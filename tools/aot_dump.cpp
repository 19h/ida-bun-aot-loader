// Prints what the loader takes from an image, without IDA.
//
//   aot_dump <image>            a summary
//   aot_dump <image> --string-constants   literal values and offsets
//   aot_dump <image> --items    every function, stub and regular expression as well
#include "aot_image.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
#include <string_view>
#include <vector>

namespace {

template<typename... Arguments>
void print(std::format_string<Arguments...> format, Arguments&&... arguments)
{
    std::string line = std::format(format, std::forward<Arguments>(arguments)...);
    std::fwrite(line.data(), 1, line.size(), stdout);
}

std::vector<uint8_t> read_bytes(std::ifstream& file, size_t size)
{
    std::vector<uint8_t> bytes(size);
    file.seekg(0);
    file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size));
    bytes.resize(static_cast<size_t>(file.gcount()));
    return bytes;
}

} // namespace

int main(int argc, char** argv)
{
    using namespace bunaot;
    if (argc < 2) {
        std::fputs("usage: aot_dump <image> [--items] [--string-constants]\n", stderr);
        return 2;
    }
    std::error_code error;
    uint64_t size = std::filesystem::file_size(argv[1], error);
    std::ifstream file(argv[1], std::ios::binary);
    if (error || !file) {
        std::fprintf(stderr, "cannot open %s\n", argv[1]);
        return 1;
    }
    auto header = Image::read_header(read_bytes(file, std::min<uint64_t>(size, Header::max_size)), size);
    if (!header) {
        std::fprintf(stderr, "%s\n", header.error().c_str());
        return 1;
    }
    file.clear();
    auto image = Image::create(read_bytes(file, header->code_offset), size);
    if (!image) {
        std::fprintf(stderr, "%s\n", image.error().c_str());
        return 1;
    }

    const uint64_t code = header->address + header->code_offset;
    print("format {}\naddress 0x{:x}\ncode_offset 0x{:x}\ncode_start 0x{:x}\n", header->format_version, header->address, header->code_offset, code);
    size_t counts[4] {};
    size_t named[4] {};
    size_t noreturn = 0;
    const CodeItem* first_function = nullptr;
    for (const CodeItem& item : image->items()) {
        ++counts[static_cast<unsigned>(item.kind)];
        named[static_cast<unsigned>(item.kind)] += !item.name.empty();
        noreturn += item.noreturn;
        if (item.kind == ItemKind::Function && !first_function)
            first_function = &item;
    }
    if (first_function)
        print("first_function 0x{:x} 0x{:x}\n", first_function->code_start, code + first_function->code_start);
    constexpr std::string_view kinds[] { "functions", "stubs", "regexps", "ffi" };
    for (unsigned kind = 0; kind < 4; ++kind)
        print("{} {} named {}\n", kinds[kind], counts[kind], named[kind]);
    print("noreturn {}\nruntime_entries {}\nprogram_tables {}\nentry_points {}\n", noreturn, image->runtime_entries().size(), image->program_tables().size(), image->entry_points().size());
    print("texts {}\n", image->texts().size());
    for (const std::string& warning : image->warnings())
        print("warning {}\n", warning);
    for (const Region& region : image->regions())
        print("region {:<20} 0x{:x} 0x{:x} {}\n", region.name, header->address + region.start, header->address + region.end, region.is_code ? "rx" : "r");

    auto options = std::span(argv + 2, argc - 2);
    if (std::ranges::find(options, std::string_view("--string-constants")) != options.end()) {
        for (uint32_t i = 0; i < image->constant_count(); ++i) {
            auto literal = image->string_constant(i);
            if (!literal) {
                print("constant {} error {}\n", i, literal.error());
                continue;
            }
            print("constant {} word 0x{:x} {} ", i, literal->word_offset, literal->storage);
            if (auto range = literal->range)
                print("{} 0x{:x} {} ", range->is_16bit ? "utf16" : "latin1", range->offset, range->size);
            print("{:?}\n", literal->value);
        }
    }
    if (std::ranges::find(options, std::string_view("--items")) != options.end()) {
        for (const CodeItem& item : image->items()) {
            std::string description = image->describe(item);
            std::ranges::replace(description, '\n', '|');
            print("item {} {} 0x{:x} 0x{:x} {} {}\n", static_cast<unsigned>(item.kind), item.index, item.code_start, item.code_end, item.name.empty() ? "-" : item.name, description);
        }
        for (const EntryPoint& entry : image->entry_points())
            print("entry 0x{:x} {}\n", entry.code_start, entry.module);
        for (const ProgramTable& table : image->program_tables())
            print("table 0x{:x} {} {}\n", table.offset, table.count, table.name);
    }
    return 0;
}

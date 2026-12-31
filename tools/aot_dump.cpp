// Prints what the loader takes from an image, without IDA.
//
//   aot_dump <file>                     a summary
//   aot_dump <file> --items             every function, stub and regular expression as well
//   aot_dump <file> --notes             every comment, name, reference, type and operand as well
//   aot_dump <file> --extract <output>  only writes the image to a new file
//   aot_dump <file> --tables            program tables with offsets and counts
//   aot_dump <file> --exits             function exits as analysis found them
//   aot_dump --help                     this text
//
// The file can be an image, or an executable or program that contains one.
#include "analysis.hpp"
#include "find_image.hpp"
#include "stub_prototypes.hpp"

#include <algorithm>
#include <bit>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <string_view>
#include <vector>

namespace {

using namespace bunaot;

template<typename... Arguments>
void print(std::format_string<Arguments...> format, Arguments&&... arguments)
{
    std::string line = std::format(format, std::forward<Arguments>(arguments)...);
    std::fwrite(line.data(), 1, line.size(), stdout);
}

std::string on_one_line(std::string text)
{
    std::ranges::replace(text, '\n', '|');
    return text;
}

constexpr std::string_view kinds[] { "function", "stub", "thunk", "regexp", "ffi", "wasm", "handler", "part" };

void print_items(const Image& image, const Analysis& analysis)
{
    for (const CodeItem& item : analysis.code) {
        print("item {} {} 0x{:x} 0x{:x} {} {}\n", kinds[static_cast<unsigned>(item.kind)], static_cast<int32_t>(item.index), item.code_start,
            item.code_end, item.name.empty() ? "-" : item.name, on_one_line(item.comment));
        if (!item.prototype.empty())
            print("prototype 0x{:x} {}\n", item.code_start, item.prototype);
        if (!item.folder.empty())
            print("folder 0x{:x} {}\n", item.code_start, item.folder);
        if (item.noreturn)
            print("noreturn 0x{:x}\n", item.code_start);
        if (item.undeclared) {
            std::string registers;
            for (uint64_t rest = item.undeclared; rest; rest &= rest - 1)
                registers += ' ' + register_name(image.is_x86(), static_cast<unsigned>(std::countr_zero(rest)));
            print("undeclared 0x{:x}{}\n", item.code_start, registers);
        }
    }
    for (const CodeTail& tail : analysis.tails)
        print("tail 0x{:x} 0x{:x} 0x{:x}\n", tail.code_start, tail.code_end, tail.function);
    for (uint32_t number : analysis.numbers_in_code)
        print("number 0x{:x}\n", number);
    for (uint32_t place : analysis.hidden_code)
        print("hidden 0x{:x}\n", place);
    for (const Analysis::EntryPoint& entry : analysis.entry_points)
        print("entry 0x{:x} {}\n", entry.code_start, entry.module);
    for (const CodeExit& exit : analysis.exits)
        print("exit 0x{:x} 0x{:x}{}\n", exit.from, exit.to, exit.is_unreachable ? " unreachable" : "");
}

void print_notes(const Image& image, const Analysis& analysis)
{
    // Places in the code count from its start, like everywhere else here.
    auto place = [&](uint64_t at) {
        return at < image.header().code_offset ? std::format("@{:x}", at) : std::format("0x{:x}", at - image.header().code_offset);
    };
    static constexpr std::string_view reference_kinds[] { "call", "jump", "data" };
    static constexpr std::string_view operand_kinds[] { "member", "constant", "callee" };
    for (const Comment& comment : analysis.notes.comments)
        print("comment {} {}\n", place(comment.at), on_one_line(comment.text));
    for (const PseudocodeComment& comment : analysis.pseudocode)
        print("pseudocode 0x{:x} 0x{:x} {}\n", comment.function, comment.code_offset, comment.text);
    for (const StackArray& array : analysis.stack_arrays)
        print("stack_array 0x{:x} 0x{:x} {}\n", array.function, array.offset, array.count);
    for (const Line& line : analysis.notes.lines)
        print("line {} {}\n", place(line.at), on_one_line(line.text));
    for (const DataName& name : analysis.notes.names)
        print("name {} {}\n", place(name.at), name.name);
    for (const Reference& reference : analysis.notes.references)
        print("reference {} {} {}\n", place(reference.from), place(reference.to), reference_kinds[static_cast<unsigned>(reference.kind)]);
    for (const DataItem& item : analysis.notes.data)
        print("data {} {} {}\n", place(item.at), item.type, item.count);
    for (const Operand& operand : analysis.notes.operands)
        print("operand {} {} {} {} {}\n", place(operand.at), operand.number, operand_kinds[static_cast<unsigned>(operand.kind)], operand.type, operand.delta);
    for (const StructType& type : analysis.types) {
        print("type {} {} {}\n", type.name, type.size, on_one_line(type.comment));
        for (const StructMember& member : type.members)
            print("  +0x{:x} {} {}[{}]{}{}\n", member.offset, member.type, member.name, member.count, member.comment.empty() ? "" : " // ", member.comment);
    }
    for (const EnumType& type : analysis.enums) {
        print("enum {} {}\n", type.name, type.size);
        for (const Enumerator& value : type.values)
            print("  {} = 0x{:x}\n", value.name, value.value);
    }
    for (const std::string& declaration : analysis.declarations)
        print("declaration\n{}\n", declaration);
}

void print_summary(const EmbeddedImage& place, const Image& image, const Analysis& analysis)
{
    const Header& header = image.header();
    const uint64_t base = header.address ? header.address : place.address;
    const uint64_t code = base + header.code_offset;
    print("container {} at 0x{:x}\n", place.container, place.offset);
    print("format {}\naddress 0x{:x}\ncode_offset 0x{:x}\ncode_start 0x{:x}\n", header.format_version, base, header.code_offset, code);
    struct Count {
        size_t all, named, noreturn, prototypes;
    };
    std::map<ItemKind, Count> counts;
    for (const CodeItem& item : analysis.code) {
        Count& count = counts[item.kind];
        ++count.all;
        count.named += !item.name.empty();
        count.noreturn += item.noreturn;
        count.prototypes += !item.prototype.empty();
    }
    if (!image.function_starts().empty())
        print("first_function 0x{:x} 0x{:x}\n", image.function_starts()[0], code + image.function_starts()[0]);
    for (const auto& [kind, count] : counts)
        print("{} {} named {} noreturn {} prototypes {}\n", kinds[static_cast<unsigned>(kind)], count.all, count.named, count.noreturn, count.prototypes);
    print("program_tables {}\nentry_points {}\ntexts {}\n", image.tables().size(), analysis.entry_points.size(), image.texts().size());
    const Annotations& notes = analysis.notes;
    print("comments {}\nlines {}\nnames {}\nreferences {}\ndata {}\noperands {}\ntypes {}\n", notes.comments.size(), notes.lines.size(),
        notes.names.size(), notes.references.size(), notes.data.size(), notes.operands.size(), analysis.types.size());
    for (const std::string& warning : analysis.warnings)
        print("warning {}\n", warning);
    for (const Analysis::Step& step : analysis.steps)
        std::fprintf(stderr, "%6.2f s  %.*s\n", step.seconds, static_cast<int>(step.name.size()), step.name.data());
    for (const Region& region : image.regions())
        print("region {:<20} 0x{:x} 0x{:x} {}\n", region.name, base + region.start, base + region.end, region.is_code ? "rx" : "r");
}

int fail_with(std::string_view message)
{
    std::fprintf(stderr, "%.*s\n", static_cast<int>(message.size()), message.data());
    return 1;
}

int extract(const std::vector<uint8_t>& bytes, const char* path)
{
    std::ofstream output(path, std::ios::binary | std::ios::noreplace); // also not through a link to nothing
    if (!output)
        return fail_with("cannot make the output, or it exists already");
    output.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    output.close();
    return output ? 0 : fail_with("cannot write the output");
}

} // namespace

int main(int argc, char** argv)
{
    static constexpr std::string_view usage
        = "usage: aot_dump <file> [--items] [--notes] [--tables] [--exits] [--string-constants] [--extract <output>]\n";
    if (argc == 2 && (std::string_view(argv[1]) == "--help" || std::string_view(argv[1]) == "-h")) {
        std::fputs(std::string(usage).c_str(), stdout);
        return 0;
    }
    bool has_items = false;
    bool has_notes = false;
    bool has_tables = false;
    bool has_exits = false;
    bool has_string_constants = false;
    const char* output = nullptr;
    bool is_wrong = argc < 2;
    for (int index = 2; index < argc; ++index) {
        const std::string_view option = argv[index];
        if (option == "--items")
            has_items = true;
        else if (option == "--notes")
            has_notes = true;
        else if (option == "--string-constants")
            has_string_constants = true;
        else if (option == "--tables")
            has_tables = true;
        else if (option == "--exits")
            has_exits = true;
        else if (option == "--extract" && index + 1 < argc)
            output = argv[++index];
        else
            is_wrong = true;
    }
    if (is_wrong) {
        std::fputs(std::string(usage).c_str(), stderr);
        return 2;
    }

    std::error_code error;
    const uint64_t size = std::filesystem::file_size(argv[1], error);
    std::ifstream file(argv[1], std::ios::binary);
    if (error || !file)
        return fail_with("cannot open the file");
    auto read = [&](uint64_t offset, void* buffer, size_t count) {
        file.clear();
        file.seekg(static_cast<std::streamoff>(offset));
        file.read(static_cast<char*>(buffer), static_cast<std::streamsize>(count));
        return static_cast<size_t>(file.gcount()) == count;
    };
    const std::optional<EmbeddedImage> place = find_image(read, size);
    if (!place)
        return fail_with("no image in this file");
    std::vector<uint8_t> bytes(std::min(place->size, size - place->offset));
    if (!read(place->offset, bytes.data(), bytes.size()))
        return fail_with("cannot read the image");
    if (output)
        return extract(bytes, output);

    const auto image = Image::create(std::move(bytes));
    if (!image)
        return fail_with(image.error());
    const Analysis analysis(*image);
    print_summary(*place, *image, analysis);
    if (has_items)
        print_items(*image, analysis);
    if (has_notes)
        print_notes(*image, analysis);
    if (has_tables) {
        for (const Table& table : image->tables())
            print("table {} 0x{:x} {}\n", table.name, table.offset, table.count);
    }
    if (has_exits) {
        for (const CodeExit& exit : analysis.exits)
            print("exit 0x{:x} 0x{:x}{}\n", exit.from, exit.to, exit.is_unreachable ? " unreachable" : "");
    }
    if (has_string_constants) {
        for (uint32_t i = 0; i < image->constant_count(); ++i) {
            auto literal = image->string_constant(i);
            if (!literal) {
                print("constant {} error {}\n", i, literal.error());
                continue;
            }
            print("constant {} word 0x{:x} {} ", i, literal->word_offset, literal->storage);
            if (auto range = literal->range)
                print("{} 0x{:x} {} ", range->is_16bit ? "utf16" : "latin1", range->offset, range->size);
            print("{}\n", quoted(literal->value, literal->value.size()));
        }
    }
    return 0;
}

// IDA loader for the ahead-of-time compiled images of Bun; see aot_image.hpp for the format.
#include <chrono> // before pro.h
#include "analysis.hpp"
#include "database.hpp"
#include "find_image.hpp"

#include <kernwin.hpp>
#include <loader.hpp>
#include <segment.hpp>
#include <typeinf.hpp>

#include <algorithm>
#include <exception>
#include <optional>
#include <string>
#include <vector>

namespace {

using namespace bunaot;

constexpr char format_name[] = "Bun AOT image (JavaScriptCore)";

std::vector<uint8_t> read_bytes(linput_t* li, uint64_t offset, uint64_t size)
{
    std::vector<uint8_t> bytes(size);
    qlseek(li, static_cast<qoff64_t>(offset));
    ssize_t count = qlread(li, bytes.data(), bytes.size());
    bytes.resize(count > 0 ? static_cast<size_t>(count) : 0);
    return bytes;
}

struct Place {
    EmbeddedImage image;
    Header header;
};

std::expected<Place, std::string> find_place(linput_t* li)
{
    uint64_t file_size = static_cast<uint64_t>(qlsize(li));
    auto read = [&](uint64_t offset, void* buffer, size_t size) {
        const qoff64_t place = static_cast<qoff64_t>(offset);
        return offset <= file_size && size <= file_size - offset && qlseek(li, place) == place
            && qlread(li, buffer, size) == static_cast<ssize_t>(size);
    };
    std::optional<EmbeddedImage> image = find_image(read, file_size);
    if (!image)
        return std::unexpected(std::string());
    uint64_t available = std::min(image->size, file_size - image->offset);
    std::vector<uint8_t> bytes = read_bytes(li, image->offset, std::min<uint64_t>(available, Header::max_size));
    auto header = Image::read_header(bytes, available);
    if (!header)
        return std::unexpected(header.error());
    return Place { *image, *header };
}

Options read_options(std::vector<std::string>& unknown)
{
    const char* text = get_plugin_options("bun_aot");
    return Options::parse(text ? text : "", unknown);
}

uint64_t choose_base(const Options& options, const Header& header, const EmbeddedImage& image)
{
    if (options.base)
        return *options.base;
    for (uint64_t address : { header.address, image.address }) {
        if (address)
            return address;
    }
    // An image can be loaded anywhere if it was linked at 0. There, IDA and its decompiler would take each small number for
    // an address in the header.
    return 0x100000000;
}

int idaapi accept_file(qstring* fileformatname, qstring* processor, linput_t* li, const char*)
{
    auto place = find_place(li);
    if (!place) {
        if (!place.error().empty())
            msg("%s: %s\n", format_name, place.error().c_str());
        return 0;
    }
    // Loaders of the user directory stand in front of those of IDA, whatever they return. If this one always offered an
    // executable, then it would be the choice of batch mode and the preselected one in the dialog, instead of the loader
    // that shows all of the executable. So it needs a word from the user.
    bool is_executable = place->image.container != "image" && place->image.container != "program";
    std::vector<std::string> unknown;
    if (is_executable && !read_options(unknown).executable) {
        if (batch) {
            msg("This executable contains a Bun AOT image. To load only that, start IDA with -Obun_aot:executable\n");
            return 0;
        }
        // In a dialog the user can pick this loader for the executable without the batch option.
        *fileformatname = format_name;
        *processor = place->header.architecture == Architecture::ARM64 ? "arm" : "metapc";
        return 1;
    }
    *fileformatname = format_name;
    *processor = place->header.architecture == Architecture::ARM64 ? "arm" : "metapc";
    return 1 | ACCEPT_FIRST;
}

void idaapi load_file(linput_t* li, ushort, const char*)
{
    // loader_failure() does not return and does not run destructors either, so nothing here must rely on them.
    auto place = find_place(li);
    if (!place)
        loader_failure("%s", place.error().c_str());
    const Header& header = place->header;
    std::vector<std::string> unknown;
    const Options options = read_options(unknown);
    for (const std::string& word : unknown)
        msg("%s: option %s means nothing\n", format_name, word.c_str());

    set_processor_type(header.architecture == Architecture::ARM64 ? "arm" : "metapc", SETPROC_LOADER);
    inf_set_app_bitness(64);
    set_compiler_id(COMP_GNU);
    const uint64_t base = choose_base(options, header, place->image);
    if (base > BADADDR - header.size)
        loader_failure("The image does not fit behind %llX", static_cast<unsigned long long>(base));
    set_imagebase(static_cast<ea_t>(base));

    auto image = Image::create(read_bytes(li, place->image.offset, header.size));
    if (!image)
        loader_failure("%s", image.error().c_str());
    const auto start = std::chrono::steady_clock::now();
    std::optional<Analysis> analysis;
    try {
        analysis.emplace(*image, [](std::string_view step) {
            replace_wait_box("%s", std::string(step).c_str());
            if (user_cancelled())
                loader_failure("Cancelled");
        }, options.topics, options.handlers);
    } catch (const std::exception& error) {
        loader_failure("Cannot analyze the image: %s", error.what());
    }
    msg("Analyzing the image: %.1f s\n", std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
    write_database(li, place->image.offset, static_cast<ea_t>(base), *image, *analysis, options);
}

// Called when segments have moved. For the whole program, `from` is BADADDR and `to` the distance; the segments have
// their new addresses by then, but the image base of the database is still the old one.
int idaapi move_segm(ea_t from, ea_t to, asize_t, const char*)
{
    // Rebase calls this once per segment, with its old and new addresses, after the bytes have moved. Only the header
    // segment starts with the magic, so patching there happens once.
    if (from != BADADDR && move_addresses(to, static_cast<adiff_t>(to - from)))
        return 1;
    // Rebase with MSF_FIXONCE (whole program): `from` is BADADDR and `to` the distance.
    for (int index = 0; from == BADADDR && index < get_segm_qty(); ++index) {
        if (move_addresses(getnseg(index)->start_ea, static_cast<adiff_t>(to)))
            break;
    }
    return 1;
}

} // namespace

// Exports the definition below, which has no way to say so itself without a warning from g++.
idaman loader_t ida_module_data LDSC;

loader_t LDSC = {
    IDP_INTERFACE_VERSION,
    0,
    accept_file,
    load_file,
    nullptr,
    move_segm,
    nullptr,
};

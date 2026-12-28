// IDA loader for the ahead-of-time compiled images of Bun; see aot_image.hpp for the format.
#include "aot_image.hpp"

#include <ida.hpp>
#include <idp.hpp>
#include <auto.hpp>
#include <bytes.hpp>
#include <diskio.hpp>
#include <entry.hpp>
#include <funcs.hpp>
#include <kernwin.hpp>
#include <loader.hpp>
#include <name.hpp>
#include <segment.hpp>
#include <segregs.hpp>
#include <ua.hpp>
#include <typeinf.hpp>

#include <algorithm>
#include <expected>
#include <format>
#include <ranges>
#include <string>
#include <vector>

// This file calls some functions that SDK 9.4 deprecates (add_segm_ex, add_func_ex). Their replacements are missing
// from IDA 9.3, which would then refuse to load the plugin at all.

namespace bunaot {
void annotate_literals(const Image&);
}

namespace {

using namespace bunaot;

constexpr char format_name[] = "Bun AOT image (JavaScriptCore)";
constexpr int name_flags = SN_NOCHECK | SN_NOWARN | SN_FORCE;

std::vector<uint8_t> read_bytes(linput_t* li, size_t size)
{
    std::vector<uint8_t> bytes(size);
    qlseek(li, 0);
    ssize_t count = qlread(li, bytes.data(), bytes.size());
    bytes.resize(count > 0 ? static_cast<size_t>(count) : 0);
    return bytes;
}

std::expected<Header, std::string> read_header(linput_t* li)
{
    uint64_t size = static_cast<uint64_t>(qlsize(li));
    return Image::read_header(read_bytes(li, std::min<uint64_t>(size, Header::max_size)), size);
}

int idaapi accept_file(qstring* fileformatname, qstring* processor, linput_t* li, const char*)
{
    static constexpr std::string_view magic = "BUNAOT01";
    char start[magic.size()];
    qlseek(li, 0);
    if (qlread(li, start, sizeof(start)) != sizeof(start) || std::string_view(start, sizeof(start)) != magic)
        return 0;
    auto header = read_header(li);
    if (!header) {
        msg("%s: %s\n", format_name, header.error().c_str());
        return 0;
    }
    *fileformatname = format_name;
    *processor = header->architecture == Architecture::ARM64 ? "arm" : "metapc";
    return 1 | ACCEPT_FIRST;
}

class Loader {
public:
    Loader(linput_t* li, const Image& image)
        : m_input(li)
        , m_image(image)
        , m_base(static_cast<ea_t>(image.header().address))
        , m_code(m_base + static_cast<ea_t>(image.header().code_offset))
    {
    }

    void load()
    {
        create_segments();
        create_types();
        create_functions();
        create_names();
        create_strings();
        annotate_literals(m_image);
        create_entry_points();
        describe_image();
    }

private:
    void create_segments()
    {
        for (const Region& region : m_image.regions()) {
            segment_t segment;
            segment.start_ea = m_base + region.start;
            segment.end_ea = m_base + region.end;
            segment.sel = setup_selector(0);
            segment.bitness = 2;
            segment.align = saRelByte;
            segment.comb = scPub;
            segment.type = region.is_code ? SEG_CODE : SEG_DATA;
            segment.perm = region.is_code ? SEGPERM_READ | SEGPERM_EXEC : SEGPERM_READ;
            // The image says where its functions are, and there is nothing to find in the metadata.
            constexpr int flags = ADDSEG_NOAA | ADDSEG_NOTRUNC;
            if (!add_segm_ex(&segment, region.name.c_str(), region.is_code ? "CODE" : "CONST", flags))
                loader_failure("Cannot create segment %s", region.name.c_str());
            if (!file2base(m_input, static_cast<qoff64_t>(region.start), segment.start_ea, segment.end_ea, FILEREG_PATCHABLE))
                loader_failure("Cannot read segment %s", region.name.c_str());
        }
    }

    void create_functions()
    {
        // From the back: a stub can run into the next one, which must be a function by then to not become part of it.
        // Everything else has an end, and IDA is far slower if it gets hundreds of thousands of functions in this order.
        for (const CodeItem& item : m_image.items() | std::views::reverse) {
            if (item.kind == ItemKind::Stub)
                create_function(item);
        }
        for (const CodeItem& item : m_image.items()) {
            if (item.kind != ItemKind::Stub)
                create_function(item);
        }
        if (m_failed_functions)
            msg("%zu of %zu functions could not be created\n", m_failed_functions, m_image.items().size());
    }

    void create_function(const CodeItem& item)
    {
        if (++m_done_functions % 16384 == 0) {
            replace_wait_box("Creating functions: %zu of %zu", m_done_functions, m_image.items().size());
            if (user_cancelled())
                loader_failure("Cancelled");
        }
        func_t function(m_code + item.code_start, item.code_end ? m_code + item.code_end : BADADDR);
        if (item.noreturn)
            function.flags |= FUNC_NORET;
        if (!item.name.empty())
            set_name(function.start_ea, item.name.c_str(), name_flags);
        // IDA refuses a function whose first instruction does not exist yet. The analysis creates the others.
        if (!create_insn(function.start_ea) || !add_func_ex(&function)) {
            ++m_failed_functions;
            return;
        }
        if (std::string description = m_image.describe(item); !description.empty())
            set_func_cmt(&function, description.c_str(), false);
    }

    void create_types()
    {
        const Header& header = m_image.header();
        std::string sections;
        for (std::string_view name : section_names)
            sections += std::format("  AOTRange {};\n", name);
        std::string text = std::format(R"(
struct AOTRange {{ unsigned int offset; unsigned int size; }};
struct AOTStringHeader {{
  unsigned int refCount; unsigned int length; const void *characters; unsigned int hashAndFlags; unsigned int unused;
}};
struct AOTSections {{
{}}};
struct AOTImageHeader {{
  char magic[8];
  unsigned __int64 stamp;
  unsigned char identity[16];
  unsigned __int64 size;
  unsigned __int64 codeOffset;
  unsigned __int64 codeSize;
  unsigned __int64 address;
  unsigned __int64 executableSize;
  unsigned int formatVersion;
  unsigned int sizeOfCodeOfStart;
  unsigned char options[16];
  double sizeClassProgression;
  unsigned int markedBlockCageShift;
  unsigned int reserved;
  AOTSections sections;
  unsigned int functionCount;
  unsigned int maxRegExpOutputSize;
  unsigned int functionsEnd;
  unsigned int codeGranuleShift;
  unsigned int sharedCodeSize;
  AOTRange webAssemblyCode;
  AOTRange ffiCode;
  unsigned int regExpCodeOffset;
  AOTRange constants;
  unsigned int flags;
  unsigned int entriesUsed[{}];
  unsigned int singleReturnSites[20];
  unsigned int numberOfStubsFoundByKey;
  unsigned int lastShape;
  unsigned int endOfClosureNumbers;
  unsigned int endOfIdentifiers;
  unsigned int endOfStringHeaders;
  unsigned int numberOfStringWords;
  unsigned int numberOfCodedTexts;
  unsigned int numberOfPlacedConstants;
}};
)", sections, header.entries_used_words);

        // Compiled code keeps a pointer to the instance in a register; the table of native functions is its first field.
        if (auto entries = m_image.runtime_entries(); !entries.empty()) {
            text += "struct AOTRuntimeTable {\n";
            for (std::string_view entry : entries)
                text += std::format("  void *{};\n", entry);
            text += "};\nstruct AOTInstance { AOTRuntimeTable *runtime; };\n";
        }
        if (int errors = parse_decls(get_idati(), text.c_str(), msg, HTI_DCL | HTI_PAKDEF))
            msg("%d errors in the types of the image\n", errors);
        apply_cdecl(get_idati(), m_base, "AOTImageHeader aot_header;");
        set_name(m_base, "aot_header", name_flags);
    }

    void create_names()
    {
        for (const ProgramTable& table : m_image.program_tables()) {
            ea_t ea = m_base + table.offset;
            set_name(ea, std::format("pt_{}", table.name).c_str(), name_flags);
            set_cmt(ea, std::format("{} elements", table.count).c_str(), false);
        }
    }

    void create_strings()
    {
        constexpr uint32_t shortest = 4;
        for (const TextRange& text : m_image.texts()) {
            if (text.size >= shortest)
                create_strlit(m_base + text.offset, text.size, text.is_16bit ? STRTYPE_C_16 : STRTYPE_C);
        }
    }

    void create_entry_points()
    {
        for (const EntryPoint& entry : m_image.entry_points()) {
            ea_t ea = m_code + entry.code_start;
            add_entry(ea, ea, get_name(ea).c_str(), true);
        }
    }

    void describe_image()
    {
        const Header& header = m_image.header();
        std::string identity;
        for (uint8_t byte : header.identity)
            identity += std::format("{:02x}", byte);
        add_pgm_cmt("Bun AOT image, format %u, identity %s", header.format_version, identity.c_str());
        add_pgm_cmt("Metadata at 0x%llX, code at 0x%llX", static_cast<unsigned long long>(m_base), static_cast<unsigned long long>(m_code));
        size_t functions = 0;
        size_t named = 0;
        for (const CodeItem& item : m_image.items()) {
            functions += item.kind == ItemKind::Function;
            named += item.kind == ItemKind::Function && !item.name.empty();
        }
        msg("%s: format %u, code at 0x%llX, %zu JavaScript functions, of which %zu have a name\n", format_name,
            header.format_version, static_cast<unsigned long long>(m_code), functions, named);
        for (const std::string& warning : m_image.warnings())
            msg("%s: %s\n", format_name, warning.c_str());
    }

    linput_t* m_input;
    const Image& m_image;
    ea_t m_base;
    ea_t m_code;
    size_t m_done_functions { 0 };
    size_t m_failed_functions { 0 };
};

void idaapi load_file(linput_t* li, ushort, const char*)
{
    // loader_failure() does not return and does not run destructors either, so nothing here must rely on them.
    auto header = read_header(li);
    if (!header)
        loader_failure("%s", header.error().c_str());

    set_processor_type(header->architecture == Architecture::ARM64 ? "arm" : "metapc", SETPROC_LOADER);
    inf_set_app_bitness(64);
    set_compiler_id(COMP_GNU);
    set_imagebase(static_cast<ea_t>(header->address));

    auto image = Image::create(read_bytes(li, header->code_offset), static_cast<uint64_t>(qlsize(li)));
    if (!image)
        loader_failure("%s", image.error().c_str());
    Loader(li, *image).load();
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
    nullptr,
    nullptr,
};

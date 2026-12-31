#include <chrono> // before pro.h
#include "database.hpp"

#include "database_types.hpp"
#include "decompiler.hpp"

#include <auto.hpp>
#include <bytes.hpp>
#include <dirtree.hpp>
#include <entry.hpp>
#include <funcs.hpp>
#include <kernwin.hpp>
#include <lines.hpp>
#include <loader.hpp>
#include <name.hpp>
#include <segment.hpp>
#include <segregs.hpp>
#include <strlist.hpp>
#include <ua.hpp>
#include <xref.hpp>

#include <algorithm>
#include <format>
#include <map>
#include <ranges>
#include <unordered_map>

// This file calls some functions that SDK 9.4 deprecates (add_segm_ex, add_func_ex). Their replacements are missing
// from IDA 9.3, which would then refuse to load the plugin at all.

namespace bunaot {

namespace {

constexpr int name_flags = SN_NOCHECK | SN_NOWARN | SN_FORCE;

// IDA keeps no more than this of a comment, and cuts it anywhere.
std::string shortened(const std::string& comment)
{
    constexpr size_t longest = 1020;
    if (comment.size() <= longest)
        return comment;
    size_t end = longest - 3;
    while (end && (static_cast<uint8_t>(comment[end]) & 0xc0) == 0x80)
        --end;
    return comment.substr(0, end) + "...";
}

class Writer {
public:
    Writer(linput_t* input, uint64_t offset, ea_t base, const Image& image, const Analysis& analysis, const Options& options)
        : m_input(input)
        , m_offset(offset)
        , m_base(base)
        , m_code(base + static_cast<ea_t>(image.header().code_offset))
        , m_image(image)
        , m_analysis(analysis)
        , m_options(options)
    {
    }

    void write()
    {
        configure_analysis();
        // Most strings have a comment or a name where they are used. Names that IDA makes of their first characters would
        // hide the others in the list, and IDA 9.3 needs half a minute to make them unique.
        const bool names_strings = inf_strlit_names();
        inf_set_strlit_names(false);
        run("Creating segments", &Writer::create_segments);
        run("Creating names", &Writer::create_names);
        run("Creating types", &Writer::create_types);
        run("Creating functions", &Writer::create_functions);
        run("Describing functions", &Writer::describe_functions);
        if (m_options.prototypes)
            run("Setting prototypes", &Writer::set_prototypes);
        if (m_options.folders)
            run("Sorting functions into folders", &Writer::create_folders);
        run("Creating instructions", &Writer::create_instructions);
        run("Creating data", &Writer::create_data);
        if (m_options.strings)
            run("Creating strings", &Writer::create_strings);
        if (m_options.references)
            run("Creating references", &Writer::create_references);
        if (m_options.operands)
            run("Setting operands", &Writer::set_operands);
        run("Creating comments", &Writer::create_comments);
        if (m_options.lines)
            run("Creating lines", &Writer::create_lines);
        if (m_options.registers || m_options.prototypes || m_options.pseudocode)
            run("Preparing the decompiler", &Writer::prepare_decompiler);
        run("Creating entry points", &Writer::create_entry_points);
        inf_set_strlit_names(names_strings);
        describe_image();
    }

private:
    void run(const char* name, void (Writer::*step)())
    {
        replace_wait_box("%s", name);
        m_step = name;
        auto start = std::chrono::steady_clock::now();
        (this->*step)();
        msg("%s: %.1f s\n", name, std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
    }

    // Creating an instruction again would analyze it again.
    static bool make_code(ea_t ea) { return is_code(get_flags(ea)) || create_insn(ea); }

    // For long loops; loader_failure() does not return.
    void check_for_cancel(size_t done, size_t count)
    {
        if (done % 16384)
            return;
        replace_wait_box("%s: %zu of %zu", m_step, done, count);
        if (user_cancelled())
            loader_failure("Cancelled");
    }

    void configure_analysis()
    {
        // Code has no addresses in immediates and displacements: it finds data relative to rip or to the instance. IDA
        // would take thousands of numbers for addresses, above all in an image that is loaded at 0.
        // Which functions never return is known: the compiler puts a trap behind their calls. IDA would find more, but the
        // body of an async function that always throws does return: the engine leaves its frame with a rejected promise
        // (runtime/AOTUnwinding.cpp: finishInRejectingStub). The code behind calls of it would be lost.
        inf_set_af(inf_get_af() & ~(AF_IMMOFF | AF_DREFOFF | AF_ANORET));
        // No name is mangled, but the end of js_InputHandler__is looks like the types of arguments.
        inf_set_demnames(DEMNAM_NONE);
    }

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
            const qoff64_t offset = static_cast<qoff64_t>(m_offset + region.start);
            if (!file2base(m_input, offset, segment.start_ea, segment.end_ea, FILEREG_PATCHABLE))
                loader_failure("Cannot read segment %s", region.name.c_str());
            segment_info_t info;
            if (get_segment_info(&info, segment.start_ea)) {
                std::string role;
                bgcolor_t color = 0xFFFFFF;
                if (region.name == "header") {
                    role = m_image.header().format_version >= 10
                        ? std::format("Bun AOT image header, format {}, {}, position independent",
                              m_image.header().format_version, m_image.is_x86() ? "x86-64" : "ARM64")
                        : std::format("Bun AOT image header, format {}, {}, linked at 0x{:X}", m_image.header().format_version,
                              m_image.is_x86() ? "x86-64" : "ARM64", m_image.header().address);
                    color = 0xE6E6FA;
                } else if (region.name == "functions") {
                    role = "compiled JavaScript functions";
                    color = 0xF0F7FF;
                } else if (region.name == "stubs") {
                    role = "shared stubs and thunks";
                    color = 0xFFEEF4;
                } else if (region.name == "wasm") {
                    role = "WebAssembly code";
                    color = 0xF0E8FF;
                } else if (region.name == "ffi") {
                    role = "FFI invoke and callback code";
                    color = 0xE0F7FA;
                } else if (region.name == "regexp") {
                    role = "RegExp code";
                    color = 0xFFFDE0;
                } else if (region.name == "constants") {
                    role = "constants behind the code";
                    color = 0xFFF3E0;
                } else if (region.name == "code_rodata" || region.name == "code_tail") {
                    role = "read-only data and tail of the code";
                    color = 0xF7F7E8;
                } else {
                    role = "image metadata: " + region.name;
                    color = 0xF2F2F2;
                }
                info.set_cmt_reg(std::format("0x{:X}..0x{:X} ({} bytes): {}", region.start, region.end,
                                     region.end - region.start, role).c_str());
                info.set_color(color);
                set_segment_info(&info);
            }
        }
    }

    void create_types()
    {
        m_types.declare(m_analysis.declarations);
        for (const EnumType& type : m_analysis.enums)
            m_types.create(type);
        if (!m_options.types)
            return;
        size_t done = 0;
        size_t failed = 0;
        for (const StructType& type : m_analysis.types) {
            check_for_cancel(++done, m_analysis.types.size());
            failed += !m_types.create(type);
        }
        if (failed)
            msg("%zu of %zu types of objects could not be created\n", failed, m_analysis.types.size());
    }

    // IDA 9.3 moves all names behind one that it inserts, so they come in ascending order, and those of functions as well.
    void create_names()
    {
        const std::vector<DataName>& names = m_analysis.notes.names;
        auto name = names.begin();
        auto create_until = [&](ea_t end) {
            for (; name != names.end() && m_base + name->at < end; ++name)
                set_name(m_base + name->at, name->name.c_str(), name_flags);
        };
        size_t done = 0;
        for (const CodeItem& item : m_analysis.code) {
            check_for_cancel(++done, m_analysis.code.size());
            create_until(m_code + item.code_start);
            if (!item.name.empty())
                set_name(m_code + item.code_start, item.name.c_str(), name_flags);
        }
        create_until(BADADDR);
    }

    // IDA moves everything behind a function that it inserts, so they come in ascending order as far as possible. But a stub
    // without an end can run into what follows, which must be a function by then to not become part of it. So a run of
    // stubs without ends comes from the back, and behind the function that follows it.
    void create_functions()
    {
        const std::vector<CodeItem>& code = m_analysis.code;
        // create_insn() removes a function right behind the instruction together with its name, such as the stub that an
        // entry of one instruction runs into. So the first instructions of all functions are there before any of them, and
        // the last ones of those that run into the next, which have a reference to it.
        for (const CodeItem& item : code)
            make_code(m_code + item.code_start);
        for (const Reference& reference : m_analysis.notes.references) {
            if (reference.kind == ReferenceKind::Jump)
                make_code(m_base + reference.from);
        }
        for (size_t first = 0; first < code.size();) {
            size_t last = first;
            while (last < code.size() && !code[last].code_end)
                ++last;
            if (last < code.size())
                create_function(last);
            for (size_t index = last; index-- > first;)
                create_function(index);
            first = last + 1;
        }
        if (m_unknown_functions)
            msg("%zu functions start with something that this IDA does not take for an instruction\n", m_unknown_functions);
        if (m_failed_functions)
            msg("%zu of %zu functions could not be created\n", m_failed_functions, code.size());

        size_t failed = 0;
        for (const CodeTail& tail : m_analysis.tails) {
            func_t* function = get_func(m_code + tail.function);
            const ea_t start = m_code + tail.code_start;
            failed += !(function && make_code(start) && append_func_tail(function, start, m_code + tail.code_end));
        }
        if (failed)
            msg("%zu of %zu pieces could not be joined with their functions\n", failed, m_analysis.tails.size());
    }

    void create_function(size_t index)
    {
        check_for_cancel(++m_done_functions, m_analysis.code.size());
        const CodeItem& item = m_analysis.code[index];
        const uint32_t expected_end = item.code_end ? item.code_end : m_analysis.end_of(m_image, index);
        func_t function(m_code + item.code_start,
            expected_end > item.code_start ? m_code + expected_end : BADADDR);
        if (item.noreturn)
            function.flags |= FUNC_NORET;
        if (item.is_jump)
            function.flags |= FUNC_THUNK;
        if (item.kind == ItemKind::Stub || item.kind == ItemKind::Thunk || item.kind == ItemKind::RegExp
            || item.kind == ItemKind::FFI || item.kind == ItemKind::WebAssembly)
            function.flags |= FUNC_LIB;
        if (item.kind == ItemKind::Handler) {
            if (item.handler_kind == 1)
                function.flags |= FUNC_CATCH;
            else if (item.handler_kind == 2)
                function.flags |= FUNC_UNWIND;
        }
        // IDA refuses a function whose first instruction does not exist yet. The analysis creates the others.
        if (!make_code(function.start_ea)) {
            // A stub that nobody can call is only a trap, and IDA 9.3 does not know that of ARM64.
            create_dword(function.start_ea, sizeof(uint32_t));
            set_cmt(function.start_ea, shortened(item.comment).c_str(), false);
            ++m_unknown_functions;
            return;
        }
        bool is_made = add_func_ex(&function);
        if (!is_made && !item.code_end) {
            // IDA found no end, since it does not know an instruction. So all code in front of the next stub belongs to it.
            function.end_ea = m_code + m_analysis.end_of(m_image, index);
            is_made = add_func_ex(&function);
        }
        m_failed_functions += !is_made;
    }

    void describe_functions()
    {
        for (const CodeItem& item : m_analysis.code) {
            if (item.comment.empty())
                continue;
            const ea_t start = m_code + item.code_start;
            const func_t* function = get_func(start);
            if (!function || function->start_ea != start)
                continue;
            // IDA makes a function that is only a RET behind other code anew, without its comment.
            constexpr uint32 ret = 0xd65f03c0;
            if (!m_image.is_x86() && item.code_end == item.code_start + 4 && get_dword(start) == ret)
                set_cmt(start, shortened(item.comment).c_str(), false);
            else
                set_func_cmt(function, item.comment.c_str(), false);
        }
    }

    void set_prototypes()
    {
        size_t done = 0;
        std::unordered_map<std::string_view, tinfo_t> types; // there are few different ones
        std::vector<std::string_view> refused;
        for (const CodeItem& item : m_analysis.code) {
            check_for_cancel(++done, m_analysis.code.size());
            if (item.prototype.empty())
                continue;
            auto [known, is_new] = types.try_emplace(item.prototype);
            if (is_new && !parse_decl(&known->second, nullptr, get_idati(), (item.prototype + ";").c_str(), PT_SIL))
                refused.push_back(item.prototype);
            if (!known->second.empty()) // a guess of the decompiler would replace a type that is not definite
                apply_tinfo(m_code + item.code_start, known->second, TINFO_DEFINITE);
        }
        if (!refused.empty())
            msg("%zu types of functions cannot be parsed, such as %s\n", refused.size(), std::string(refused[0]).c_str());
    }

    void create_folders()
    {
        dirtree_t* tree = get_std_dirtree(DIRTREE_FUNCS);
        std::map<std::string_view, std::vector<ea_t>> folders;
        for (const CodeItem& item : m_analysis.code) {
            if (!item.folder.empty())
                folders[item.folder].push_back(m_code + item.code_start);
        }
        size_t done = 0;
        for (const auto& [name, functions] : folders) {
            check_for_cancel(++done, folders.size());
            std::string path = "/" + std::string(name);
            tree->mkdir(path.c_str());
            if (tree->chdir(path.c_str()) != DTE_OK)
                continue;
            for (ea_t function : functions)
                tree->link(function);
        }
        tree->chdir("/");
    }

    // Those that the analysis would not find. The rest is left to it.
    void create_instructions()
    {
        // IDA 9.3 does not know the instruction UDF, and newer ones let no code go on behind it. Without the patch, the
        // decompiler loses the result of the call in front of the number.
        for (uint32_t number : m_analysis.numbers_in_code) {
            const ea_t ea = m_code + number;
            const uint32 value = get_dword(ea);
            if (m_options.patches) {
                constexpr uint32 nop = 0xd503201f;
                patch_dword(ea, nop);
            }
            if (!create_insn(ea))
                create_dword(ea, sizeof(value));
            set_cmt(ea, std::format("{}, a number for the function called here", value).c_str(), false);
            if (!m_options.patches && make_code(ea - 4) && make_code(ea + 4))
                add_cref(ea - 4, ea + 4, static_cast<cref_t>(fl_JN | XREF_USER));
        }
        if (m_options.patches && !m_analysis.numbers_in_code.empty()) {
            msg("%zu numbers behind calls are NOP in the database now, since the decompiler would take them for traps; "
                "the option no-patches leaves them as they are\n", m_analysis.numbers_in_code.size());
        }
        for (uint32_t place : m_analysis.hidden_code)
            make_code(m_code + place);
    }

    void create_strings()
    {
        // The list of strings searches all of the image otherwise, and finds text in numbers and in code.
        if (auto* setup = const_cast<strwinsetup_t*>(get_strlist_options())) {
            setup->display_only_existing_strings = 1;
            setup->minlen = 4;
            setup->strtypes.clear();
            setup->strtypes.push_back(STRTYPE_C);
            setup->strtypes.push_back(STRTYPE_C_16);
        }
        constexpr uint32_t shortest = 4;
        for (const TextRange& text : m_image.texts()) {
            ea_t ea = m_base + text.offset;
            ea_t end = ea + text.size;
            if (text.size < shortest || !is_unknown(get_flags(ea)) || next_head(ea, end) != BADADDR)
                continue; // it is data by now, such as the source of functions
            create_strlit(ea, text.size, text.is_16bit ? STRTYPE_C_16 : STRTYPE_C);
        }
    }

    // The first place in (start, end) with a name, a comment or a reference, which only shows if an item starts there.
    uint64_t next_note(uint64_t start, uint64_t end) const
    {
        auto look = [&](const auto& notes, auto member) {
            auto next = std::ranges::upper_bound(notes, start, {}, member);
            if (next != notes.end())
                end = std::min(end, (*next).*member);
        };
        look(m_analysis.notes.comments, &Comment::at);
        look(m_analysis.notes.names, &DataName::at);
        look(m_analysis.notes.lines, &Line::at);
        look(m_analysis.notes.references, &Reference::from);
        return end;
    }

    void create_data()
    {
        size_t done = 0;
        const std::vector<DataItem>& items = m_analysis.notes.data;
        for (size_t index = 0; index < items.size(); ++index) {
            check_for_cancel(++done, items.size());
            const DataItem& item = items[index];
            const DatabaseTypes::Element& element = m_types.element(item.type);
            if (!element.size)
                continue;
            // Items inside of this one, such as a function in the source of another, cut it into pieces.
            const uint64_t end = item.at + item.count * element.size;
            uint64_t start = item.at;
            for (size_t inner = index + 1; inner < items.size() && items[inner].at < end;) {
                create_elements(start, items[inner].at, element);
                const uint64_t inner_end = items[inner].at + items[inner].count * m_types.element(items[inner].type).size;
                start = std::max(start, item.at + round_up(inner_end - item.at, element.size));
                auto behind = std::span(items).subspan(inner + 1);
                auto next = std::ranges::lower_bound(behind, inner_end, {}, &DataItem::at);
                inner += 1 + static_cast<size_t>(next - behind.begin());
            }
            create_elements(start, end, element);
        }
    }

    // As few arrays as notes at their elements allow.
    void create_elements(uint64_t start, uint64_t end, const DatabaseTypes::Element& element)
    {
        while (start < end && end - start >= element.size) {
            uint64_t next = next_note(start, end);
            uint64_t count = std::max<uint64_t>((next - start) / element.size, 1);
            ea_t ea = m_base + start;
            asize_t size = count * element.size;
            if (element.type.is_char()) {
                create_strlit(ea, size, STRTYPE_C); // with a type, IDA looks for the end of the text itself
            } else if (element.flags) {
                ::create_data(ea, element.flags, size, element.id);
            } else {
                tinfo_t array = element.type;
                if (count > 1)
                    array.create_array(element.type, static_cast<uint32_t>(count));
                apply_tinfo(ea, array, TINFO_DEFINITE);
            }
            start += size;
        }
    }

    void create_references()
    {
        size_t done = 0;
        for (const Reference& reference : m_analysis.notes.references) {
            check_for_cancel(++done, m_analysis.notes.references.size());
            ea_t from = m_base + reference.from;
            ea_t to = m_base + reference.to;
            if (reference.kind == ReferenceKind::Data) {
                if (reference.from >= m_image.header().code_offset)
                    make_code(from);
                add_dref(from, to, static_cast<dref_t>(dr_I | XREF_USER));
                continue;
            }
            // The analysis drops a flow that does not lead from an instruction to an instruction.
            if (!make_code(from) || !make_code(to))
                continue;
            // From a call to the handler of its exceptions. If this was a flow, the decompiler would take the handler for
            // the callee where the instruction does not name one.
            insn_t instruction;
            if (reference.kind == ReferenceKind::Jump && decode_insn(&instruction, from) && is_call_insn(instruction))
                add_dref(from, to, static_cast<dref_t>(dr_I | XREF_USER));
            else
                add_cref(from, to, static_cast<cref_t>((reference.kind == ReferenceKind::Call ? fl_CN : fl_JN) | XREF_USER));
        }
    }

    void set_operands()
    {
        size_t done = 0;
        for (const Operand& operand : m_analysis.notes.operands) {
            check_for_cancel(++done, m_analysis.notes.operands.size());
            // On bytes that are no instruction yet, these functions would make data.
            insn_t instruction;
            if (!make_code(m_base + operand.at) || !decode_insn(&instruction, m_base + operand.at))
                continue;
            const tinfo_t& type = m_types.named(operand.type);
            if (type.empty())
                continue;
            switch (operand.kind) {
            case OperandKind::Member: {
                tid_t path = m_types.id_of(operand.type);
                op_stroff(instruction, operand.number, &path, 1, operand.delta);
                break;
            }
            case OperandKind::Constant:
                op_enum(instruction.ea, operand.number, m_types.id_of(operand.type));
                break;
            case OperandKind::Callee: {
                tinfo_t pointer = type;
                if (!type.is_ptr())
                    pointer.create_ptr(type);
                set_op_tinfo(instruction.ea, operand.number, &pointer);
                break;
            }
            }
        }
        if (const std::vector<std::string_view>& missing = m_types.missing(); !missing.empty() && m_options.types)
            msg("%zu types that operands need are missing, such as %s\n", missing.size(), std::string(missing[0]).c_str());
    }

    void create_comments()
    {
        size_t done = 0;
        for (const Comment& comment : m_analysis.notes.comments) {
            check_for_cancel(++done, m_analysis.notes.comments.size());
            const ea_t ea = m_base + comment.at;
            const ea_t start = start_of_constant(ea);
            qstring earlier;
            const bool is_second = start != ea && get_cmt(&earlier, start, false) > 0;
            set_cmt(start, shortened((is_second ? std::string(earlier.c_str()) + '\n' : "") + comment.text).c_str(), false);
        }
    }

    // ARM64: the analysis joins the instructions that put a constant together (movz, movk) and drops a comment inside.
    ea_t start_of_constant(ea_t ea) const
    {
        constexpr uint32 operation = 0x7f800000;
        constexpr uint32 movk = 0x72800000;
        constexpr uint32 movz = 0x52800000;
        constexpr uint32 result = 0x1f;
        ea_t start = ea;
        while (!m_image.is_x86() && start > m_code && (get_dword(start) & operation) == movk) {
            const uint32 previous = get_dword(start - 4);
            const bool is_part = (previous & operation) == movk || (previous & operation) == movz;
            if (!is_part || (previous ^ get_dword(start)) & result)
                return ea;
            start -= 4;
        }
        return start;
    }

    void create_lines()
    {
        for (const Line& line : m_analysis.notes.lines)
            add_extra_cmt(m_base + line.at, true, "%s", line.text.c_str());
    }

    void prepare_decompiler()
    {
        if (!start_decompiler(m_image.is_x86())) {
            msg("There is no decompiler, or it is too old for names and comments from this loader\n");
            return;
        }
        auto progress = [this](size_t done, size_t count) { check_for_cancel(done, count); };
        if (m_options.registers)
            name_registers(m_code, m_image, m_analysis, m_options.prototypes, progress);
        if (m_options.prototypes)
            type_stack_arrays(m_code, m_analysis);
        if (m_options.pseudocode)
            write_pseudocode_comments(m_code, m_analysis, progress);
    }

    void create_entry_points()
    {
        for (const Analysis::EntryPoint& entry : m_analysis.entry_points) {
            ea_t ea = m_code + entry.code_start;
            std::string name = entry.module.empty() ? std::string(get_name(ea).c_str()) : entry.module;
            add_entry(ea, ea, name.c_str(), true);
        }
        // Where the disassembly opens: the lowest entry point, usually the main module.
        if (!m_analysis.entry_points.empty()) {
            inf_set_start_ea(m_code + m_analysis.entry_points.front().code_start);
            inf_set_start_ip(inf_get_start_ea());
            inf_set_start_cs(0);
        }
    }

    void describe_image()
    {
        const Header& header = m_image.header();
        std::string identity;
        for (uint8_t byte : header.identity)
            identity += std::format("{:02x}", byte);
        add_pgm_cmt("Bun AOT image, format %u, identity %s", header.format_version, identity.c_str());
        add_pgm_cmt("%s", std::format("Metadata at 0x{:X}, code at 0x{:X}", m_base, m_code).c_str());
        add_pgm_cmt("%s", std::format("Architecture {}, flags 0x{:08X}, target features 0x{:X}, reference width {}, heap progression {}, code granule 2^{}, max RegExp output {}",
            m_image.is_x86() ? "x86-64" : "ARM64", header.flags, header.target_features,
            header.uses_wide_references() ? "wide" : "narrow", header.size_class_progression, header.code_granule_shift,
            header.max_regexp_output_size).c_str());
        size_t functions = 0;
        size_t named = 0;
        for (const CodeItem& item : m_analysis.code) {
            functions += item.kind == ItemKind::Function;
            named += item.kind == ItemKind::Function && !item.name.empty();
        }
        const Annotations& notes = m_analysis.notes;
        msg("Bun AOT image: format %u, code at 0x%llX, %zu JavaScript functions, of which %zu have a name\n",
            header.format_version, static_cast<unsigned long long>(m_code), functions, named);
        msg("Bun AOT image: %zu comments, %zu references, %zu operands, %zu types of objects\n",
            notes.comments.size(), notes.references.size(), notes.operands.size(), m_analysis.types.size());
        msg("Bun AOT image: a function decompiles to a JUMPOUT until the analysis has reached it. In Python, "
            "f = ida_funcs.get_func(here()); ida_auto.plan_and_wait(f.start_ea, f.end_ea) analyzes the one at the cursor\n");
        for (const std::string& warning : m_analysis.warnings)
            msg("Bun AOT image: %s\n", warning.c_str());
    }

    linput_t* m_input;
    uint64_t m_offset;
    ea_t m_base;
    ea_t m_code;
    const Image& m_image;
    const Analysis& m_analysis;
    const Options& m_options;
    const char* m_step { "" };
    DatabaseTypes m_types;
    size_t m_done_functions { 0 };
    size_t m_unknown_functions { 0 };
    size_t m_failed_functions { 0 };
};

} // namespace

void write_database(linput_t* input, uint64_t offset, ea_t base, const Image& image, const Analysis& analysis,
    const Options& options)
{
    Writer(input, offset, base, image, analysis, options).write();
    if (base != image.header().address)
        move_addresses(base, static_cast<adiff_t>(base - image.header().address));
}

bool move_addresses(ea_t base, adiff_t delta)
{
    // image/AOTImageText.cpp: relocateImage. Everything else in an image is relative.
    std::vector<uint8_t> bytes(Header::max_size);
    if (get_bytes(bytes.data(), static_cast<ssize_t>(bytes.size()), base) != static_cast<ssize_t>(bytes.size()))
        return false;
    std::expected<Header, std::string> header = Image::read_header(bytes, ~uint64_t { 0 });
    if (!header)
        return false;
    // Format 10 has no address in its header and no absolute pointers.
    if (header->format_version >= 10)
        return true;
    // put_, not patch_: these are the bytes of an image that was linked at this address.
    ea_t address = base + Header::offset_of_address;
    put_qword(address, get_qword(address) + delta);
    if (header->string_records())
        return true;
    constexpr uint32_t size_of_string_header = 24;
    constexpr uint32_t offset_of_characters = 8;
    const Range& headers = header->section(Section::StringHeaders);
    for (uint32_t at = 0; at + size_of_string_header <= headers.size; at += size_of_string_header) {
        ea_t characters = base + headers.offset + at + offset_of_characters;
        if (uint64 value = get_qword(characters))
            put_qword(characters, value + delta);
    }
    return true;
}

} // namespace bunaot

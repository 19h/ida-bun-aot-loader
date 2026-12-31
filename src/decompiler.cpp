#include "decompiler.hpp"

#include "arm64.hpp"
#include "x86.hpp"

#include <frame.hpp>
#include <hexrays.hpp>
#include <idp.hpp>
#include <loader.hpp>

#include <algorithm>
#include <format>
#include <span>

namespace bunaot {

namespace {

struct Register {
    uint8_t number;
    const char* processor_name;
    const char* name;
    const char* type;
};

// The frame is one only in handlers, which run in that of their function.
constexpr std::string_view name_of_frame = "frame";
constexpr Register registers_on_x86[] {
    { 13, "r13", "inst", "AOTInstancePointer" },
    { 14, "r14", "cage", "JSCell *" },
    { 5, "rbp", name_of_frame.data(), "char *" },
};
constexpr Register registers_on_arm64[] {
    { 26, "X26", "inst", "AOTInstancePointer" },
    { 25, "X25", "cage", "JSCell *" },
    { 27, "X27", "numberTag", "__int64" },
    { 28, "X28", "notCellMask", "__int64" },
    { 29, "X29", name_of_frame.data(), "char *" },
};

// A bit for each general register that the code reads or writes.
uint32_t registers_used(const Image& image, uint32_t start, uint32_t end)
{
    uint32_t used = 0;
    auto use = [&](uint8_t number) { used |= number < 32 ? 1u << number : 0; };
    const uint64_t limit = std::min<uint64_t>(end, image.code().size());
    if (start >= limit)
        return 0;
    const std::span<const uint8_t> code = image.code().subspan(start, limit - start);
    if (!image.is_x86()) {
        for (uint32_t at = 0; at + 4 <= code.size(); at += 4) {
            const arm64::Instruction word = arm64::decode(load_from<uint32_t>(code, at));
            for (uint8_t number : { word.destination, word.first, word.second, word.third, word.index })
                use(number);
        }
        return used;
    }
    x86::Instruction instruction;
    for (uint32_t at = 0; at < code.size() && x86::decode(code.subspan(at), instruction); at += instruction.length) {
        if (instruction.has_modrm) {
            use(instruction.reg);
            use(instruction.base);
            use(instruction.index);
            if (instruction.mod == 3)
                use(instruction.rm);
            continue;
        }
        if (instruction.map == x86::Map::OneByte
            && ((instruction.opcode >= 0x50 && instruction.opcode <= 0x5f)
                || (instruction.opcode >= 0x90 && instruction.opcode <= 0x97)
                || (instruction.opcode >= 0xb0 && instruction.opcode <= 0xbf)))
            use(instruction.m_low);
    }
    return used;
}

} // namespace

bool start_decompiler(bool is_x86)
{
    return init_hexrays_plugin() || (load_plugin(is_x86 ? "hexx64" : "hexarm") && init_hexrays_plugin());
}

void name_registers(ea_t code, const Image& image, const Analysis& analysis, bool has_prototypes, const Progress& progress)
{
    std::span<const Register> registers = registers_on_x86;
    if (!image.is_x86())
        registers = registers_on_arm64;
    std::vector<lvar_saved_info_t> variables;
    for (const Register& reg : registers) {
        lvar_saved_info_t& variable = variables.emplace_back();
        variable.ll.location.set_reg1(reg2mreg(str2reg(reg.processor_name)));
        variable.name = reg.name;
        variable.size = sizeof(uint64_t);
        parse_decl(&variable.type, nullptr, get_idati(), (std::string(reg.type) + " x;").c_str(), PT_SIL);
    }

    constexpr ItemKind kinds[] { ItemKind::Function, ItemKind::Handler, ItemKind::Part, ItemKind::Stub, ItemKind::Thunk,
        ItemKind::RegExp, ItemKind::FFI, ItemKind::WebAssembly };
    std::vector<CodeTail> tails = analysis.tails;
    std::ranges::stable_sort(tails, {}, &CodeTail::function);
    auto tail = tails.begin();
    for (size_t index = 0; index < analysis.code.size(); ++index) {
        progress(index, analysis.code.size());
        const CodeItem& item = analysis.code[index];
        const bool has_arguments = has_prototypes && item.prototype.contains("inst@");
        if (!std::ranges::contains(kinds, item.kind) || has_arguments)
            continue;
        const bool is_handler = item.kind == ItemKind::Handler;
        // The decompiler prints a line for each variable that it does not find.
        uint32_t used = registers_used(image, item.code_start, analysis.end_of(image, index));
        tail = std::find_if(tail, tails.end(), [&](const CodeTail& next) { return next.function >= item.code_start; });
        for (; tail != tails.end() && tail->function == item.code_start; ++tail)
            used |= registers_used(image, tail->code_start, tail->code_end);
        const ea_t function = code + item.code_start;
        for (size_t number = 0; number < registers.size(); ++number) {
            if (!(used >> registers[number].number & 1) || (registers[number].name == name_of_frame && !is_handler))
                continue;
            variables[number].ll.defea = function;
            modify_user_lvar_info(function, MLI_NAME | MLI_TYPE, variables[number]);
            add_func_regvar(function, function, code + analysis.end_of(image, index), registers[number].processor_name,
                registers[number].name, nullptr);
        }
    }
}

void type_stack_arrays(ea_t code, const Analysis& analysis)
{
    for (const StackArray& array : analysis.stack_arrays) {
        lvar_saved_info_t variable;
        variable.ll.location.set_stkoff(array.offset); // the decompiler counts from the lowest place as well
        variable.ll.defea = code + array.function;
        variable.size = ssize_t { array.count } * 8;
        const std::string type = std::format("JSValue x[{}];", array.count);
        if (parse_decl(&variable.type, nullptr, get_idati(), type.c_str(), PT_SIL))
            modify_user_lvar_info(code + array.function, MLI_TYPE, variable);
    }
}

void write_pseudocode_comments(ea_t code, const Analysis& analysis, const Progress& progress)
{
    size_t done = 0;
    auto comment = analysis.pseudocode.begin();
    while (comment != analysis.pseudocode.end()) {
        progress(done, analysis.pseudocode.size());
        const uint32_t function = comment->function;
        user_cmts_t comments;
        for (; comment != analysis.pseudocode.end() && comment->function == function; ++comment, ++done) {
            treeloc_t place;
            place.ea = code + comment->code_offset;
            place.itp = ITP_SEMI;
            if (comment->text.starts_with("try {"))
                place.itp = ITP_TRY;
            else if (comment->text.starts_with("} // try"))
                place.itp = ITP_CURLY2;
            else if (comment->text.starts_with("case "))
                place.itp = ITP_CASE;
            comments[place] = citem_cmt_t(comment->text.c_str());
        }
        save_user_cmts(code + function, &comments);
    }
}

} // namespace bunaot

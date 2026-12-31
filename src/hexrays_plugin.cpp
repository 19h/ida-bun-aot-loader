// Tells the decompiler of IDA what no type can say: the cells start at a multiple of 4 GB, so the lower half of the register
// with that address is 0. Compiled code makes small constants with it, since that needs less space: lea ecx, [r14+0xa] is
// undefined, and not (unsigned int)cage + 10.
//
// This is a plugin, since a loader is no longer there when somebody decompiles a function. It changes nothing in the
// database, which works without it as well.
#include "format_name.hpp"

#include <hexrays.hpp>

#include <string_view>

namespace {

// Replaces what is read of the lower half.
struct Folding : mop_visitor_t {
    explicit Folding(mreg_t cage)
        : cage(cage)
    {
    }

    int idaapi visit_mop(mop_t* operand, const tinfo_t*, bool is_target) override
    {
        constexpr int half = 4;
        const bool is_in_half = operand->t == mop_r && operand->size > 0 && operand->r >= cage
            && operand->r + operand->size <= cage + half;
        if (is_in_half && !is_target) {
            operand->make_number(0, operand->size, curins ? curins->ea : BADADDR);
            ++changes;
        }
        return 0;
    }

    mreg_t cage;
    int changes { 0 };
};

class Plugin final : public plugmod_t, public optinsn_t {
public:
    Plugin()
        : m_register(str2reg(PH.id == PLFM_ARM ? "X25" : "r14"))
        , m_cage(reg2mreg(m_register))
    {
        install_optinsn_handler(this);
        install_hexrays_callback(on_event, this);
    }
    ~Plugin() override
    {
        remove_hexrays_callback(on_event, this);
        remove_optinsn_handler(this);
        term_hexrays_plugin();
    }

    bool idaapi run(size_t) override { return false; }

    int idaapi func(mblock_t* block, minsn_t* instruction, int) override
    {
        if (!block || !has_cage(block->mba->entry_ea))
            return 0;
        Folding folding(m_cage);
        instruction->for_all_ops(folding);
        if (folding.changes)
            block->mark_lists_dirty();
        return folding.changes;
    }

private:
    // The code can have changed since the last time that somebody looked at it.
    static ssize_t idaapi on_event(void* plugin, hexrays_event_t event, va_list)
    {
        if (event == hxe_microcode)
            static_cast<Plugin*>(plugin)->m_function = BADADDR;
        return 0;
    }

    bool has_cage(ea_t function)
    {
        if (function != m_function) {
            m_function = function;
            m_has_cage = is_compiled_code(function) && !writes_register(function);
        }
        return m_has_cage;
    }

    // The code for regular expressions and native calls uses the register for something else.
    static bool is_compiled_code(ea_t function)
    {
        qstring name;
        const segment_t* segment = getseg(function);
        if (!segment || get_segm_name(&name, segment) <= 0)
            return false;
        const std::string_view text(name.c_str(), name.length());
        return text == "functions" || text == "stubs";
    }

    // What the runtime enters puts the address there first.
    bool writes_register(ea_t start) const
    {
        func_t* function = get_func(start);
        if (!function)
            return true;
        func_item_iterator_t place(function);
        do {
            insn_t instruction;
            if (decode_insn(&instruction, place.current()) <= 0)
                continue;
            const uint32 feature = instruction.get_canon_feature(PH);
            for (unsigned number = 0; number < UA_MAXOP; ++number) {
                const op_t& operand = instruction.ops[number];
                if (has_cf_chg(feature, number) && operand.type == o_reg && operand.reg == m_register)
                    return true;
            }
        } while (place.next_code());
        return false;
    }

    int m_register;
    mreg_t m_cage;
    ea_t m_function { BADADDR };
    bool m_has_cage { false }; // about this function
};

plugmod_t* idaapi init()
{
    char name[64] {};
    get_file_type_name(name, sizeof(name));
    if (std::string_view(name) != bunaot::format_name || !init_hexrays_plugin())
        return nullptr;
    return new Plugin;
}

} // namespace

// Exports the definition below, which has no way to say so itself without a warning from g++.
idaman plugin_t ida_module_data PLUGIN;

plugin_t PLUGIN = {
    IDP_INTERFACE_VERSION,
    PLUGIN_MULTI | PLUGIN_HIDE,
    init,
    nullptr,
    nullptr,
    "Reads the lower half of the cage register as 0 in Bun AOT images",
    nullptr,
    "Bun AOT image: constants",
    nullptr,
};

// Code uses indices into StringConstants. Check the consumer of an immediate
// before interpreting it as an index, including on the first-use path.
#include "aot_image.hpp"

#include <ida.hpp>
#include <idp.hpp>
#include <bytes.hpp>
#include <intel.hpp>
#include <kernwin.hpp>
#include <loader.hpp>
#include <xref.hpp>

#include <algorithm>
#include <bitset>
#include <chrono>
#include <cstring>
#include <format>
#include <unordered_set>

namespace bunaot {
namespace {

constexpr uint32_t normal_cells = 0x60000;
constexpr uint32_t linux_arm_cells = 0x6c000;

uint32_t word(const uint8_t* bytes)
{
    uint32_t value;
    std::memcpy(&value, bytes, sizeof(value));
    return value;
}

// ADD Xd, X26, #pages, LSL #12. The target OS isn't in RecordedOptions.
// Identify the page from an indexed helper, never from an individual load
// (the ranges of cell displacements on the two platforms can overlap).
bool arm_cell_page(uint32_t insn)
{
    return (insn & 0xffc003e0) == 0x91400340;
}

uint32_t arm_page_offset(uint32_t insn)
{
    return ((insn >> 10) & 0xfff) << 12;
}

bool arm_indexed(uint32_t add, uint32_t load, uint32_t test)
{
    // ADD X17, X26, ... ; LDR W16, [X17, Xm, LSL #2] ; CBZ W16, ...
    return arm_cell_page(add) && (add & 31) == 17
        && (load & 0xffe0ffff) == 0xb8607a30 && (test & 0xff00001f) == 0x34000010;
}

uint32_t arm_cells(ea_t start, uint32_t size)
{
    uint32_t result = 0;
    std::vector<uint8_t> block(65536 + 8);
    for (uint64_t pos = 0; pos + 12 <= size; pos += block.size() - 8) {
        size_t length = std::min<uint64_t>(block.size(), size - pos);
        if (get_bytes(block.data(), length, start + pos) != static_cast<ssize_t>(length))
            return 0;
        for (size_t i = 0; i + 12 <= length; i += 4) {
            const uint8_t* p = block.data() + i;
            uint32_t add = word(p);
            if (!arm_indexed(add, word(p + 4), word(p + 8)))
                continue;
            uint32_t cells = arm_page_offset(add);
            if ((cells != normal_cells && cells != linux_arm_cells) || (result && result != cells))
                return 0;
            result = cells;
        }
    }
    return result;
}

struct Helper {
    int argument = -1; // architectural register number
    bool inline_index = false;

    explicit operator bool() const { return argument >= 0 || inline_index; }
};

struct Use {
    ea_t site; // materialization, direct load, or call with embedded data
    ea_t last;
    uint32_t index;
    bool inline_data = false;
    ea_t first = site; // ARM64 direct loads also depend on a preceding ADD
};

class Literals {
public:
    explicit Literals(const Image& image)
        : image(image)
        , base(image.header().address)
        , code(base + image.header().code_offset)
        , arm(image.header().architecture == Architecture::ARM64)
        , cells(arm ? arm_cells(code + image.shared_copies().front(), image.header().shared_code_size) : normal_cells)
    {
        for (uint32_t offset : image.shared_copies())
            copies.push_back(code + offset);
        std::ranges::sort(copies);
    }

    void run();

private:
    ea_t shared_end(ea_t ea) const
    {
        auto after = std::ranges::upper_bound(copies, ea);
        if (after == copies.begin())
            return 0;
        ea_t end = *std::prev(after) + image.header().shared_code_size;
        return ea < end ? end : 0;
    }

    Helper helper(ea_t ea);
    Helper inspect(ea_t ea, ea_t end);
    bool initializer(ea_t ea) const;
    bool candidate(ea_t start, size_t length);
    std::optional<Use> direct(const insn_t&, uint32_t op, ea_t end) const;
    void scan(ea_t start, ea_t end);
    void annotate(const Use& use);

    const Image& image;
    const ea_t base;
    const ea_t code;
    const bool arm;
    const uint32_t cells;
    std::vector<ea_t> copies;
    std::unordered_map<ea_t, Helper> helpers;
    std::vector<uint8_t> bytes;
    std::unordered_set<uint32_t> seen;
    size_t unresolved = 0;
    size_t references = 0;
};

// The lazy reader calls the same routine that implements the miss in the
// indexed helpers. Verify that routine's initial scaled lookup as well as
// the read through the saved return address in the caller.
bool Literals::initializer(ea_t ea) const
{
    ea_t end = shared_end(ea);
    if (!end || end - ea < 24)
        return false;
    if (!arm) {
        // MOV R10D, EAX ; LEA R11, [R13+R10*4] ; MOV EAX, [R11+60000h]
        constexpr uint8_t lookup[] { 0x41, 0x89, 0xc2, 0x4f, 0x8d, 0x5c, 0x95, 0, 0x41, 0x8b, 0x83, 0, 0, 6, 0 };
        uint8_t data[sizeof(lookup)];
        return get_bytes(data, sizeof(data), ea) == sizeof(data) && !std::memcmp(data, lookup, sizeof(data));
    }
    // MOV W12, W9 ; ADD X11, X26, X12, LSL #2. The displacement is
    // either added to X11 or materialized separately into X17.
    if (get_dword(ea) != 0x2a0903ec || get_dword(ea + 4) != 0x8b0c0b4b)
        return false;
    uint32_t add = get_dword(ea + 8);
    if (add == (0x91400171 | (cells >> 12) << 10))
        return get_dword(ea + 12) == 0xb8400220;
    if (cells == normal_cells && add == 0xb26f07f1) // MOV X17, #0x60000 (logical immediate)
        return get_dword(ea + 12) == 0xb8716960;
    return add == (0xd2800011 | ((cells & 0xffff) << 5))
        && get_dword(ea + 12) == (0xf2a00011 | ((cells >> 16) << 5))
        && get_dword(ea + 16) == 0xb8716960;
}

Helper Literals::inspect(ea_t ea, ea_t end)
{
    // Allow guards and forwarding calls/tail jumps. Stop on unknown
    // instructions and cap the walk even for a cycle of forwarding stubs.
    // A nested call changes the return address. Only tail jumps preserve
    // the location of an inline argument.
    bool nested = false;
    std::bitset<32> changed;
    auto argument = [&](unsigned reg) -> Helper {
        return reg < changed.size() && !changed[reg] ? Helper { int(reg) } : Helper {};
    };
    insn_t insn;
    for (int step = 0; step < 16; ++step) {
        if (ea >= end || decode_insn(&insn, ea) <= 0 || insn.size > end - ea)
            break;
        ea_t next = ea + insn.size;
        if (arm) {
            uint32_t op = get_dword(ea);
            if (end - ea >= 12 && arm_indexed(op, get_dword(ea + 4), get_dword(ea + 8)) && arm_page_offset(op) == cells)
                return argument(get_dword(ea + 4) >> 16 & 31);
            // LDUR X9, [X29,#8] ; LDUR W9, [X9] ; BL initializer.
            if (!nested && end - ea >= 12 && op == 0xf84083a9 && get_dword(ea + 4) == 0xb8400129) {
                if (decode_insn(&insn, ea + 8) != 4 || insn.itype != ARM_bl || !initializer(insn.Op1.addr))
                    break;
                // The helper skips exactly one word on return.
                for (ea_t at = ea + 12; at + 8 <= end && at <= ea + 44; at += 4) {
                    if (get_dword(at) == 0x910013de && get_dword(at + 4) == 0xd65f03c0)
                        return { -1, true };
                }
                break;
            }
            if (insn.itype == ARM_bl || (op & 0xfc000000) == 0x14000000) {
                nested |= insn.itype == ARM_bl;
                ea = insn.Op1.addr;
                end = shared_end(ea);
                continue;
            }
            if (insn.itype != ARM_b && insn.itype != ARM_tst && insn.itype != ARM_cmp
                && insn.itype != ARM_ldur && insn.itype != ARM_stp && insn.itype != ARM_stur
                && insn.itype != ARM_mov && insn.itype != ARM_sub)
                break;
            if (insn.itype == ARM_mov || insn.itype == ARM_ldur || insn.itype == ARM_sub)
                changed.set(op & 31);
        } else {
            const op_t& mem = insn.Op2;
            if (insn.itype == NN_mov && insn.Op1.type == o_reg && insn.Op1.reg == R_r11 && insn.Op1.dtype == dt_dword
                && mem.type == o_displ && x86_base(insn, mem) == R_r13 && x86_scale(mem) == 2 && mem.addr == cells
                && x86_index(insn, mem) != INDEX_NONE && end - next >= 4 && get_dword(next) == 0x74db8545)
                return argument(x86_index(insn, mem)); // TEST R11D,R11D ; JZ
            // MOV RAX,[RBP+8] ; MOV EAX,[RAX+1] ; CALL initializer
            if (!nested && end - ea >= 12 && get_dword(ea) == 0x08458b48 && get_dword(ea + 4) == 0xe801408b) {
                if (decode_insn(&insn, ea + 7) == 5 && initializer(insn.Op1.addr))
                    return { -1, true };
                break;
            }
            if ((insn.itype == NN_call || insn.itype == NN_jmp) && insn.Op1.type == o_near) {
                nested |= insn.itype == NN_call;
                ea = insn.Op1.addr;
                end = shared_end(ea);
                continue;
            }
            if (insn.itype != NN_test && insn.itype != NN_cmp && insn.itype != NN_jnz && insn.itype != NN_jz
                && insn.itype != NN_push && insn.itype != NN_sub && insn.itype != NN_mov)
                break;
            if ((insn.itype == NN_mov || insn.itype == NN_sub) && insn.Op1.type == o_reg) {
                if (insn.Op1.dtype == dt_byte || insn.Op1.reg > R_r15)
                    break;
                changed.set(insn.Op1.reg);
            }
        }
        ea = next;
    }
    return {};
}

Helper Literals::helper(ea_t ea)
{
    ea_t end = shared_end(ea);
    if (!end)
        return {};
    auto [it, fresh] = helpers.try_emplace(ea);
    if (fresh)
        it->second = inspect(ea, end);
    return it->second;
}

// Most functions don't use a literal. This byte filter may admit extra
// functions but never creates an annotation. Decode from the function entry.
bool Literals::candidate(ea_t start, size_t length)
{
    bytes.resize(length);
    if (get_bytes(bytes.data(), length, start) != static_cast<ssize_t>(length))
        return false;
    for (size_t i = 0; i + 4 <= length; i += arm ? 4 : 1) {
        const uint8_t* p = bytes.data() + i;
        if (arm) {
            uint32_t op = word(p);
            if (arm_cell_page(op) && arm_page_offset(op) >= cells)
                return true;
            if ((op >> 26) == 0x25 && helper(start + i + (static_cast<int32_t>(op << 6) >> 4)))
                return true;
        } else {
            if ((p[0] & 0xfb) == 0x41 && p[1] == 0x8b && (p[2] & 0xc7) == 0x85 && i + 7 <= length
                && word(p + 3) >= cells && (word(p + 3) - cells) / 4 < image.constant_count())
                return true;
            if (p[0] == 0xe8 && i + 5 <= length && helper(start + i + 5 + static_cast<int32_t>(word(p + 1))))
                return true;
        }
    }
    return false;
}

std::optional<Use> Literals::direct(const insn_t& insn, uint32_t op, ea_t end) const
{
    const auto& dst = insn.Op1;
    const auto& src = insn.Op2;
    ea_t ea = insn.ea;
    ea_t next = ea + insn.size;
    // Direct accesses must also expand the compressed reference:
    // MOV Rd,[R13+disp] ; LEA ..., [R14+Rd*8]
    if (!arm && insn.itype == NN_mov && dst.type == o_reg && dst.dtype == dt_dword
        && src.type == o_displ && x86_base(insn, src) == R_r13 && x86_index(insn, src) == INDEX_NONE
        && src.addr >= cells && src.addr <= UINT32_MAX && !(src.addr & 3) && next < end) {
        insn_t expand;
        if (decode_insn(&expand, next) > 0 && expand.size <= end - next && expand.itype == NN_lea
            && expand.Op2.type == o_phrase && x86_base(expand, expand.Op2) == R_r14
            && x86_index(expand, expand.Op2) == dst.reg && x86_scale(expand.Op2) == 3)
            return Use { ea, next, uint32_t(src.addr - cells) / 4 };
    }
    // ADD Xb,X26,#page ; LDR Wt,[Xb,#offset] ; ADD ...,X25,Xt,LSL #3
    if (arm && arm_cell_page(op) && end - ea >= 12) {
        uint32_t load = get_dword(ea + 4);
        uint32_t add = get_dword(ea + 8);
        uint32_t offset = arm_page_offset(op) + ((load >> 10 & 0xfff) * 4);
        if (offset >= cells && (load & 0xffc003e0) == (0xb9400000 | (op & 31) << 5)
            && (add & 0xffffffe0) == (0x8b000f20 | (load & 31) << 16))
            return Use { ea + 4, ea + 8, (offset - cells) / 4, false, ea };
    }
    return std::nullopt;
}

// A constant is valid only on the straight-line path from the move to
// the call. Other argument moves often intervene. Wn and Xn (or EAX and
// RAX) name the same slot. Be conservative about partial/implicit writes.
using Arguments = std::array<std::optional<Use>, 32>;

void track(Arguments& values, const insn_t& insn, bool arm, uint32_t op)
{
    if (arm && (op & 0x7f800000) == 0x72800000) { // MOVK
        unsigned shift = (op >> 21 & 3) * 16;
        auto& value = values[op & 31];
        if (value && shift < 32)
            value->index = (value->index & ~(0xffffu << shift)) | ((op >> 5 & 0xffff) << shift);
        else
            value.reset();
        return;
    }

    // IDA can fold a MOVZ/MOVK pair into one ARM_movl.
    bool move = arm ? insn.itype == ARM_mov || insn.itype == ARM_movl || insn.itype == ARM_movz
                    : insn.itype == NN_mov;
    const auto& dst = insn.Op1;
    const auto& src = insn.Op2;
    if (!move || dst.type != o_reg || (dst.dtype != dt_dword && dst.dtype != dt_qword)
        || (!arm && dst.reg > R_r15)) {
        values = {};
        return;
    }

    unsigned reg = arm ? op & 31 : dst.reg;
    if (src.type == o_imm && src.value <= UINT32_MAX) {
        uint32_t value = static_cast<uint32_t>(src.value);
        if (arm && insn.size == 4 && (op & 0x7f800000) == 0x52800000) {
            unsigned shift = (op >> 21 & 3) * 16;
            if (shift >= 32) {
                values[reg].reset();
                return;
            }
            value = (op >> 5 & 0xffff) << shift;
        }
        values[reg] = Use { insn.ea, insn.ea, value };
    } else if (!arm && src.type == o_reg && src.reg <= R_r15)
        values[reg] = values[src.reg];
    else if (arm && (op & 0x7fe0ffe0) == 0x2a0003e0) // MOV as ORR with the zero register
        values[reg] = values[op >> 16 & 31];
    else
        values[reg].reset();
}

void Literals::scan(ea_t start, ea_t end)
{
    if (start >= end || !candidate(start, end - start))
        return;

    std::vector<Use> uses;
    std::vector<ea_t> pending { start };
    std::vector<ea_t> targets;
    std::vector<bool> visited(end - start);
    insn_t insn;
    const auto& ph = PH;
    while (!pending.empty()) {
        ea_t ea = pending.back();
        pending.pop_back();
        Arguments values {};
        while (ea < end && !visited[ea - start]) {
            visited[ea - start] = true;
            uint32_t op = arm && end - ea >= 4 ? word(bytes.data() + (ea - start)) : 0;
            // Some ARM modules reject FJCVTZS Wd,Dn even with ARMv8.3
            // selected. It falls through and writes Wd. Keep walking without
            // forcing a different instruction into the database.
            if (arm && (op & 0xfffffc00) == 0x1e7e0000) {
                values[op & 31].reset();
                ea += 4;
                continue;
            }
            if (decode_insn(&insn, ea) <= 0 || insn.size > end - ea)
                break;
            ea_t next = ea + insn.size;
            const auto& dst = insn.Op1;
            uint32_t features = insn.get_canon_feature(ph);
            if (features & CF_CALL) {
                Helper h = dst.type == o_near ? helper(dst.addr) : Helper {};
                if (h.inline_index) {
                    if (arm && end - next >= 8) {
                        uses.push_back({ ea, next, get_dword(next), true });
                        next += 4;
                    } else if (!arm && end - next >= 5 && get_byte(next) == 0xa9)
                        uses.push_back({ next, next, get_dword(next + 1), false, ea });
                    else
                        ++unresolved;
                } else if (h.argument >= 0) {
                    if (auto value = values[h.argument]) {
                        value->last = ea;
                        uses.push_back(*value);
                    } else
                        ++unresolved;
                }
                values = {};
            } else {
                for (const op_t& operand : insn.ops) {
                    if (operand.type == o_void)
                        break;
                    if (operand.type == o_near && operand.addr >= start && operand.addr < end) {
                        pending.push_back(operand.addr);
                        targets.push_back(operand.addr);
                    }
                }
                if ((features & CF_STOP) || (arm && ((op & 0xfc000000) == 0x14000000
                    || insn.itype == ARM_ret || insn.itype == ARM_br || (op >> 16) == 0)))
                    break;

                track(values, insn, arm, op);
                if (auto use = direct(insn, op, end))
                    uses.push_back(*use);
            }
            ea = next;
        }
    }

    // Reject a sequence entered midway, including back edges discovered
    // after its fall-through predecessor was visited.
    std::ranges::sort(targets);
    for (const Use& use : uses) {
        auto join = std::ranges::upper_bound(targets, use.first);
        if (join != targets.end() && *join <= use.last)
            ++unresolved;
        else
            annotate(use);
    }
}

void Literals::annotate(const Use& use)
{
    auto literal = image.string_constant(use.index);
    if (!literal || !create_insn(use.site)) {
        ++unresolved;
        return;
    }
    if (use.inline_data) {
        // BL leaves LR pointing at a raw word. The initializer increments
        // LR before returning. Tell IDA where execution actually resumes.
        if (!create_dword(use.site + 4, 4)) {
            ++unresolved;
            return;
        }
        if (!add_cref(use.site, use.site + 8, static_cast<cref_t>(fl_JN | XREF_USER))) {
            ++unresolved;
            return;
        }
    }
    ea_t target = base + (literal->range && literal->range->size ? literal->range->offset : literal->word_offset);
    if (!add_dref(use.site, target, static_cast<dref_t>(dr_R | XREF_USER))) {
        ++unresolved;
        return;
    }
    qstring previous;
    if (get_cmt(&previous, use.site, false) <= 0) {
        std::string_view value = literal->value;
        size_t length = std::min<size_t>(value.size(), 160);
        while (length && length < value.size() && (static_cast<uint8_t>(value[length]) & 0xc0) == 0x80)
            --length;
        auto comment = std::format("StringConstant[{}] {:?}{}", use.index, value.substr(0, length), length < value.size() ? "..." : "");
        set_cmt(use.site, comment.c_str(), false);
    }
    seen.insert(use.index);
    ++references;
}

void Literals::run()
{
    if (!cells) {
        msg("Bun AOT: cannot establish ARM64 string cell layout\n");
        return;
    }
    auto before = std::chrono::steady_clock::now();
    size_t done = 0;
    for (const auto& item : image.items()) {
        if (item.kind != ItemKind::Function)
            continue;
        if (done++ % 4096 == 0) {
            replace_wait_box("Resolving string literals: %zu of %u functions", done, image.header().function_count);
            if (user_cancelled())
                loader_failure("Cancelled");
        }
        scan(code + item.code_start, code + item.code_end);
    }
    double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - before).count();
    msg("Bun AOT: %zu string references, %zu of %u constants, %zu unresolved uses (%.2f s)\n",
        references, seen.size(), image.constant_count(), unresolved, seconds);
}

} // namespace

void annotate_literals(const Image& image)
{
    if (!image.constant_count() || image.shared_copies().empty())
        return;
    if (image.header().reference_width != 1 || image.header().cage_shift != 3) {
        msg("Bun AOT: unsupported string cell layout, skipping literal references\n");
        return;
    }
    Literals(image).run();
}

} // namespace bunaot

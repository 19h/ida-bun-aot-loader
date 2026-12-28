"""Executed by IDAPython both at load time and on reopening the database."""
import json
import os
import re
import traceback

import ida_auto
import ida_bytes
import ida_funcs
import ida_kernwin
import ida_nalt
import ida_pro
import ida_typeinf
import ida_ua
import idautils


def verify_types():
    til = ida_typeinf.get_idati()
    for name in ('AOTRecordedOptions', 'AOTFieldTableEntry', 'AOTFieldRecordIndex'):
        tif = til.get_named_type(name)
        assert tif and tif.is_udt(), name
    for name in ('AOTImageFlag', 'AOTTypedArrayType'):
        tif = til.get_named_type(name)
        assert tif and tif.is_enum(), name


def verify(report, analyzed=False):
    verify_types()
    base = ida_nalt.get_imagebase()
    code = base + ida_bytes.get_qword(base + 40)
    constants = report['constants']
    uses = []
    inline_indices = []
    for start, end in report['functions']:
        fn = ida_funcs.get_func(code + start)
        assert fn and (fn.start_ea, fn.end_ea) == (code + start, code + end), hex(start)
        for ea in idautils.Heads(code + start, code + end):
            comment = ida_bytes.get_cmt(ea, False) or ''
            found = [re.fullmatch(r'StringConstant\[(\d+)\] (.*)', part) for part in comment.split(' | ')]
            matches = [match for match in found if match]
            if not matches:
                continue
            assert len(matches) == 1, comment
            match = matches[0]
            index = int(match[1])
            target, quoted = constants[index]
            assert match[2] == quoted
            refs = [x for x in idautils.XrefsFrom(ea) if x.user and not x.iscode]
            assert len(refs) == 1 and refs[0].to == base + target, hex(ea)
            mnemonic = ida_ua.print_insn_mnem(ea).lower()
            if report['arm'] and mnemonic == 'bl':
                following = ea + 4
                original = ida_bytes.get_original_dword(following)
                # The inline indices in these fixtures encode UDF #index. The register-argument
                # calls return to ordinary instructions, whose bytes must survive import.
                if original < len(constants):
                    assert original == index, hex(ea)
                    assert ida_bytes.get_dword(following) == 0xd503201f, hex(following)
                    assert ida_ua.print_insn_mnem(following).lower() == 'nop', hex(following)
                    inline_indices.append(index)
                    if analyzed:
                        assert following + 4 in idautils.CodeRefsFrom(following, True), hex(following)
                else:
                    assert ida_bytes.get_dword(following) == original, hex(following)
                if analyzed:
                    assert following in idautils.CodeRefsFrom(ea, True), hex(ea)
            uses.append((ea, index, mnemonic))
    if report['arm']:
        expected_inline = [0, 2, 3, 4, 5] if len(constants) == 7 and not report.get('probe') else []
        assert sorted(inline_indices) == expected_inline, inline_indices
    if report.get('probe'):
        # The expanded analysis also reads a direct cell load, so the remaining lookalikes must add no use of their own.
        assert len(uses) == 1 and uses[0][1] == 5, uses
        start, end = report['functions'][0]
        assert start <= uses[0][0] - code < end, uses
        return uses
    assert len(uses) == 14, uses
    assert {i for _, i, _ in uses} == set(range(len(constants))), uses
    if len(constants) == 7:
        # The new analysis finds the literal at each call and compare site, not only at materializations.
        assert {m for _, _, m in uses} <= {'mov', 'call', 'bl', 'ldr', 'adrp', 'add', 'cmp', 'test'}, uses
    return uses


try:
    with open(os.environ['BUNAOT_REPORT']) as f:
        report = json.load(f)
    initial = verify(report)
    if report.get('probe'):
        print('LITERAL CHECK PASSED')
        ida_pro.qexit(0)
    ida_auto.auto_wait()
    assert verify(report, analyzed=True) == initial
    for ea, _, _ in initial:
        ida_auto.plan_ea(ea)
    ida_auto.auto_wait()
    assert verify(report, analyzed=True) == initial
    print('LITERAL CHECK PASSED', ida_kernwin.get_kernel_version())
except Exception:
    traceback.print_exc()
    ida_pro.qexit(1)
ida_pro.qexit(0)

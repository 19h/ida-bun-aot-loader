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
import ida_ua
import idautils


def verify(report):
    base = ida_nalt.get_imagebase()
    code = base + ida_bytes.get_qword(base + 40)
    constants = report['constants']
    uses = []
    for start, end in report['functions']:
        fn = ida_funcs.get_func(code + start)
        assert fn and (fn.start_ea, fn.end_ea) == (code + start, code + end), hex(start)
        for ea in idautils.Heads(code + start, code + end):
            comment = ida_bytes.get_cmt(ea, False) or ''
            match = re.fullmatch(r'StringConstant\[(\d+)\] (.*)', comment)
            if not match:
                continue
            index = int(match[1])
            target, quoted = constants[index]
            assert match[2] == quoted
            refs = [x for x in idautils.XrefsFrom(ea) if x.user and not x.iscode]
            assert len(refs) == 1 and refs[0].to == base + target, hex(ea)
            mnemonic = ida_ua.print_insn_mnem(ea).lower()
            if report['arm'] and mnemonic == 'bl':
                assert ida_bytes.is_dword(ida_bytes.get_flags(ea + 4))
                assert ida_bytes.get_dword(ea + 4) == index
                assert ea + 8 in idautils.CodeRefsFrom(ea, False)
            uses.append((ea, index, mnemonic))
    if report.get('probe'):
        assert [(ea - code, index) for ea, index, _ in uses] == [(report['functions'][0][0], 5)], uses
        return uses
    assert len(uses) == 14, uses
    assert {i for _, i, _ in uses} == set(range(len(constants))), uses
    if len(constants) == 7:
        assert sum(m == ('bl' if report['arm'] else 'test') for _, _, m in uses) == 5
    return uses


try:
    with open(os.environ['BUNAOT_REPORT']) as f:
        report = json.load(f)
    initial = verify(report)
    if report.get('probe'):
        print('LITERAL CHECK PASSED')
        ida_pro.qexit(0)
    ida_auto.auto_wait()
    assert verify(report) == initial
    for ea, _, _ in initial:
        ida_auto.plan_ea(ea)
    ida_auto.auto_wait()
    assert verify(report) == initial
    print('LITERAL CHECK PASSED', ida_kernwin.get_kernel_version())
except Exception:
    traceback.print_exc()
    ida_pro.qexit(1)
ida_pro.qexit(0)

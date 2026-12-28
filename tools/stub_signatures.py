#!/usr/bin/env python3
"""Evaluates signatureOf(StubKey) of every stub family for x86-64 and ARM64.
usage: stub_signatures.py <aot dir> <out.json> [c++ compiler]        ($CPP: another preprocessor than cpp)
Takes the C++ definitions of the signature functions and everything they use out of the engine sources
(top-level declarations, followed by name), compiles them with stub_signatures.h and runs the result."""
import json, os, re, shlex, subprocess, sys, tempfile
from pathlib import Path
HERE = Path(__file__).resolve().parent
CPP = shlex.split(os.environ.get("CPP", "cpp"))
SHIM = set(re.findall(r'\b[A-Za-z_]\w+\b', (HERE / 'stub_signatures.h').read_text())) - {'Value','Set','Map'}
KEYWORDS = set('return if else for while do switch case default break continue const constexpr static inline struct class enum using namespace template typename auto true false nullptr sizeof static_cast unsigned int bool void uint8_t uint16_t uint32_t uint64_t int32_t int64_t size_t std operator friend public private explicit consteval noexcept this extern'.split())

FOR_EACH = r'''#define WTF_FOR_EACH(m, ...) __VA_OPT__(SHIM_E(SHIM_F(m, __VA_ARGS__)))
#define SHIM_F(m, a, ...) m(a) __VA_OPT__(, SHIM_A SHIM_P (m, __VA_ARGS__))
#define SHIM_A() SHIM_F
#define SHIM_P ()
#define SHIM_E(...) SHIM_E1(SHIM_E1(SHIM_E1(SHIM_E1(__VA_ARGS__))))
#define SHIM_E1(...) SHIM_E2(SHIM_E2(SHIM_E2(SHIM_E2(__VA_ARGS__))))
#define SHIM_E2(...) SHIM_E3(SHIM_E3(SHIM_E3(SHIM_E3(__VA_ARGS__))))
#define SHIM_E3(...) SHIM_E4(SHIM_E4(SHIM_E4(SHIM_E4(__VA_ARGS__))))
#define SHIM_E4(...) __VA_ARGS__
'''

def preprocess(path, arm):
    text = re.sub(r'\b(?:Typed|StubFamilyTokens)::(?!\s*[{;])', '', path.read_text())   # namespaces are flattened
    text = re.sub(r'^[ \t]*#[ \t]*include[^\n]*(?<!\.def")$', '', text, flags=re.M)
    text = re.sub(r'^WTF_(?:ALLOW|IGNORE)\w*$', '', text, flags=re.M)
    text = re.sub(r'^[ \t]*#[ \t]*pragma[^\n]*$', '', text, flags=re.M)
    head = f'#define ENABLE(x) 1\n#define CPU(x) SHIM_CPU_##x\n#define SHIM_CPU_ARM64 {int(arm)}\n#define SHIM_CPU_X86_64 {int(not arm)}\n#define ASSERT_ENABLED 0\n#define OS(x) 0\n#define COMPILER(x) 0\n#define USE(x) 0\n#define ASAN_ENABLED 0\n#define PLATFORM(x) 0\n#define HAVE(x) 0\n' + FOR_EACH
    return subprocess.run([*CPP, '-P', '-I', str(path.parent), '-'], input=head + text, capture_output=True, text=True).stdout

TOKEN = re.compile(r'"(?:[^"\\\n]|\\.)*"|\'(?:[^\'\\\n]|\\.)+\'|[{}();]')
def declarations(text):
    """top-level declarations inside (possibly nested) namespaces"""
    start = 0; depth = 0; paren = 0
    for t in TOKEN.finditer(text):
        c = t[0]
        if c == '(': paren += 1
        elif c == ')': paren -= 1
        elif c == '{':
            if not depth and not paren and re.fullmatch(r'\s*(?:inline\s+)?namespace[\w\s:]*', text[start:t.start()]): start = t.end(); continue
            if not depth and not paren: opening = t.start()
            depth += 1
        elif c == '}':
            if not depth: start = t.end(); continue
            depth -= 1
            if not depth and not paren:
                chunk = text[start:t.end()]
                head = text[start:opening]
                if re.search(r'\)\s*(?:requires[^{]*)?(?:const\s*)?(?:noexcept\s*)?(?:->[^{]*)?$', head) and '=' not in re.sub(r'\([^()]*\)', '', head.split('(')[0]): yield chunk.strip(); start = t.end()
        elif c == ';' and not depth and not paren:
            yield text[start:t.end()].strip(); start = t.end()

def name_of(chunk):
    chunk = chunk.replace('sizeof...(', 'sizeof_(').replace('sizeof_(Names)', 'N')
    c = re.sub(r'^template\s*<[^{;]*?>\s*(?=\w)', '', chunk)
    if re.match(r'static_assert|friend|using namespace|using enum|extern', c): return None
    m = re.match(r'(?:enum(?:\s+class)?|struct|class|union)\s+(\w+)\s*(?:final\s*)?(?::[^{;]*)?\{', c)
    if m: return m[1]
    if re.match(r'(?:enum(?:\s+class)?|struct|class)\s+\w+[^{]*;$', c): return None
    m = re.match(r'using\s+(\w+)\s*=', c)
    if m: return m[1]
    head = re.split(r'=|\{', c, maxsplit=1)[0]
    m = re.match(r'[^()]*?\b(\w+)\s*\(', head)
    if m and '{' in c: return m[1]
    if m and '=' in c and re.search(r'\bconstexpr\b', head): return m[1]
    if m: return None      # a declaration of a function
    m = re.search(r'(\w+)\s*(?:\[[^\]]*\])*\s*$', head)
    return m[1] if m and re.search(r'\bconstexpr\b|\bconst\b', head) else None

def generate(aot, arm):
    index = {}; files = sorted((aot / 'stubs').glob('*.h')) + sorted((aot / 'stubs').glob('*.cpp'))
    others = [f for d in sorted(p.name for p in aot.iterdir() if p.is_dir() and p.name != 'stubs') for f in sorted((aot / d).glob('**/*.h'))]
    def add(f):
        for c in declarations(preprocess(f, arm)):
            n = name_of(c)
            if n: index.setdefault(n, []).append((f, c))
    for f in files: add(f)
    where = {}
    for f in others:
        t = f.read_text()
        for m in re.finditer(r'\b(?:enum(?: class)?|struct|class|using)\s+(\w+)\b(?=[^;{}]*[{=])|\bconstexpr\b([^;{}()=]*)', t):
            for n in ([m[1]] if m[1] else re.findall(r'\w+', m[2])[-1:]): where.setdefault(n, []).append(f)
    # enums that the engine generates out of its schema
    schema = Path('schema.h')
    for f in sorted((aot / 'ir' / 'schema').glob('*.def')):
        for m in re.finditer(r'^enum (\w+) \{([^}]*)\}', f.read_text(), re.M):
            members = [w for w in re.findall(r'\w+', m[2]) if w != 'engine']
            index.setdefault(m[1], []).append((schema, f'enum class {m[1]} : uint8_t {{ {", ".join(members)} }};\ntemplate<> inline constexpr unsigned numberOfEnumerators<{m[1]}> = {len(members)};'))
    boxed = dict(enumerators(aot))['CallBoxedBuiltin']
    index['BuiltinBoxedStub'] = [(schema, 'enum class BuiltinBoxedStub : uint8_t { ' + ', '.join(boxed) + ' };')]
    index['Slot'] = [(schema, 'struct Slot { enum class Kind : uint8_t { }; };')]
    # a class of a heap cell: only its plain constants
    constants = re.findall(r'static constexpr unsigned (max\w+) = (\d+);', (aot / 'runtime/AOTReactionChain.h').read_text())
    index['ReactionChain'] = [(schema, 'struct ReactionChain { ' + ' '.join(f'static constexpr unsigned {n} = {v};' for n, v in constants) + ' };')]
    loaded = set()
    def find(name, near):
        if name not in index:
            for f in where.get(name, []):
                if f not in loaded: loaded.add(f); add(f)
        c = index.get(name)
        if not c: return []
        same = [x for x in c if x[0] == near]
        if same: return same
        headers = [x for x in c if x[0].suffix == '.h']
        return [x for x in headers if x[0].parent.name == 'stubs'] or headers[:1] or [x for x in c if not x[1].startswith('static')][:1]
    families = [n for n, _ in enumerators(aot)]
    selected = {}          # (file, text) -> name
    asked = set()
    def select(name, near=None):
        if name in KEYWORDS or name in SHIM or name in NOT_NEEDED or (name, near) in asked: return False
        asked.add((name, near))
        new = [x for x in find(name, near) if x not in selected]
        for x in new: selected[x] = name
        return bool(new)
    for base in BASE: select(base)
    for n in families: select('signatureOf' + n)
    def order():
        by_name = {}
        for (f, c), n in selected.items(): by_name.setdefault(n, []).append((f, c))
        out = []; done = set()
        def visit(item):
            if item in done: return
            done.add(item)
            code = re.sub(r'"(?:[^"\\\n]|\\.)*"', '', item[1])
            if re.match(r'enum\b', code): code = ' '.join(re.findall(r'=([^,}]*)', code) + re.findall(r'^[^{]*:([^{]*)\{', code))
            for i in dict.fromkeys(re.findall(r'(?<![.:\w])(?<!->)([A-Za-z_]\w*)\b', code)):
                c = by_name.get(i, [])
                near = [x for x in c if x[0] == item[0]] or c
                if i == selected[item] and item in near: near = near[:near.index(item)]   # overloads keep their order
                for x in near: visit(x)
            out.append((item[0], selected[item], item[1]))
        for item in list(selected): visit(item)
        return out
    return order, select, families

NOT_NEEDED = ('Entry', 'numberOfEnumerators', 'AbstractHeap', 'AbstractHeapSet', 'StubOwnEffects', 'reads', 'writes', 'AsOperation', 'NoEffects')
BASE = ('StubFamily', 'StubKey', 'StubSignature', 'StubDescriptor', 'exists', 'forEachKeyWithoutImmediate')

def heaps_of(aot):
    out = subprocess.run([*CPP, '-P', '-I', str(aot / 'stubs'), '-'], input='#define v(a, b, c, d, e, f, g, h, i, j, k, l, ownEffects, Body) @ownEffects@\n#include "AOTStubFamilies.def"\n', capture_output=True, text=True, check=True).stdout
    return sorted(set(re.findall(r'\w+', ' '.join(re.findall(r'@([^@]*)@', out)))) - set(NOT_NEEDED))

def enumerators(aot):
    out = subprocess.run([*CPP, '-P', '-I', str(aot / 'stubs'), '-'], input='#define v(Name, Linkage, forms, ...) @Name;forms@\n#include "AOTStubFamilies.def"\n', capture_output=True, text=True, check=True).stdout
    return [(n.strip(), [f.strip() for f in fs.strip()[1:-1].split(',') if f.strip()]) for n, fs in re.findall(r'@([^;@]*);([^@]*)@', out.replace('\n', ' '))]

MAIN = r'''
using namespace JSC; using namespace JSC::AOT;
static void reg(const char* n, Reg r) { if (r.isSet()) { if (r.isGPR()) printf(",\"%s\":\"g%u\"", n, r.index()); else printf(",\"%s\":\"f%u\"", n, r.index() - MacroAssembler::numberOfRegisters()); } }
int main() {
    printf("[");
    bool first = true;
    forEachKeyWithoutImmediate([&](StubKey key) {
        for (int bound = 0; bound < 2; ++bound) {
            StubKey k = bound ? key.withImmediate(0) : key;
            if (bound && !exists(k)) continue;
            StubSignature s = signatureOf(k);
            printf("%s\n{\"key\":\"%llx\",\"operands\":[", first ? "" : ",", (unsigned long long)k.bits()); first = false;
            for (unsigned i = 0; i < s.numberOfOperands; ++i) { Reg r = s.operands[i]; printf("%s\"%c%u\"", i ? "," : "", r.isGPR() ? 'g' : 'f', r.isGPR() ? r.index() : r.index() - MacroAssembler::numberOfRegisters()); }
            printf("],\"conv\":%d,\"result\":%d", s.usesCallConvention, (int)s.result);
            reg("r1", s.firstResult); reg("r2", s.secondResult); if (s.immediate) reg("imm", Reg(*s.immediate));
            if (s.result == StubResult::Flags) printf(",\"nz\":%d", s.trueCondition == MacroAssembler::NonZero);
            reg("front", s.filledOutOfResultInFront); reg("frontbody", s.filledOutOfResultInFrontOfBody); reg("front2", s.movedIntoResultInFront);
            printf("}");
        }
    });
    printf("]\n");
}
'''
def source(order, families, heaps):
    body = '#include "stub_signatures.h"\nnamespace JSC { namespace AOT {\n'
    # the heaps that the effects column names; their values do not matter here
    body += 'enum { ' + ', '.join(heaps) + ' };\nstruct StubOwnEffects { bool isDeclared { false }; };\ntemplate<typename... T> constexpr StubOwnEffects reads(T...) { return { true }; }\ntemplate<typename... T> constexpr StubOwnEffects writes(T...) { return { true }; }\nconstexpr StubOwnEffects operator|(StubOwnEffects a, StubOwnEffects) { return a; }\nconstexpr StubOwnEffects AsOperation { }, NoEffects { true };\n'
    body += 'template<typename E> inline constexpr unsigned numberOfEnumerators = 0;\nenum class Entry : uint16_t { ' + ', '.join(sorted({e for _, _, c in order for e in re.findall(r'\bEntry::(\w+)', c)})) + ' };\n'
    need = {'StubKey', 'StubSignature'}
    for f, n, c in order:
        if n.startswith('signatureOf'): c = re.sub(r'^static\s+', '', c)
        body += f'// {f.name}\n{c}\n'
        if n in need:
            need.discard(n)
            if not need: body += '\n'.join(f'StubSignature signatureOf{x}(StubKey);' for x in families) + '\nStubSignature signatureOf(StubKey);\n'
    body += 'StubSignature signatureOf(StubKey key) { switch (key.family()) {\n' + ''.join(f'case StubFamily::{n}: return signatureOf{n}(key);\n' for n in families) + '} std::abort(); }\n'
    return body + '} }\n' + MAIN

def files_of(select): return {f for f, _ in selected_count(select)}
def selected_count(select): return next(c.cell_contents for c in select.__closure__ if isinstance(c.cell_contents, dict) and c.cell_contents and isinstance(next(iter(c.cell_contents)), tuple))

def main():
    aot = Path(sys.argv[1]).resolve(); cxx = sys.argv[3] if len(sys.argv) > 3 else 'g++'
    result = {}
    for arm in (False, True):
        order, select, families = generate(aot, arm)
        with tempfile.TemporaryDirectory() as d:
            src = Path(d) / 'signatures.cpp'
            flags = [cxx, '-std=c++23', '-O0', '-w', '-fmax-errors=80', '-I', str(HERE), *(['-DSHIM_ARM64'] if arm else [])]
            heaps = heaps_of(aot)
            for turn in range(60):
                src.write_text(source(order(), families, heaps))
                r = subprocess.run(flags + ['-fsyntax-only', str(src)], capture_output=True, text=True, env={**os.environ, 'LC_ALL': 'C'})
                if not r.returncode: break
                missing = set(); lines = src.read_text().split('\n')
                for message in re.findall(r'^[^\n]*signatures\.cpp:\d+:\d+: error: [^\n]*', r.stderr, re.M):
                    line = int(re.search(r'signatures\.cpp:(\d+):', message)[1])
                    while line and not lines[line - 1].startswith('// AOT'): line -= 1
                    near = next((f for f in files_of(select) if line and f.name == lines[line - 1][3:]), None)
                    for pattern in (r"'(\w+)' was not declared", r"'(\w+)' does not name a type", r"'(\w+)' has not been declared", r"'(\w+)' is not a (?:type|class)"): missing |= {(n, near) for n in re.findall(pattern, message)}
                added = [n for n, near in sorted(missing, key=str) if select(n, near)]
                if not added: sys.exit(f'{src}: missing {sorted(missing)}\n' + '\n'.join(l for l in r.stderr.splitlines() if 'error' in l)[:5000])
            print('arm64' if arm else 'x86_64', turn + 1, 'turns,', len(order()), 'declarations', file=sys.stderr)
            subprocess.run(flags + [str(src), '-o', str(Path(d) / 'a')], check=True)
            result['arm64' if arm else 'x86_64'] = json.loads(subprocess.run([str(Path(d) / 'a')], capture_output=True, text=True, check=True).stdout)
    json.dump(result, open(sys.argv[2], 'w'))
    print({k: len(v) for k, v in result.items()})
if __name__ == '__main__': main()

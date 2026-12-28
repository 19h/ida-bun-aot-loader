"""Layouts of the engine's instance and its records, taken from the headers of oven-sh/WebKit; used by gen_abi.py.

The headers cannot be compiled alone, since they include most of JavaScriptCore. So this
1. concatenates those that declare the records, without their #includes,
2. preprocesses them, so that BUN_HARDENED, CPU(ARM64) and the FOR_EACH macros take effect,
3. keeps only the data members, constants and nested types of each struct,
4. lets clang lay the structs out (-fdump-record-layouts) and reads the offsets.
Nothing of the engine is executed. Needs clang++ (or $CLANG).
"""
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

HEADERS = """object/AOTRecordTypes.h object/AOTCellFormat.h object/AOTSlotRepresentation.h object/AOTFunctionData.h object/AOTLayoutData.h
runtime/AOTRuntimeRecords.h runtime/AOTRuntimeWords.h builtins/AOTBuiltinWords.h runtime/AOTCoroutineWords.h runtime/AOTJSONWords.h
runtime/AOTModuleWords.h runtime/AOTStringBuilderWords.h runtime/AOTInstanceLayout.h object/AOTObjectWords.h stubs/AOTStubsAccessTableWords.h
stubs/AOTStubFrames.h stubs/AOTStubWords.h stubs/AOTStubsArrayWords.h runtime/AOTPropertyCachesWords.h runtime/AOTInstance.h""".split()

SHIM = """
#include <cstdint>
#include <cstddef>
#include <array>
#include <atomic>
#include <type_traits>
#include <limits>
#include <bit>
#include <algorithm>
#include <optional>
#include <span>
using JSCShimBegin = int;
"""
MACROS = """
#define ENABLE(x) 1
#define USE(x) 0
#define CPU(x) CPU_##x
#define OS(x) OS_##x
#define OS_LINUX 1
#define OS_DARWIN 0
#define OS_WINDOWS 0
#define COMPILER(x) 1
#define KB 1024
#define MB (1024*1024)
#define ALWAYS_INLINE inline
#define NOESCAPE
#define NODELETE
#define LIFETIME_BOUND
#define JS_EXPORT_PRIVATE
#define WTF_ALLOW_UNSAFE_BUFFER_USAGE_BEGIN
#define WTF_ALLOW_UNSAFE_BUFFER_USAGE_END
#define WTF_DEPRECATED_MAKE_STRUCT_FAST_ALLOCATED(x)
"""
# What the AOT headers take from the rest of JavaScriptCore, by hand; source file behind each line.
JSC = """
namespace JSC {
typedef int64_t EncodedJSValue;                      // runtime/JSCJSValue.h
struct JSCell; struct JSObject; struct JSString; struct Structure; struct JSGlobalObject; struct VM; struct ClassInfo; struct GetterSetter; struct JSArray;
struct UniquedStringImpl; struct StringImpl; struct MicrotaskQueue; struct StoredCellLog; struct MarkStackArray; struct LocalAllocatorOpaque;
struct StructureID { uint32_t m_bits; uint32_t bits() const; };                   // runtime/StructureID.h
typedef int PropertyOffset;                          // runtime/PropertyOffset.h
typedef uint8_t IndexingType;
template<typename T> struct RememberedSlot { T value; }; // heap/RememberedSlot.h
struct StackManager { struct Mirror { Mirror* next; Mirror* prev; void* trapAwareSoftStackLimit; void* softStackLimit; }; }; // runtime/StackManager.h, wtf/SentinelLinkedList.h
struct FreeList { char* intervalStart; char* intervalEnd; void* nextInterval; uint64_t secret; unsigned originalSize; unsigned cellSize; }; // heap/FreeList.h
struct LocalAllocator { LocalAllocator* next; LocalAllocator* prev; void* directory; FreeList freeList; void* currentBlock; void* lastActiveBlock; unsigned allocationCursor; static constexpr ptrdiff_t offsetOfFreeList() { return 24; } }; // heap/LocalAllocator.h
struct MarkedSpace { static constexpr size_t sizeStep = 16; static constexpr size_t preciseCutoff = 80; }; // heap/MarkedSpace.h
struct MarkedBlockCage { static constexpr unsigned shift = 3; static constexpr uint32_t minIndex = 1 << 21; };
struct JSValue { static constexpr int32_t ValueEmpty = 0, ValueNull = 2, ValueUndefined = 10, ValueTrue = 7, ValueFalse = 6; };
static constexpr unsigned numberOfLinkTimeConstants = LINK_TIME_CONSTANTS;
enum : unsigned { HasStaticPropertyTable = 0, OverridesGetPrototype = 0, TypeInfoPerCellBit = 0 };
enum class PutMode : uint8_t { Strict, Sloppy, Define };
namespace AOT {
struct Number24 { static constexpr uint32_t max = 0xffffff; uint8_t bytes[3]; }; struct Number32 { uint8_t bytes[4]; };
struct InstanceSizes;
struct ProgramTables; struct ProgramSymbols; struct Image; struct State; struct ImageRegExp; struct ImageStringRecord; struct ImageFunction;
struct CaseConversions; struct DoubleStringCache; struct QuotedStringCache; struct SortedStorage; struct MappedCopy; struct JSONRuntime; struct StringBuilderStorage;
struct AsyncGeneratorStepInProgress; struct BuiltinDirectFunctionBinding; struct BuiltinNativeFunctionBinding; struct FieldData; struct ReturnedCaptureData; struct RecentArrays;
struct GrownCells; struct Instance;
enum class SlotRepresentation : uint8_t;
template<typename T> constexpr bool isImageRecord = true;
"""
ROOTS = ["InstancePrefix", "Instance", "Slot", "PackedSlot", "SiteAnswers", "WideSiteAnswers", "SiteCacheState", "GlobalBinding", "HashedSlot", "AbsenceFilter", "KeyedValuePlace",
         "RestOfPlaceForStores", "BoxedCallEntry", "AcceptedKindOfValue", "PrototypeChainFilter", "NameShapesOfStructure", "NameOfText", "FirstElementTransition", "ReadGroupCache", "ProxyAccessWords",
         "StringSwitchTarget", "FunctionAllocationEntry", "ClosureAddition", "ReplacedMember", "AllocationSiteRecord", "KeyOrderTransition", "KeyOrderRun", "KeyListCacheEntry",
         "EnumeratorCacheEntry", "PrototypeTransition", "CopyWithNames", "NameInCopy", "PlaceOfPrototypeProperty", "PrototypeOfClassObject", "InstanceBelowPrototype", "HeirTemplate",
         "PrivateFieldPlace", "StructuresOfHeir", "CustomAccessorRecord", "FieldExit", "FieldReturn", "ClosureFacts", "AddedExtraProperty", "FieldData", "ReturnedCaptureData", "GrownCells", "ProxyHandlerTraps"]


def strip_includes(text):
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    text = re.sub(r"//[^\n]*", "", text)
    return re.sub(r"^\s*#\s*(include|pragma)[^\n]*", "", text, flags=re.M)


def preprocess(aot, defines, clang):
    parts = [MACROS] + [strip_includes((aot / h).read_text()) for h in HEADERS if (aot / h).exists()]
    # OBJECT_OFFSETOF stays an identifier: it is only used in asserts and functions, which go.
    r = subprocess.run([clang, "-E", "-P", "-x", "c++", "-std=c++23", *defines, "-"], input="\n".join(parts), capture_output=True, text=True)
    if r.returncode:
        sys.exit(r.stderr)
    return r.stdout


def matching(text, i, open_, close):
    depth = 0
    while i < len(text):
        c = text[i]
        if c == open_:
            depth += 1
        elif c == close:
            depth -= 1
            if not depth:
                return i
        i += 1
    raise ValueError("unbalanced")


def statements(body):
    """Top-level statements of a struct body as (head, block or None, tail)."""
    i = 0
    while i < len(body):
        while i < len(body) and body[i] in " \t\n;":
            i += 1
        start = i
        block = None
        while i < len(body):
            c = body[i]
            if c == "(":
                i = matching(body, i, "(", ")") + 1
                continue
            if c == "{":
                end = matching(body, i, "{", "}")
                head = body[start:i]
                block = body[i + 1 : end]
                i = end + 1
                if re.search(r"\b(struct|union|enum|class)\b", head) and "(" not in head and "=" not in head:
                    j = body.index(";", i)
                    yield head.strip(), block, body[i:j].strip()
                    i = j + 1
                    break
                rest = re.match(r"\s*;", body[i:])
                if ")" in head and "=" not in head.split("(")[0]:  # a function body
                    yield head.strip(), block, None
                    if rest:
                        i += rest.end()
                    break
                continue  # initializer in braces
            if c == ";":
                yield body[start:i].strip(), None, ""
                i += 1
                break
            i += 1
        else:
            return


def clean(body, keep_defaults=False):
    out = []
    for head, block, tail in statements(body):
        if not head and block is None:
            continue
        if re.match(r"(static_assert|friend|template|explicit|WTF_|~|using\s+\w+::)", head):
            continue
        if re.match(r"(public|private|protected)\s*:", head):
            head = re.sub(r"^((public|private|protected)\s*:\s*)+", "", head).strip()
            if re.match(r"(static_assert|friend|template|explicit)", head) or not head:
                continue
        if block is not None and tail is not None:
            if re.match(r"enum", head):
                out.append(f"{head} {{ {block} }} {tail};")
            else:
                out.append(f"{head} {{\n{clean(block)}\n}} {tail};")
            continue
        if tail is None:
            continue
        if head.startswith("static constexpr"):
            name = head.split("=")[0].split("{")[0]
            if "(" in name or re.search(r"\b(std::|Form\b|Kind\b|auto\b)", name):
                continue
            out.append(head + ";")
            continue
        if head.startswith(("static", "constexpr", "inline")):
            continue
        flat = re.sub(r"\balignas\s*\([^()]*(\([^()]*\))?[^()]*\)", "", head)
        if "(" in re.sub(r"\[[^\]]*\]", "", flat):
            continue  # a function declaration
        head = re.sub(r"\s*\{[^{}]*\}\s*$", "", head)  # default member initializer
        head = re.sub(r"\s*=\s*[^=]*$", "", head) if not head.startswith("using") else head
        out.append(head + ";")
    return "\n".join(out)


def collect(text):
    """Definitions at namespace level, in order: structs, enums, constants."""
    i = 0
    items = []
    names = set()
    text = re.sub(r"\bnamespace\s+(\w+\s*)?\{", " ", text)
    for match in re.finditer(r"(?:(?<=[;{}])|^)\s*((?:template\s*<[^;{}]*?>\s*)?(?:struct|class)\s+(?:alignas\s*\([^{;]*?\)\s*)?(\w+)(?:\s+final)?(?:\s*:\s*(?:public\s+)?[\w:]+)?\s*)\{", text, flags=re.M):
        if match.start(1) < i:
            continue
        end = matching(text, match.end() - 1, "{", "}")
        name = match[2]
        if name not in names:
            names.add(name)
            items.append((match.start(1), "struct", name, match[1].replace("class ", "struct "), text[match.end() : end]))
        i = end
    spans = [(p, p + len(h) + len(b)) for p, _, _, h, b in items]
    inside = lambda p: any(a <= p < b for a, b in spans)
    for match in re.finditer(r"^\s*(enum(?:\s+class)?\s+(\w+)\s*(?::\s*[\w:]+)?\s*)\{([^}]*)\}\s*;", text, flags=re.M):
        if not inside(match.start(1)) and match[2] not in names:
            names.add(match[2])
            items.append((match.start(1), "enum", match[2], match[1], match[3]))
    for match in re.finditer(r"^\s*((?:inline |static )*constexpr\s+(?:unsigned|size_t|uint\d+_t|int\d+_t|ptrdiff_t|int)\s+(\w+)\s*=\s*[^;(]*(?:\([^;]*\))?[^;(]*);", text, flags=re.M):
        if not inside(match.start(1)) and match[2] not in names:
            names.add(match[2])
            items.append((match.start(1), "const", match[2], match[1], None))
    for match in re.finditer(r"^\s*(inline constexpr std::array\s+(\w+)\s*)(\{[^;]*\});", text, flags=re.M):
        if match[2] not in names:
            names.add(match[2])
            items.append((match.start(1), "const", match[2], match[1] + match[3], None))
    items.sort(key=lambda item: item[0])
    return items


def record_layouts(aot: Path, arch: str, hardened: bool, link_time_constants: int) -> dict:
    """{ record: { kind, size, fields: [{ at, depth, text }] } } with the names of the engine; `arch` is x86_64 or arm64."""
    clang = os.environ.get("CLANG", "clang++")
    defines = [f"-DCPU_X86_64={int(arch == 'x86_64')}", f"-DCPU_ARM64={int(arch == 'arm64')}"] + (["-DBUN_HARDENED=1"] if hardened else [])
    text = preprocess(aot, defines, clang)
    items = {name: (kind, head, body) for _, kind, name, head, body in collect(text)}
    aliases = {m[2]: m[1] for m in re.finditer(r"^\s*(using\s+(\w+)\s*=\s*[^;]*);", text, flags=re.M)}
    done, order = set(), []
    skip = {"Number24", "Number32", "Image", "State", "InstanceSizes", "ProgramTables"}

    def need(name, stack=()):
        if name in done or name in stack or name in skip:
            return
        body = None
        if name in items:
            kind, head, body = items[name]
            if kind == "struct":
                body = clean(body)
            source = f"{head} {{ {body or ''} }};" if kind != "const" else head + ";"
        elif name in aliases:
            source = aliases[name] + ";"
        else:
            return
        own = set(re.findall(r"\b(?:struct|enum class|enum|union)\s+(\w+)", body or "")) if name in items and items[name][0] == "struct" else set()
        for word in re.findall(r"[A-Za-z_]\w*", source):
            if word != name and word not in own:
                need(word, stack + (name,))
        if name not in done:
            done.add(name)
            order.append(source)

    for root in ROOTS:
        need(root)
    forward = "\n".join(f"struct {n};" for n in items if items[n][0] == "struct" and "template" not in items[n][1] and "alignas" not in items[n][1])
    program = SHIM + JSC.replace("LINK_TIME_CONSTANTS", str(link_time_constants)) + forward + "\n" + "\n".join(order)
    program += "\n} }\nusing namespace JSC; using namespace JSC::AOT;\n" + "\n".join(f"static_assert(sizeof({r}) > 0);" for r in ROOTS if r in done) + "\n"
    target = {"arm64": "aarch64"}.get(arch, arch) + "-linux-gnu"
    with tempfile.TemporaryDirectory() as directory:
        source = Path(directory) / "instance.cpp"
        source.write_text(program)
        r = subprocess.run(
            [clang, "-std=c++23", "-w", "-ferror-limit=30", "-fsyntax-only", f"--target={target}", "-Xclang", "-fdump-record-layouts-complete", str(source)],
            capture_output=True, text=True,
        )
    if r.returncode:
        sys.exit(r.stderr)
    return parse_layouts(r.stdout)


def parse_layouts(dump):
    layouts = {}
    for block in dump.split("*** Dumping AST Record Layout")[1:]:
        lines = [l for l in block.split("\n") if "|" in l]
        first = lines[0].split("|", 1)[1].strip()
        name = re.sub(r"\s*\(empty\)$", "", first)
        if "JSC::" not in name:
            continue
        name = re.sub(r"^(struct|union|class)\s+", "", name).replace("JSC::AOT::", "").replace("JSC::", "")
        size = re.search(r"\[sizeof=(\d+)", block)
        fields = []
        for l in lines[1:]:
            left, right = l.split("|", 1)
            if not left.strip():
                continue
            indent = len(right) - len(right.lstrip())
            fields.append({"at": left.strip(), "depth": (indent - 1) // 2, "text": right.strip()})
        layouts[name] = {"kind": first.split()[0], "size": int(size[1]), "fields": fields}
    return layouts


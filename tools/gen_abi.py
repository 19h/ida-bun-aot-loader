#!/usr/bin/env python3
"""Generate src/aot_abi.inc: C declarations of what compiled code works with, from checkouts of oven-sh/WebKit.

Usage:
  gen_abi.py <format version>=<WebKit>/Source/JavaScriptCore ... > src/aot_abi.inc

The records of the runtime (values, cells, the instance around the register r13 or x26) are private to the engine, so
their layouts come from its headers; see abi_records.py, which needs clang++ (or $CLANG). An image does not state which
build of the engine it is for. The loader checks each layout against the code of the image before it uses the names.

A format version can be given several times. The first checkout gives the layouts, the others only the names of their
constants (bytecode/LinkTimeConstant.h), because builds that differ in nothing else differ in the length of that list.

The records of the image itself (aot_types.h next to this file) are written by hand after the headers in aot/. Their
sizes are checked here against the ones that the engine asserts.

The file in the repository is from these commits of oven-sh/WebKit:
  6  6b9bb889bd65b790a1c2b4ca0bad8f9f58797d92
  7  10a8e1c69ff0cb8ff12985b76a13a181c47772bd
  8  30fda2041ad716a800f28052693172d0655822e1
  8  98ba5155977261a0fdb17431816ab17b7fff031b
  10 0820451bc8418dc4e1c6c3e0abd991621484276a
"""
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.dont_write_bytecode = True
from abi_records import record_layouts
from gen_tables import read_program_tables, read_runtime_entries, read_stub_families, without_comments

HERE = Path(__file__).resolve().parent

SCALARS = {
    "uint8_t": ("unsigned __int8", 1), "int8_t": ("__int8", 1), "_Bool": ("bool", 1), "char": ("char", 1), "unsigned char": ("unsigned __int8", 1),
    "uint16_t": ("unsigned __int16", 2), "int16_t": ("__int16", 2), "uint32_t": ("unsigned int", 4), "int32_t": ("int", 4),
    "unsigned int": ("unsigned int", 4), "int": ("int", 4), "PropertyOffset": ("int", 4), "uint64_t": ("unsigned __int64", 8), "int64_t": ("__int64", 8),
    "uintptr_t": ("unsigned __int64", 8), "intptr_t": ("__int64", 8), "ptrdiff_t": ("__int64", 8), "size_t": ("unsigned __int64", 8),
    "unsigned long": ("unsigned __int64", 8), "double": ("double", 8), "EncodedJSValue": ("JSValue", 8), "void": ("void", 0),
}
# Declared in CELLS below, or only by name.
CELL_TYPES = {"JSCell", "JSObject", "JSString", "Structure", "JSArray", "Butterfly", "GetterSetter", "Exception"}
OPAQUE = ["JSGlobalObject", "ClassInfo", "MicrotaskQueue", "StoredCellLog", "MarkStackArray"]
KNOWN = CELL_TYPES | set(OPAQUE) | {"VM", "UniquedStringImpl"}
# Records of the runtime that are also in aot_types.h, by their names there.
SHARED = {"FunctionKindData": "AOTFunctionKind", "SlotData": "AOTSlotData", "ClosureFacts": "AOTClosureFacts"}
PREFIX_SIZE = 0xE0

# Values and cells: runtime/JSCJSValue.h, runtime/JSCell.h and the headers named like the cells; object/AOTCellFormat.h.
VALUES = """struct Exception;
struct VM { unsigned __int64 _gap0; Exception *exception; };
typedef unsigned int StructureID;
enum AOTKey : unsigned int { noKey = 0x0 };
typedef AOTStringHeader UniquedStringImpl;
enum JSValue : unsigned __int64 { JSNull = 0x2, JSFalse = 0x6, JSTrue = 0x7, JSUndefined = 0xa };
struct AOTTrueIfNotZero { bool isFalse; };
struct AOTValueAndKept { JSValue value; JSValue kept; };
struct AOTValueAndZero { JSValue value; bool isZero; };
struct AOTValueAndTruth { JSValue value; bool isFalse; };
struct AOTValueKeptAndTruth { JSValue value; JSValue kept; bool isFalse; };"""
CELLS = """struct JSCell { StructureID structureID; unsigned __int8 indexingTypeAndMisc; JSType type; unsigned __int8 flags; unsigned __int8 cellState; };
struct Butterfly { unsigned int publicLength; unsigned int vectorLength; JSValue elements[1]; };
typedef JSValue *__shifted(Butterfly, 8) JSElements;
struct JSObject { JSCell cell; void *butterfly; JSValue inlineStorage[1]; };
struct Structure { JSCell cell; unsigned int typeInfoBlob; unsigned __int16 outOfLineTypeFlags; unsigned __int8 inlineCapacity; unsigned __int8 lock; unsigned __int8 keyedAddsPastTransitionLimit; unsigned __int8 prototypeReflattenCount; unsigned __int8 _gap12[2]; unsigned int bitField; unsigned __int8 transitionPropertyAttributes; unsigned __int8 variant; unsigned __int16 transitionOffset; unsigned __int16 maxOffset; unsigned __int8 markingStamp; unsigned __int8 cellVisitKind; unsigned int propertyHash; unsigned __int8 _gap24[4]; unsigned __int64 seenProperties; JSGlobalObject *realm; JSValue prototype; JSCell *cachedPrototypeChain; JSCell *previousOrRareData; unsigned __int64 transitionPropertyName; const ClassInfo *classInfo; unsigned __int64 transitionTable; JSCell *propertyTable; unsigned __int64 transitionWatchpointSet; };
struct JSString { JSCell cell; unsigned __int64 fiber; unsigned int length; unsigned int fiber1Lower; unsigned __int16 fiber1Upper; unsigned __int16 fiber2Lower; unsigned int fiber2Upper; };
struct GetterSetter { JSCell cell; JSCell *getter; JSCell *setter; };
struct Exception { JSCell cell; JSValue value; };
struct JSArray { JSCell cell; JSElements butterfly; };
struct JSBigInt { JSCell cell; unsigned int length; unsigned int hash; unsigned __int64 digits[1]; };
struct JSPromise { JSCell cell; void *butterfly; unsigned __int64 payloadAndFlags; JSValue slot; };
struct JSArrayBufferView { JSCell cell; void *butterfly; void *vector; unsigned __int64 length; unsigned __int64 byteOffset; unsigned __int8 mode; unsigned __int8 _gap29[7]; };
struct RegExpObject { JSCell cell; void *butterfly; unsigned __int64 regExpAndFlags; JSValue lastIndex; };
struct JSFunction { JSCell cell; void *butterfly; JSCell *scope; unsigned __int64 executableOrRareData; };
struct JSBoundFunction { JSCell cell; void *butterfly; JSCell *scope; unsigned __int64 executableOrRareData; JSCell *targetFunction; JSValue boundThis; JSValue boundArgs[3]; JSString *name; double length; unsigned int numberOfBoundArgs; unsigned __int8 canConstruct; bool isTainted; unsigned __int8 _gap5E[2]; };
struct AOTObject { JSCell cell; unsigned int orderWord; unsigned int shapeWord; JSValue fields[1024]; };
struct AOTClosure { JSCell cell; void *butterfly; JSCell *scope; unsigned __int64 executableOrRareData; unsigned __int64 entry; JSValue captures[256]; };
struct AOTSlimClosure { JSCell cell; unsigned __int64 entry; JSValue captures[8]; };
struct AOTEnvironment { StructureID structureID; unsigned __int8 shapeLowByte; JSType type; unsigned __int8 shapeHighByte; unsigned __int8 cellState; JSValue variables[1024]; };
struct JSValueOrException { JSValue value; Exception *exception; };
struct JSCellOrException { JSCell *value; Exception *exception; };
struct UInt64OrException { unsigned __int64 value; Exception *exception; };
struct DoubleOrException { double value; Exception *exception; };
struct UGPRPair { unsigned __int64 first; unsigned __int64 second; };
struct AOTStackMirror { AOTStackMirror *next; AOTStackMirror *prev; unsigned __int64 trapAwareSoftStackLimit; unsigned __int64 softStackLimit; };
struct AOTAcceptedKindOfValue { unsigned int type; unsigned int kind; };"""

# Members whose C++ type says less than what is known: void pointers, and records that the headers only declare.
BETTER_MEMBERS = {
    "void *closureCells;": "unsigned int *closureCells;",
    "void *singleCharacterStrings;": "JSCell **singleCharacterStrings;",
    "const void *tables;": "const AOTProgramTables *tables;",
    "const void *stringRecords;": "const AOTStringRecord *stringRecords;",
    "const unsigned int *stringWords;": "const AOTStringWord *stringWords;",
    "const unsigned int *stringConstants;": "const AOTPlacedString *stringConstants;",
    "const void *regExps;": "const AOTRegExp *regExps;",
    "const void *returnedCaptures;": "const AOTReturnedCapture *returnedCaptures;",
    "void **runtimeTable;": "AOTRuntimeTable *runtimeTable;",
}

# ---- types of the runtime operations -------------------------------------------------------------------------------

# Type in the schema -> type for IDA.
OPERATION_TYPES = {
    "void": "void", "size_t": "unsigned __int64", "int32_t": "int", "uint32_t": "unsigned int", "int64_t": "__int64", "uint64_t": "unsigned __int64",
    "double": "double", "EncodedJSValue": "JSValue", "JSCell*": "JSCell *", "UGPRPair": "UGPRPair", "SiteCache": "AOTSlot *",
    "UniquedStringImpl*": "UniquedStringImpl *", "void*": "void *", "const void*": "const void *", "uint8_t*": "unsigned __int8 *",
    "const uint8_t*": "const unsigned __int8 *", "Latin1Character*": "unsigned __int8 *", "const Latin1Character*": "const unsigned __int8 *",
    "char16_t*": "unsigned __int16 *", "const char16_t*": "const unsigned __int16 *", "EncodedJSValue*": "JSValue *",
    "const EncodedJSValue*": "const JSValue *", "uint64_t*": "unsigned __int64 *", "const uint64_t*": "const unsigned __int64 *",
    "uint32_t*": "unsigned int *", "const uint32_t*": "const unsigned int *", "JSGlobalObject*": "JSGlobalObject *", "Butterfly*": "Butterfly *",
    "VM*": "VM *", "Instance*": "AOTInstance *",
}
# An operation that can throw returns the exception behind its result, OperationReturnType<T> of runtime/OperationResult.h:
# in rdx (x1) next to a value, in rax (x0) for void.
THROWING = {"EncodedJSValue": "JSValueOrException", "JSCell*": "JSCellOrException", "void": "Exception *", "double": "DoubleOrException", "UGPRPair": "UGPRPair"}
# Not in the schema: runtime/AOTRuntimeTable.h, dfg/DFGOperations.h.
OUTSIDE = {
    "operationArrayIndexOfValueInt32OrContiguous": ("int32_t", "JSGlobalObject* globalObject, Butterfly* butterfly, EncodedJSValue searchElement, int32_t index", True),
    "operationArrayIncludesValueInt32OrContiguous": ("int32_t", "JSGlobalObject* globalObject, Butterfly* butterfly, EncodedJSValue searchElement, int32_t index", True),
    "operationAOTLookupExceptionHandler": ("UGPRPair", "VM* vm, Instance* inst", False),
    "operationAOTBytesAllocatedAtPrologueCheck": ("UGPRPair", "Instance* inst, const void* returnAddress", False),
    "operationAOTCopyDataPropertiesByFieldMap": ("void", "Instance* inst, JSCell* target, EncodedJSValue source, uint32_t excludedRun, uint32_t count, const EncodedJSValue* excludedKeys", True),
}
THUNKS = ("HandleException", "VirtualCallTrampoline", "NonConstructorHostFunction")
KEYWORDS = {"this", "class", "new", "delete", "default", "register", "operator", "template", "typename", "private", "public", "union", "near", "far"}


def macro_names(path: Path, macro: str) -> list[str]:
    body = re.search(rf"#define {macro}\(\w+(?:, \w+)*\)[ \t]*\\\n((?:[^\n]*\\\n)*[^\n]*)", path.read_text())
    return re.findall(r"^\s*\w+\((\w+)", body[1], flags=re.M)


def enumerators(path: Path, name: str) -> list[str]:
    body = re.search(rf"enum class {name}[^{{]*\{{(.*?)\}};", without_comments(path.read_text()), flags=re.S)
    return re.findall(r"(\w+)\s*(?:=[^,]*)?(?:,|$)", body[1].strip())


def schema_enumerators(path: Path, name: str) -> list[str]:
    body = re.search(rf"^enum {name} \{{\s*\| engine ([\w\s]*)", without_comments(path.read_text()), flags=re.M)
    return body[1].split()


def enum(name: str, prefix: str, names: list[str], width: str = "unsigned __int8") -> str:
    return f"enum {name} : {width} {{ " + ", ".join(f"{prefix}{n} = {i:#x}" for i, n in enumerate(names)) + " };"


def link_time_constants(jsc: Path) -> list[str]:
    """In the order of LinkTimeConstant: marked built-ins by name (builtins_generate_combined_header.py), then a list."""
    marked = []
    for file in [*sorted((jsc / "builtins").glob("*.js")), *sorted((jsc / "inspector").glob("*.js"))]:
        marked += re.findall(r"@linkTimeConstant\s*\n(?:@[^\n]*\n)*\s*(?:async\s+)?function\s*\*?\s*(\w+)", file.read_text())
    text = (jsc / "bytecode/LinkTimeConstant.h").read_text()
    listed = re.search(r"#define JSC_FOREACH_LINK_TIME_CONSTANTS(.*?)#define DECLARE_LINK", text, flags=re.S)
    return sorted(marked) + re.findall(r"\bv\((\w+), nullptr\)", listed[1])


# ---- records -------------------------------------------------------------------------------------------------------


def struct(name: str, fields: list, size: int) -> str:
    """fields: (offset, size, declaration). Gaps become members, so that nothing depends on the packing that IDA uses."""
    out, at = [f"struct {name} {{"], 0
    for offset, width, text in fields:
        if offset < at:
            sys.exit(f"{name}: {text} at {offset:#x} overlaps {at:#x}")
        if offset > at:
            out.append(f"  unsigned __int8 _gap{at:X}[{offset - at}];")
        out.append(f"  {text}")
        at = offset + width
    if size > at:
        out.append(f"  unsigned __int8 _gap{at:X}[{size - at}];")
    return "\n".join(out + ["};"])


class Records:
    """C declarations of the engine's records, and the scalar members that they come down to."""

    def __init__(self, layouts: dict, named_arrays: dict, known: set):
        self.layouts, self.named_arrays, self.known = layouts, named_arrays, known
        self.out, self.done, self.forward = [], set(), set()
        self.members = {}  # record: [(offset, size of an element or 0 if it is opaque, count, name, record of the element)]

    def name(self, record: str) -> str:
        return SHARED.get(record) or "AOT" + record.replace("::", "_")

    def c_type(self, text: str, owner: str):
        """(C type, size of an element, count, dimensions, record of the element)"""
        dimensions = ""
        array = re.match(r"^(.*?)((?:\[\d+\])+)$", text)
        if array:
            text, dimensions = array[1].strip(), array[2]
        text = re.sub(r"^(struct|union|class|enum) ", "", text).replace("JSC::AOT::", "").replace("JSC::", "")
        array = re.match(r"std::array<(?:struct |enum )?(.*), (\d+)>$", text)
        if array:
            inner, size, _, more, record = self.c_type(array[1], owner)
            dimensions += f"[{array[2]}]{more}"
            return inner, size, count_of(dimensions), dimensions, record
        if text.startswith("ZeroedStorage<"):
            return "AOTStackMirror", 32, count_of(dimensions), dimensions, "opaque"
        if text == "StructureID":
            return "StructureID", 4, count_of(dimensions), dimensions, None
        text = text.replace("RememberedSlot<JSCell *>", "JSCell *")
        parts = re.match(r"^((?:const )?)((?:unsigned )?[\w:]+)((?:\s*\*(?:\s*const)?)*)\s*$", text)
        if not parts:
            sys.exit(f"{owner}: type {text!r}")
        const, base, stars = parts[1], parts[2], re.sub(r"\s|const", "", parts[3])
        record = None
        if base in SCALARS:
            c, size = SCALARS[base]
        elif base == "Kind":
            c, size = "AOTSlotKind", 1
        elif base == "JSONSourceEncoding":
            c, size = "unsigned __int8", 1
        elif base in KNOWN:
            c, size = base, 0
        else:
            record = next((r for r in (f"{owner}::{base}", base) if r in self.layouts), None)
            if record:
                c, size = self.name(record), self.layouts[record]["size"]
                if c not in self.known:
                    self.forward.add(record) if stars else self.emit(record)
            elif stars:
                c, size = "void", 0
            else:
                sys.exit(f"{owner}: type {text!r}")
        if stars:
            return f"{const}{c} {stars}", 8, count_of(dimensions), dimensions, None
        return c, size, count_of(dimensions), dimensions, record

    def emit(self, record: str) -> None:
        if record in self.done or self.name(record) in self.known:
            return
        self.done.add(record)
        rows = self.layouts[record]["fields"]
        scalars = []

        def read(i: int, depth: int) -> tuple[int, list]:
            """The members from row i on that are at least this deep."""
            got = []
            while i < len(rows) and rows[i]["depth"] >= depth:
                row = rows[i]
                at = int(row["at"].split(":")[0])
                end = i + 1
                while end < len(rows) and rows[end]["depth"] > depth:
                    end += 1
                text = row["text"]
                if text.endswith("(base)"):
                    got += read(i + 1, depth + 1)[1]
                elif text.endswith(")"):  # an anonymous struct or union
                    nested = read(i + 1, depth + 1)[1]
                    if text.startswith("union"):
                        body = "\n    ".join(f[2] for f in nested)
                        got.append((at, max(f[0] + f[1] for f in nested) - at, f"union {{\n    {body}\n  }};"))
                    else:
                        parts, cursor = [], at
                        for f in nested:
                            if f[0] > cursor:
                                parts.append(f"unsigned __int8 _gap{cursor:X}[{f[0] - cursor}];")
                            parts.append(f[2])
                            cursor = f[0] + f[1]
                        got.append((at, cursor - at, "struct { " + " ".join(parts) + " };"))
                else:
                    parts = re.match(r"^(.*?)(\w+)$", text)
                    kind, member = parts[1].strip(), parts[2]
                    if ":" in row["at"]:
                        low, high = map(int, row["at"].split(":")[1].split("-"))
                        c, unit, *_ = self.c_type(kind, record)
                        start = at // unit * unit
                        text = f"{c} {member} : {high - low + 1};"
                        if (at - start) * 8 + low:  # in the unit of the member before
                            last = got.pop()
                            got.append((last[0], last[1], f"{last[2]} {text}"))
                        else:
                            got.append((start, unit, text))
                            scalars.append((start, unit, 1, member, None))
                    elif (record, member) in self.named_arrays:
                        names, element, width, dimensions = self.named_arrays[record, member]
                        inner = f"AOT{member[0].upper()}{member[1:]}"
                        size = width * len(names)
                        if names != "constants":
                            space = "" if element.endswith("*") else " "
                            self.out.append(struct(inner, [(k * width, width, f"{element}{space}{n}{dimensions};") for k, n in enumerate(names)], size))
                        got.append((at, size, f"{inner} {member};"))
                        scalars.append((at, 16 if element.startswith("AOT") else 4 if element == "StructureID" else 8, 0, member, element[3:] if element.startswith("AOT") else None))
                        scalars[-1] = (at, scalars[-1][1], size // scalars[-1][1], member, scalars[-1][4])
                    else:
                        c, size, count, dimensions, inner = self.c_type(kind, record)
                        got.append((at, size * count, f"{c}{'' if c.endswith('*') else ' '}{member}{dimensions};"))
                        scalars.append((at, size, count, member, inner))
                i = end
            return i, got

        fields = read(0, 1)[1]
        self.members[record] = scalars
        text = struct(self.name(record), fields, self.layouts[record]["size"])
        for old, new in BETTER_MEMBERS.items():
            text = text.replace(f" {old}", f" {new}")
        self.out.append(text)

    def flat(self, record: str, base: int = 0, path: str = "") -> list:
        """(offset, size of an element, count, path) of all scalars; 0 is the size of storage that says nothing about its elements."""
        out = []
        for at, size, count, name, inner in self.members[record]:
            if inner == "opaque":
                out.append((base + at, 0, size * count, path + name))
            elif inner and count == 1:
                out += self.flat(inner, base + at, f"{path}{name}.")
            elif inner:
                parts = self.flat(inner)
                if len({p[1] for p in parts}) == 1 and parts[0][1]:
                    out.append((base + at, parts[0][1], size * count // parts[0][1], path + name))
                else:
                    for i in range(count):
                        out += self.flat(inner, base + at + i * size, f"{path}{name}[{i}].")
            else:
                out.append((base + at, size, count, path + name))
        return out


def count_of(dimensions: str) -> int:
    count = 1
    for number in re.findall(r"\d+", dimensions):
        count *= int(number)
    return count


def read_engine(jsc: Path, arch: str, hardened: bool, constants: list[str], known: set):
    """(texts of the declarations in their order, scalars of the prefix, scalars of the instance, size, offset of the constants)"""
    aot = jsc / "aot"
    layouts = record_layouts(aot, arch, hardened, len(constants))
    if layouts["InstancePrefix"]["size"] != PREFIX_SIZE:
        sys.exit("the prefix of the instance has another size")
    kinds = macro_names(aot / "runtime/AOTRuntimeRecords.h", "FOR_EACH_AOT_SLOT_KIND")
    with_handlers = kinds.index("Uncacheable") + 1
    words = aot / "runtime/AOTPropertyCachesWords.h"
    tables = macro_names(words, "FOR_EACH_AOT_SLOT_HANDLER_TABLE") + ["Answer" + n for n in enumerators(words, "AnswerHandlerTable")]
    named = {
        ("RealmWords", "linkTimeConstants"): (constants, "JSValue", 8, ""),
        ("Instance" if hardened else "PropertyCacheWords", "handlers"): (tables, "void *", 8 * with_handlers, f"[{with_handlers}]"),
        ("InstanceHeader", "typeStrings"): (["Undefined", "BigInt", "Boolean", "Number", "String", "Symbol", "Object", "Function"], "JSString *", 8, ""),
        ("AllocationWords", "inlineAllocations"): (enumerators(aot / "runtime/AOTInstance.h", "InlineAllocation"), "AOTInlineAllocationData", 16, ""),
        ("StubWords", "returnAddresses"): (enumerators(aot / "stubs/AOTStubFrames.h", "StubFrameKind"), "const void *", 8, ""),
        ("InstancePrefix", "collectionStructureIDs"): (["Map", "Set", "RegExp", "Buffer"], "StructureID", 4, ""),
    }
    for (record, member), (names, _, width, _) in named.items():
        if member == "typeStrings":
            record = "Instance"  # a base
        row = next(f for f in layouts[record]["fields"] if f["text"].endswith(" " + member))
        # clang states the size of a record, not of a member; the next member or the end says it for an array.
        later = [int(f["at"].split(":")[0]) for f in layouts[record]["fields"] if int(f["at"].split(":")[0]) > int(row["at"]) and f["depth"] <= row["depth"]]
        size = (min(later) if later else layouts[record]["size"]) - int(row["at"])
        if size != width * len(names):
            sys.exit(f"{record}::{member} has {size} bytes, but {len(names)} names of {width}")
    r = Records(layouts, named, known)
    if hardened:
        named[("Instance", "typeStrings")] = named[("InstanceHeader", "typeStrings")]
    named[("Instance", "typeStrings")] = named[("InstanceHeader", "typeStrings")]
    r.emit("InlineAllocationData")
    for name in ("Slot", "PackedSlot", "SiteAnswers", "GlobalBinding", "KeyedValuePlace", "RestOfPlaceForStores", "BoxedCallEntry", "InstancePrefix", "Instance"):
        r.emit(name)
    while missing := [n for n in sorted(r.forward) if n not in r.done]:  # what is only pointed to
        for n in missing:
            r.emit(n)
    forward = "\n".join(f"struct {r.name(n)};" for n in sorted(r.forward | {"RuntimeTable", "Instance"}))
    declarations = [enum("AOTSlotKind", "SlotKind_", kinds), forward] + [t for t in r.out if not t.startswith("struct AOTLinkTimeConstants ")]
    instance = r.flat("Instance")
    constants_at = next(o for o, _, _, path in instance if path == "realm.linkTimeConstants")
    return declarations, r.flat("InstancePrefix"), instance, layouts["Instance"]["size"], constants_at


# ---- runtime operations -------------------------------------------------------------------------------------------


def parameters_of(text: str) -> str:
    out = []
    for i, part in enumerate(p.strip() for p in text.split(",") if p.strip()):
        m = re.fullmatch(r"((?:const\s+)?\w+\s*\**)\s*(\w+)?", part)
        kind = m and OPERATION_TYPES.get(re.sub(r"\s*\*", "*", " ".join(m[1].split())))
        if not kind:
            sys.exit(f"cannot read the parameter {part!r}; its type may be missing in OPERATION_TYPES")
        name = (m[2] + "_" if m[2] in KEYWORDS else m[2]) or f"a{i + 1}"
        if kind == "unsigned int" and name in ("key", "name"):  # StringID of a property key
            kind = "AOTKey"
        out.append(f"{kind}{'' if kind.endswith('*') else ' '}{name}")
    return ", ".join(out)


def operation(result: str, parameters: str, throws: bool, preserves: bool) -> tuple[str, str, int]:
    returned = THROWING.get(result, "UInt64OrException") if throws else OPERATION_TYPES[result]
    return returned, parameters_of(parameters) or "void", 0 if not preserves else 2 if result == "UGPRPair" else 1


def read_operations(aot: Path) -> dict:
    """{ name: (result, parameters, what it preserves) } of ir/schema; parse-entries.ts there has the grammar of the lines."""
    cmake = (aot / "ir/AOTSchemaFiles.cmake").read_text()
    files = re.findall(r"aot/(\S+\.def)", cmake.split("JavaScriptCore_AOT_SCHEMA_INPUTS", 1)[1].split(")", 1)[0])
    texts = {file: without_comments((aot / file).read_text()) for file in files}
    named = {m[1]: m[2] for text in texts.values() for m in re.finditer(r"^effects\s+(\w+)\s*=\s*([^\n;]+)", text, flags=re.M)}

    def words_of(effects: str, depth: int = 0) -> set:
        words = set(re.findall(r"\w+", re.sub(r"\([^)]*\)", "", effects)))
        for word in list(words):
            if word in named and depth < 8:
                words |= words_of(named[word], depth + 1)
        return words

    out = {}
    for file, text in texts.items():
        for line in re.findall(r"^runtime\s[^\n]*", text, flags=re.M):
            m = re.fullmatch(r"runtime\s+([\w\s,]+?)\s*:\s*((?:const\s+)?\w+\**)\s*\(([^)]*)\)\s*;\s*([^;]*?)\s*(?:;\s*(leaf)(\s+preserveMost)?)?\s*", line)
            if not m:
                sys.exit(f"{file}: cannot read {line!r}")
            throws = bool(words_of(m[4]) & {"throws", "unknownCode", "terminates"})
            parameters = m[3] if m[5] else ", ".join(p for p in ("Instance* inst", m[3].strip()) if p)
            for name in re.findall(r"\w+", m[1]):
                out["operationAOT" + name] = operation(m[2], parameters, throws, bool(m[6]))
    for name, (result, parameters, throws) in OUTSIDE.items():
        out[name] = operation(result, parameters, throws, False)
    return out


# ---- element types of sections and tables -------------------------------------------------------------------------

SECTIONS = """Functions:unsigned int FunctionStarts:unsigned int CodeGranules:unsigned int InnerEntries:AOTInnerEntry Frames:AOTFrame FrameMaps:unsigned int
ClosureWords:unsigned __int64 Positions:unsigned __int8 FaultSites:unsigned __int8 SideTables:unsigned __int8 SharedCodeCopies:unsigned int
Strings:AOTStringWord LongStrings:unsigned int Text: Identifiers:unsigned __int8 StringConstants:AOTPlacedString NamesOfSites:unsigned __int16
StringHeaders:AOTStringHeader RegExps:AOTRegExp RegExpHashes:AOTRegExpHash RegExpDetails:unsigned __int8 WebAssemblyDirectory:unsigned __int8 ProgramTables:
StubAddresses:AOTStubAddress StubReturnSites:AOTStubReturnSite MethodTable:unsigned int SlotHandlers:unsigned int InlinedStrings:unsigned __int8"""
SIZES = {"unsigned __int8": 1, "unsigned __int16": 2, "unsigned int": 4, "unsigned __int64": 8}
ELEMENTS = {"uint8_t": "unsigned __int8", "uint16_t": "unsigned __int16", "uint32_t": "unsigned int", "uint64_t": "unsigned __int64", "Number24": "AOTNumber24",
            "ReturnedCaptureData": "AOTReturnedCapture"}


def table_elements(aot: Path) -> dict:
    """{ table: (C type, size that the engine asserts) }"""
    headers = "\n".join(without_comments(f.read_text()) for d in ("object", "runtime", "ir", "builtins", "image") for f in sorted((aot / d).glob("*.h")))
    sizes = {}
    for name, size in re.findall(r"sizeof\((\w+)\) == (\d+)", headers):
        sizes.setdefault(name, int(size))
    out = {}
    for group in ("OBJECT", "FUNCTION", "OPERATION", "MODULE"):
        body = re.search(rf"#define FOR_EACH_AOT_{group}_PROGRAM_TABLE\(v\)[ \t]*\\\n((?:.*\\\n)*.*\n)", headers)
        for table, element in re.findall(r"v\((\w+), ([\w:]+)\)", body[1]):
            c = ELEMENTS.get(element) or "AOT" + re.sub("Data$", "", element)
            out[table] = (c, SIZES.get(c) or {"Number24": 3}.get(element) or sizes[element])
    if list(out) != read_program_tables(aot):
        sys.exit("the tables have another order than in gen_tables.py")
    return out


# ---- check and output ---------------------------------------------------------------------------------------------


def check(texts: list[str], constants: list[str], sizes: dict, instance: list, instance_size: int, what: str) -> None:
    """Lets clang read the declarations, and compares sizes and offsets with those of the engine."""
    source = "#define __int8 char\n#define __int16 short\n#define __int64 long long\n#define __shifted(a, b)\n#include <stddef.h>\n#define bool _Bool\n"
    text = "\n".join(texts)
    text = text.replace("struct AOTRealmWords {", "struct AOTLinkTimeConstants { " + " ".join(f"JSValue {n};" for n in constants) + " };\nstruct AOTRealmWords {", 1)
    # C++ takes the names of structs as types.
    source += text + "\n"
    source += "\n".join(f'static_assert(sizeof({name}) == {size}, "{name}");' for name, size in sizes.items())
    source += f'\nstatic_assert(sizeof(AOTInstance) == {instance_size}, "AOTInstance");\n'
    for offset, _, _, path in instance:
        source += f'static_assert(__builtin_offsetof(AOTInstance, {path}) == {offset}, "{path}");\n'
    with tempfile.TemporaryDirectory() as directory:
        file = Path(directory) / "types.cpp"
        file.write_text(source.replace("#define bool _Bool\n", ""))
        r = subprocess.run([os.environ.get("CLANG", "clang++"), "-std=c++23", "-w", "-fms-extensions", "-Wno-invalid-offsetof", "-fsyntax-only", "-ferror-limit=20", str(file)], capture_output=True, text=True)
    if r.returncode:
        sys.exit(f"{what}: the declarations do not agree with the engine\n{r.stderr}")


def quote(text: str) -> str:
    if len(text) > 16000 or ')"' in text:
        sys.exit("a declaration is too long for a string literal")
    return f'R"({text})"' if "\n" in text else '"' + text + '"'


def main(arguments: list[str]) -> None:
    if not arguments or not all(re.fullmatch(r"\d+=.+", a) for a in arguments):
        sys.exit(__doc__)
    checkouts = {}
    for argument in arguments:
        version, _, root = argument.partition("=")
        checkouts.setdefault(version, []).append(Path(root))
    image_records = re.sub(r"/\*.*?\*/\n?", "", (HERE / "aot_types.h").read_text(), flags=re.S).strip()
    image_records = re.sub(r"\n\n+", "\n", image_records)
    in_image = set(re.findall(r"^(?:struct|enum)(?: __attribute__\(\(packed\)\))? (\w+) (?::[^{]*)?\{", image_records, flags=re.M))

    texts, layouts, elements, operations, orders, lists = [], [], {}, {}, {}, []
    number_of = {}

    def number(text: str) -> int:
        if text not in number_of:
            number_of[text] = len(texts)
            texts.append(text)
        return number_of[text]

    # Lines, so that each literal stays short; a record can take several.
    image_texts, part = [], ""
    for line in re.split(r"\n(?=struct|enum)", image_records):
        if len(part) + len(line) > 12000:
            image_texts.append(part)
            part = ""
        part += ("\n" if part else "") + line
    image_texts.append(part)

    for version, roots in checkouts.items():
        jsc = roots[0]
        aot = jsc / "aot"
        for root in roots:
            names = link_time_constants(root)
            if (int(version), names) not in lists:
                lists.append((int(version), names))
        constants = link_time_constants(jsc)
        types = re.search(r"#define FOR_EACH_JS_TYPE\(macro\)[ \t]*\\\n((?:[^\n]*\\\n)*[^\n]*)", (jsc / "runtime/JSType.h").read_text())
        common = [
            enum("AOTSlotRepresentation", "Slot_", schema_enumerators(aot / "ir/schema/runtime-records.def", "SlotRepresentation")),
            *image_texts, "\n".join(f"struct {n};" for n in OPAQUE), VALUES, enum("JSType", "", re.findall(r"macro\((\w+)\s*,", types[1])), *CELLS.split("\n"),
        ]
        for table, (c, size) in table_elements(aot).items():
            if elements.setdefault(table, (c, size)) != (c, size):
                sys.exit(f"{table} has other elements in another version")
        sizes = {c: size for c, size in elements.values() if c not in SIZES}
        for arch, hardened in (("x86_64", False), ("arm64", False), ("x86_64", True), ("arm64", True)):
            declarations, prefix, instance, size, constants_at = read_engine(jsc, arch, hardened, constants, in_image)
            check(common + ["struct AOTProgramTables;"] + declarations, constants, sizes, instance, size, f"{version} {arch}")
            layouts.append((version, arch, hardened, size, constants_at, len(constants), [number(t) for t in common + declarations], prefix, instance))
        for name, row in read_operations(aot).items():
            if operations.setdefault(name, row) != row:
                sys.exit(f"{name} has another prototype in another version")
        _, front_ends = read_stub_families(aot)
        orders[version] = read_runtime_entries(aot, front_ends)

    # Front ends of the schema's operations have their prototypes; what is left are thunks and addresses of data.
    for name in {n for order in orders.values() for n in order}:
        if name.startswith("Raw") and "operationAOT" + name[3:] in operations:
            operations[name] = operations["operationAOT" + name[3:]]
        elif name in THUNKS:
            operations[name] = ("void", "void", 0)
    in_tables = {n for order in orders.values() for n in order}

    print("// Generated by tools/gen_abi.py from oven-sh/WebKit. Do not edit.\n")
    print("inline constexpr std::string_view declarations[] = {")
    for text in texts:
        print(f"    {quote(text)},")
    print("};\n")
    for i, (version, arch, hardened, _, _, _, used, prefix, instance) in enumerate(layouts):
        print(f"inline constexpr uint16_t declarations_{i}[] = {{ {', '.join(map(str, used))} }};\n")
        print(f"inline constexpr Member members_{i}[] = {{")
        for base, rows in ((-PREFIX_SIZE, prefix), (0, instance)):
            for offset, size, count, path in rows:
                print(f'    {{ {base + offset}, {size}, {count}, "{path}" }},')
        print("};\n")
    print("inline constexpr EngineLayout layouts[] = {")
    for i, (version, arch, hardened, size, constants_at, constants, *_) in enumerate(layouts):
        cpu = {"x86_64": "X86_64", "arm64": "ARM64"}[arch]
        print(f"    {{ {version}, Architecture::{cpu}, {str(hardened).lower()}, {size}, {constants_at}, {constants}, declarations_{i}, members_{i} }},")
    print("};\n")
    for i, (_, names) in enumerate(lists):
        print(f"inline constexpr std::string_view constants_{i}[] = {{")
        for name in names:
            print(f'    "{name}",')
        print("};\n")
    print("inline constexpr ConstantList constant_lists[] = {")
    for i, (version, _) in enumerate(lists):
        print(f"    {{ {version}, constants_{i} }},")
    print("};\n")
    print("// Ascending by name.")
    print("inline constexpr Operation operations[] = {")
    for name, (result, parameters, preserves) in sorted(operations.items()):
        if name in in_tables:
            print(f'    {{ "{name}", "{result}", "{parameters}", {preserves} }},')
    print("};\n")
    print("inline constexpr Element section_elements[] = {")
    for name, c in re.findall(r"(\w+):((?:unsigned )?\w*)(?=\s|$)", SECTIONS):
        size = SIZES.get(c) or {"AOTInnerEntry": 8, "AOTFrame": 8, "AOTStringWord": 4, "AOTPlacedString": 4, "AOTStringHeader": 24, "AOTRegExp": 32,
                                "AOTRegExpHash": 8, "AOTStubAddress": 16, "AOTStubReturnSite": 8, "": 0}[c]
        print(f'    {{ "{name}", "{c}", {size} }},')
    print("};\n")
    print("inline constexpr Element table_elements[] = {")
    for name, (c, size) in elements.items():
        print(f'    {{ "{name}", "{c}", {size} }},')
    print("};")


if __name__ == "__main__":
    main(sys.argv[1:])

#!/usr/bin/env python3
"""Generate src/aot_tables.inc, src/aot_stubs.inc and src/aot_operations.inc from checkouts of oven-sh/WebKit.

An image refers to shared stubs, runtime operations and program tables by enum
value, so their names have to come from the engine's sources. The enums are not
covered by the image format version: they can move whenever a stub family or an
operation is added. The loader therefore validates a table against the image
before it trusts the names (see fits() in src/shared_code.cpp).

Usage:
  gen_tables.py [--stubs src/aot_stubs.inc] [--operations src/aot_operations.inc]
                <format version>=<WebKit>/Source/JavaScriptCore/aot ... > src/aot_tables.inc

Needs a C preprocessor (`cpp`, or $CPP). --stubs also needs a C++23 compiler
(GCC, or $GXX; its messages are parsed): stub_signatures.py compiles the
functions of the engine that say which registers a stub takes and evaluates them
for every stub key, about 30 s for each version. stub_descriptions.txt holds what
the sources do not say: what each family does, what its immediate is a number of,
and names of operands where its generator gives them none.

The tables in the repository are from these commits of oven-sh/WebKit:
  6  6b9bb889bd65b790a1c2b4ca0bad8f9f58797d92
  7  10a8e1c69ff0cb8ff12985b76a13a181c47772bd
  8  30fda2041ad716a800f28052693172d0655822e1
  10 0820451bc8418dc4e1c6c3e0abd991621484276a
"""
import itertools
import json
import os
import re
import shlex
import subprocess
import sys
import tempfile
from pathlib import Path

# Constants of stubs/AOTConvention.h that bound the `count` axis of a family.
# Where x86-64 and ARM64 differ this is the larger one: it only validates keys.
CONSTANTS = {
    "N": 8,
    "StubKey::maxCount": 63,
    "ClosureRequest::maxNumberOfCaptures": 4,
    "ClosureRequest::maxSlimClosureCaptures": 8,
    "maxArrayElementsInRegisters": 4,
}

STUB_ROWS = """
#define v(Name, Linkage, forms, axes, minCount, maxCount, isas, frameless, reg, binding, leaf, clobbers, effects, Body) \
    @Name;forms;axes;minCount;maxCount;binding;Linkage;Body@
#define AOT_STUB_FRONT_END(Operation, Family) %Raw##Operation%
#include "AOTStubFamilies.def"
"""


def without_comments(text: str) -> str:
    return re.sub(r"/\*.*?\*/|//[^\n]*", "", text, flags=re.S)


def evaluate(expression: str) -> int:
    for name in sorted(CONSTANTS, key=len, reverse=True):
        expression = re.sub(rf"(?<![\w:]){re.escape(name)}(?!\w)", str(CONSTANTS[name]), expression)
    if not re.fullmatch(r"[\d+\-* ]+", expression):
        sys.exit(f"unknown constant in a stub family: {expression!r}; add it to CONSTANTS")
    return eval(expression)


def read_stub_families(aot: Path):
    cpp = shlex.split(os.environ.get("CPP", "cpp"))
    text = subprocess.run(
        [*cpp, "-P", "-I", str(aot / "stubs"), "-"], input=STUB_ROWS, capture_output=True, text=True, check=True
    ).stdout
    families = []
    for row in re.findall(r"@([^@]*)@", text.replace("\n", " ")):
        name, forms, axes, least, most, binding, linkage, body = (
            " ".join(column.split()) for column in row.split(";")
        )
        families.append(
            {
                "name": name,
                "forms": [form.strip() for form in forms[1:-1].split(",") if form.strip()],
                "min": evaluate(least),
                "max": evaluate(most),
                "counted": "CountAxis" in axes,
                "noreturn": "NeverReturns" in axes,
                "operation": binding == "OperationOffset",
                "immediate": "ImmediateAxis" in axes,
                "linkage": linkage,
                "binding": binding,
                "body": body,
            }
        )
    return families, re.findall(r"%\s*(\w+)\s*%", text)


def read_macro(text: str, name: str) -> list[str]:
    body = re.search(rf"#define {name}\([^)]*\)[ \t]*\\\n((?:[^\n]*\\\n)*[^\n]*)", text)
    if not body:
        sys.exit(f"no macro {name}")
    return re.findall(r"\b(?:v|reserved)\((\w+)", body[1])


def read_runtime_entries(aot: Path, front_ends: list[str]) -> list[str]:
    operations = []
    for file in schema_files(aot):
        for names in re.findall(
            r"^runtime\s+(\w+(?:\s*,\s*\w+)*)\s*:", without_comments((aot / file).read_text()), flags=re.M
        ):
            operations += ["operationAOT" + name.strip() for name in names.split(",")]
    table = without_comments((aot / "runtime/AOTRuntimeTable.h").read_text())
    for macro in ("OPERATION_OUTSIDE_SCHEMA", "THUNK", "POINTER"):
        operations += read_macro(table, f"FOR_EACH_AOT_{macro}")
    return operations + front_ends


def read_program_tables(aot: Path) -> list[str]:
    names = []
    for file, group in (
        ("object/AOTProgramTables.h", "OBJECT"),
        ("object/AOTFunctionData.h", "FUNCTION"),
        ("runtime/AOTOperationData.h", "OPERATION"),
        ("runtime/AOTModuleData.h", "MODULE"),
    ):
        names += read_macro(without_comments((aot / file).read_text()), f"FOR_EACH_AOT_{group}_PROGRAM_TABLE")
    return names


# What the runtime operations take (ir/schema/*.def)
#
#   runtime A, B : <result> (<type> <name>, ...) ; <effects> [; leaf [preserveMost]]
#
# All but leaves take the instance in front of the parameters.

TYPES = {
    "void": "Void", "double": "Double", "EncodedJSValue": "JSValue", "JSCell*": "Cell", "uint32_t": "UInt32", "int32_t": "Int32",
    "uint64_t": "UInt64", "size_t": "UInt64", "int64_t": "Int64", "UGPRPair": "Pair",
}


def space_of(operation: str, type: str, name: str) -> str:
    """the enumerator of Space for what a parameter is a number of"""
    if type in ("EncodedJSValue", "JSCell*"):
        return "JSValue"
    if type == "uint64_t" and name == "text":
        return "PackedText"
    if type != "uint32_t":
        return "Unknown"
    if name == "index":
        return {
            "BuiltinCell": "BuiltinCell", "BigIntConstant": "BigInt", "StringConstant": "StringCell",
            "KeyConstant": "KeyCell", "NativeBinding": "NativeBinding",
        }.get(operation, "Unknown")
    if name == "errorKind":
        return "RuntimeErrorKind" if "RuntimeError" in operation else "ErrorKind"
    if name == "flags" and "RegExp" in operation:
        return "RegExpFlags"
    if name == "constant" and operation == "LinkTimeConstant":
        return "LinkTimeConstant"
    if (name == "getter" and operation == "TryReExportFields") or name.startswith("closureNumber"):
        return "Closure"
    if operation == "CharToString":
        return "Character"
    if name == "type":
        return "TypedArrayType" if operation in ("NewTypedArray", "TypedArrayOfPlainArray") else "JSType"
    # The referrer, requirer and reader of an import are modules too, but they are the one that the code is in.
    return {
        "key": "Name", "name": "Name", "firstName": "Name", "text": "String", "message": "String", "module": "Module",
        "request": "Request", "requestOffset": "Request", "regExpRecord": "RegExp",
        "staticsOffset": "StaticsOffset", "offsetOfCell": "StaticsOffset", "offsetOfStructures": "StaticsOffset",
        "cellKey": "BuiltinCellKey", "builtin": "BuiltinID", "binding": "GlobalBinding",
        "allocation": "Allocation", "type": "Type", "classIndex": "ClassLayout", "excludedRun": "PropertyRun",
        "sideAndKind": "DefinedMethod", "function": "FunctionID", "character": "Character", "codeUnit": "Character", "written": "NativeResult",
    }.get(name, "Unknown")


def schema_files(aot: Path) -> list[str]:
    cmake = (aot / "ir/AOTSchemaFiles.cmake").read_text()
    inputs = cmake.split("JavaScriptCore_AOT_SCHEMA_INPUTS", 1)[1].split(")", 1)[0]
    return re.findall(r"aot/(\S+\.def)", inputs)


def read_operations(aot: Path) -> dict:
    """name -> (result, is a leaf, never returns, parameters)"""
    result = {}
    for file in schema_files(aot):
        for line in without_comments((aot / file).read_text()).split("\n"):
            if not re.match(r"runtime\s", line):
                continue
            row = re.fullmatch(r"runtime\s+([\w\s,]+?)\s*:\s*((?:const\s+)?\w+\**)\s*\(([^)]*)\)\s*;[^;]*?(?:;\s*(leaf)(\s+preserveMost)?)?\s*", line)
            if not row:
                sys.exit(f"{file}: cannot read {line!r}")
            parameters = []
            for number, parameter in enumerate(part.strip() for part in row[3].split(",") if part.strip()):
                words = re.fullmatch(r"((?:const\s+)?\w+\s*\**)\s*(\w+)?", parameter)
                parameters.append((re.sub(r"\s*\*", "*", " ".join(words[1].split())), words[2] or f"a{number + 1}"))
            for name in re.findall(r"\w+", row[1]):
                result[name] = (row[2], bool(row[4]), parameters)
    return result


def emit_operations(file, versions: list[dict]) -> None:
    everything = {}
    for operations in versions:
        for name, operation in operations.items():
            if everything.setdefault(name, operation) != operation:
                sys.exit(f"the versions disagree about {name}; its rows need a version")
    print("// Generated by tools/gen_tables.py from oven-sh/WebKit. Do not edit.\n", file=file)
    print("// Ascending in name. A leaf does not take the instance in front of its parameters.", file=file)
    print("inline constexpr RuntimeOperation runtime_operations[] = {", file=file)
    for name, (result, is_leaf, parameters) in sorted(everything.items()):
        if len(parameters) > 6:
            sys.exit(f"{name} has {len(parameters)} parameters")
        rows = ", ".join(f'{{ "{given}", ValueType::{TYPES.get(type, "Pointer")}, Space::{space_of(name, type, given)} }}' for type, given in parameters)
        print(f'    {{ "{name}", ValueType::{TYPES.get(result, "Pointer")}, {str(is_leaf).lower()}, {len(parameters)}, {{ {{ {rows} }} }} }},', file=file)
    print("};", file=file)


# What the stubs take

X86 = "rax rcx rdx rbx rsp rbp rsi rdi r8 r9 r10 r11 r12 r13 r14 r15".split()
# Names of registers instead of names of values in the generators.
ALIASES = {"R0", "A1", "A2", "BinaryRegisters", "secondArgument", "secondArgumentIn", "thirdArgumentIn", "scratch", "operand", "operandRegister"}
KINDS = ["Nothing", "Value", "Double", "Pair", "Flags"]
AXES = ("form", "count", "register", "frame", "immediate")


def axes_of(key: int) -> dict:
    return {"form": key >> 48 & 127, "count": key >> 42 & 63, "register": (key >> 33 & 63) - 1, "frame": key >> 39 & 7, "immediate": key >> 32 & 1}


def rules(records: list[dict]):
    """the smallest set of axes that decides the signature of a family, and the signature for each of their values"""
    rows = []
    for record in records:
        axes = axes_of(int(record["key"], 16))
        token = lambda name: "key" if name and axes["register"] >= 0 and name == f"g{axes['register']}" else name
        rows.append((axes, (
            tuple(token(operand) for operand in record["operands"]), record["conv"], KINDS[record["result"]],
            token(record.get("r1")), token(record.get("r2")), token(record.get("imm")), record.get("nz", 0),
        )))
    for count in range(len(AXES) + 1):
        for names in itertools.combinations(AXES, count):
            seen = {}
            if all(seen.setdefault(tuple(axes[name] for name in names), signature) == signature for axes, signature in rows):
                return names, seen
    raise AssertionError("the whole key does not decide the signature")


def names_of_operands(aot: Path, families: list[dict]) -> dict:
    """out of the generators: `const GPRReg object = jit.operand(0);`"""
    source = "\n".join(file.read_text() for file in sorted((aot / "stubs").glob("*.cpp")))
    bodies = {}
    function = r"^(?:static |ALWAYS_INLINE |inline |template<[^\n]*>\n)*[\w:<>,\* &]+?\b(\w+)\(([^;{}]*?)\)\n\{\n(.*?)^\}"
    for match in re.finditer(function, source, re.S | re.M):
        bodies.setdefault(match[1], []).append(match[3])
    access = r"jit\.(operand|clobberOperand|immediate|fprOperand)\((\d*)\)"

    def scan(name: str, depth: int = 0, seen: set | None = None) -> dict:
        seen = set() if seen is None else seen
        found = {}
        if name in seen or depth > 3 or name not in bodies:
            return found
        seen.add(name)
        for body in bodies[name]:
            for pattern in (r"(\w+)\s*(?:=|\{)\s*(?:.*?\?\s*)?" + access, r"\.(\w+) = " + access):
                for match in re.finditer(pattern, body):
                    if match[1] not in ("jit", "return") and match[2] != "immediate" and match[3]:
                        found.setdefault(int(match[3]), match[1])
        for body in bodies[name]:
            for match in re.finditer(r"\b(\w+)(?:<[^>()]*>)?\((?:std::ref\()?jit\b", body):
                for number, given in scan(match[1], depth + 1, seen).items():
                    found.setdefault(number, given)
        return found

    return {family["name"]: scan("generate" + (family["body"] or family["name"])) for family in families}


def definitions(text: str):
    """what a file defines outside of all braces but those of namespaces: name, text"""
    text = re.sub(r"(?m)^[ \t]*#(?:[^\n]*\\\n)*[^\n]*$", "", without_comments(text))
    text = re.sub(r'"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])+\'', '""', text)
    depth = start = 0
    for place in re.finditer(r"[{};]", text):
        at = place.start()
        if place[0] == "{":
            if not depth and re.search(r"\bnamespace\b[^;(]*$", text[start:at]):
                start = at + 1
                continue
            depth += 1
        elif place[0] == "}" and depth:
            depth -= 1
            if depth or re.match(r"\s*[;,)]", text[at + 1:at + 40]):
                continue
        elif depth or place[0] == "}":
            continue
        if place[0] == "{":
            continue
        whole, start = text[start:at + 1].strip(), at + 1
        if whole.startswith("static_assert"):
            continue
        head = whole.partition("{")[0]
        name = re.search(r"\b(?:struct|class)\s+(?:\w+\s+)*?(\w+)\s*(?::|$)", head) if "(" not in head else None
        name = name or re.search(r"\b(\w+)\s*\(", head) or re.search(r"(\w+)\s*(?:\[[^]]*\]\s*)?(?:=[^;]*)?;?\s*$", head)
        if name:
            yield name[1], whole


# Files of stubs/ with what all generators use. A stub that they name can come behind any other.
COMMON = re.compile(
    r"AOTStub(Assembler|Blob|BodyConvention|Calls|Catalog|Descriptor|Entrypoints|FrontEnds|Key|LeafConvention|Policy|ArgumentThunks)")


def reached_from(start: str, uses: dict) -> set:
    reached, work = {start}, [start]
    while work:
        new = uses.get(work.pop(), set()) - reached
        reached |= new
        work += new
    return reached


def operations_of_one_body(aot: Path, families: list[dict]) -> dict:
    """runtime operations that the generator of only one stub calls, itself or through its helpers: operation -> (family,
    the other families whose code may jump to it, maybe through others; None if there are many). All definitions that a
    helper's name can mean count, so that an operation with an answer has no other caller but stubs that every image lists."""
    generator = r"\bgenerate\w+\(\w+\)"
    operations, words, own_words, keys, common = {}, {}, {}, {}, set()
    for file in sorted((aot / "stubs").iterdir()):
        if file.suffix not in (".cpp", ".h"):
            continue
        for name, text in definitions(file.read_text()):
            if re.match(r"[^{]*\bgenerate\w+\(StubAssembler& \w+\)\s*\{", text):
                name += "(jit)"
            found = {*re.findall(generator, text), *re.findall(r"\w+", re.sub(generator, "", text))}
            named = re.findall(r"\bStubFamily::(\w+)", text)
            operations.setdefault(name, set()).update(re.findall(r"\bEntry::(operationAOT\w+)", text))
            words.setdefault(name, set()).update(found)
            if COMMON.match(file.name):
                common.update(named)
            else:
                own_words.setdefault(name, set()).update(found)
                keys.setdefault(name, set()).update(named)
    uses, own_uses = (
        {name: {other for other in found if other in all and other != name} for name, found in all.items()} for all in (words, own_words)
    )
    body_of = {family["name"]: family["body"] or family["name"] for family in families}
    callers, jumpers = {}, {}
    for family in families:
        name = family["name"]
        if body_of[name] != name:
            continue
        start = f"generate{name}(jit)"
        if start not in words:
            sys.exit(f"no function {start}")
        if family["linkage"] not in ("EnteredByRuntime", "FrontEnd"):
            for operation in set().union(*(operations[one] for one in reached_from(start, uses))):
                callers.setdefault(operation, []).append(name)
        for other in set().union(*(keys[one] for one in reached_from(start, own_uses))):
            jumpers.setdefault(body_of.get(other, other), set()).add(name)
    result = {}
    for operation, found in callers.items():
        if len(found) == 1:
            behind = reached_from(found[0], jumpers)
            is_common = any(body_of[other] in behind for other in common if other in body_of)
            result[operation] = found[0], None if is_common or len(behind) > 17 else sorted(behind - {found[0]})
    return result


def read_descriptions() -> dict:
    result = {}
    for line in (Path(__file__).resolve().parent / "stub_descriptions.txt").read_text().splitlines():
        if line and line[0] != "#":
            name, operands, immediate, text = line.split(";", 3)
            result[name] = (operands.split(",") if operands != "-" else [], "None" if immediate == "-" else immediate, text)
    return result


def register_number(token: str | None) -> str:
    """general registers from 0, vector registers from 32"""
    if not token:
        return "no"
    if token == "key":
        return "key"
    return token[1:] if token[0] == "g" else str(32 + int(token[1:]))


def emit_stubs(file, version: str, aot: Path, families: list[dict]) -> None:
    quote = lambda text: json.dumps(text, ensure_ascii=False)
    with tempfile.TemporaryDirectory() as directory:
        out = Path(directory) / "signatures.json"
        here = Path(__file__).resolve().parent
        subprocess.run([sys.executable, str(here / "stub_signatures.py"), str(aot), str(out), os.environ.get("GXX", "g++")], check=True, stdout=sys.stderr)
        records = json.loads(out.read_text())
    numbers = {family["name"]: number for number, family in enumerate(families)}
    signatures = {}
    widths = [0] * len(families)
    for isa in ("x86_64", "arm64"):
        by_family = {}
        for record in records[isa]:
            by_family.setdefault((int(record["key"], 16) >> 55) - 1, []).append(record)
        signatures[isa] = {number: rules(own) for number, own in by_family.items()}
        for number, (_, found) in signatures[isa].items():
            widths[number] = max(widths[number], *(len(signature[0]) for signature in found.values()))
    descriptions = read_descriptions()
    names = names_of_operands(aot, families)
    print(f"inline constexpr StubDetails stub_details_v{version}[] = {{", file=file)
    for number, family in enumerate(families):
        given, immediate, text = descriptions.get(family["name"], ([], "None", ""))
        operands = []
        for index in range(widths[number]):
            wanted = given[index] if index < len(given) else "-"
            found = names[family["name"]].get(index)
            if found in ALIASES or wanted.startswith("!"):
                found = None
            wanted = wanted.removeprefix("!")
            operands.append(found or (wanted if wanted not in ("-", "") else f"operand{index}"))
        print(f'    {{ {quote(text)}, {quote(",".join(operands))}, ImmediateKind::{immediate}, Linkage::{family["linkage"]}, '
              f'{str(family["binding"] == "Every").lower()}, {numbers[family["body"]] if family["body"] else number} }}, // {family["name"]}', file=file)
    print("};\n", file=file)
    for isa in ("x86_64", "arm64"):
        print(f"inline constexpr StubSignature stub_signatures_v{version}_{isa}[] = {{", file=file)
        for number, (axes, found) in sorted(signatures[isa].items()):
            mask = sum(1 << AXES.index(axis) for axis in axes)
            for values, (operands, convention, result, first, second, immediate, nonzero) in found.items():
                full = [0] * len(AXES)
                for axis, value in zip(axes, values):
                    full[AXES.index(axis)] = value
                print(f'    {{ {number}, {mask}, {{ {", ".join(map(str, full))} }}, {len(operands)}, {{ {", ".join(map(register_number, operands))} }}, '
                      f'{register_number(immediate)}, StubResult::{result}, {{ {register_number(first)}, {register_number(second)} }}, '
                      f'{str(bool(nonzero)).lower()}, {str(bool(convention)).lower()} }},', file=file)
        print("};\n", file=file)


def emit_operations_of_stubs(file, version: str, aot: Path, families: list[dict], entries: list[str]) -> None:
    numbers = {family["name"]: number for number, family in enumerate(families)}
    found = operations_of_one_body(aot, families)
    jumpers = []
    print("// Entry of the runtime table; the only stub that calls it; the stubs that may jump to that one, in the next array.", file=file)
    print(f"inline constexpr OperationOfStub operations_of_stubs_v{version}[] = {{", file=file)
    for entry, operation in enumerate(entries):
        if operation in found:
            family, others = found[operation]
            place = f"{len(jumpers)}, {len(others)}" if others is not None else "0, OperationOfStub::any"
            jumpers += others or []
            print(f"    {{ {entry}, {numbers[family]}, {place} }}, // {operation.removeprefix('operationAOT')}, {family}", file=file)
    print("};\n", file=file)
    print(f"inline constexpr uint16_t stubs_that_jump_v{version}[] = {{", file=file)
    for start in range(0, len(jumpers), 24):
        print("    " + " ".join(f"{numbers[name]}," for name in jumpers[start:start + 24]), file=file)
    print("};\n", file=file)


def emit_strings(name: str, strings: list[str]) -> None:
    if not name.startswith("forms") and len(set(strings)) != len(strings):
        sys.exit(f"{name} has the same enumerator twice")
    print(f"inline constexpr std::string_view {name}[] = {{")
    for string in strings:
        print(f'    "{string}",')
    print("};\n")


def main(arguments: list[str]) -> None:
    options = {}
    while arguments and arguments[0] in ("--stubs", "--operations"):
        options[arguments[0]] = arguments[1]
        arguments = arguments[2:]
    if not arguments or not all(re.fullmatch(r"\d+=.+", argument) for argument in arguments):
        sys.exit(__doc__)
    print("// Generated by tools/gen_tables.py from oven-sh/WebKit. Do not edit.\n")
    versions = {}
    for argument in arguments:
        version, _, root = argument.partition("=")
        aot = Path(root)
        families, front_ends = read_stub_families(aot)
        entries = read_runtime_entries(aot, front_ends)
        versions[version] = (aot, families, entries)
        emit_strings(f"forms_v{version}", [form for family in families for form in family["forms"]])
        print(f"inline constexpr StubFamily families_v{version}[] = {{")
        first = 0
        for family in families:
            flags = [
                f"StubFamily::{flag}"
                for flag, key in (
                    ("counted", "counted"),
                    ("noreturn", "noreturn"),
                    ("takes_immediate", "immediate"),
                    ("immediate_is_operation", "operation"),
                )
                if family[key]
            ]
            count = len(family["forms"])
            print(
                f'    {{"{family["name"]}", {first}, {count}, {family["min"]}, {family["max"]}, {" | ".join(flags) or 0}}},'
            )
            first += count
        print("};\n")
        emit_strings(f"entries_v{version}", entries)
        emit_strings(f"program_tables_v{version}", read_program_tables(aot))
    print("inline constexpr EngineTables engine_tables[] = {")
    rows = [(int(v), v) for v in versions]
    if "8" in versions and "9" not in versions:
        rows.append((9, "8"))
    for number, v in sorted(rows):
        if number == 9 and v == "8":
            print("    // Format 9 keeps the tables of format 8.")
        print(f"    {{{number}, families_v{v}, forms_v{v}, entries_v{v}, program_tables_v{v}}},")
    print("};")
    if "--stubs" in options:
        with open(options["--stubs"], "w") as file:
            print("// Generated by tools/gen_tables.py from oven-sh/WebKit. Do not edit.\n", file=file)
            for version, (aot, families, entries) in versions.items():
                emit_stubs(file, version, aot, families)
                emit_operations_of_stubs(file, version, aot, families, entries)
            print("inline constexpr EngineStubs engine_stubs[] = {", file=file)
            rows = [(int(v), v) for v in versions]
            if "8" in versions and "9" not in versions:
                rows.append((9, "8"))
            for number, version in sorted(rows):
                print(f"    {{ {number}, stub_details_v{version}, stub_signatures_v{version}_x86_64, stub_signatures_v{version}_arm64, operations_of_stubs_v{version}, stubs_that_jump_v{version} }},", file=file)
            print("};", file=file)
    if "--operations" in options:
        with open(options["--operations"], "w") as file:
            emit_operations(file, [read_operations(aot) for aot, _, _ in versions.values()])


if __name__ == "__main__":
    main(sys.argv[1:])

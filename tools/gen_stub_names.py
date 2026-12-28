#!/usr/bin/env python3
"""Generate src/aot_stub_names.inc: the code of the stubs, by which images show the stubs that they do not list.

Images state keys for a part of the shared stubs only. The others are recognised by their code, a hash of it without
the distances (SharedCodeReader::for_each_fingerprint() in src/shared_reader.cpp, fingerprint() below), and by their order,
which is that of the keys. The code of a stub changes with the build of the engine, which Header::identity tells.

Usage: gen_stub_names.py <aot sources of format 8> <src/aot_stub_names.inc> <image>=<map> ... > new.inc

Needs the Python package capstone. The maps are what the compiler writes along with an image if BUN_JSC_aotMapFilePath
names a file; they say for each stub which one it is. For ARM64 add --target=bun-linux-arm64 to the build. An image has
only the stubs that its program needs, so a build of the engine takes the maps of a few large and different programs.
The table in the repository comes from 24 builds for x86-64 and ARM64, among them of programs that import prettier, zod,
hono, the language servers of pyright and VS Code, the TypeScript compiler and the AWS SDK for S3, and of a generated
one that calls the methods of the built-in classes in all ways that make a difference for the compiler.

The rows of builds that none of the images is from are taken over from the present file. Those for format 6 cannot be
made again: there was no map, they come from a comparison of one image with the sources.
"""
import collections
import functools
import itertools
import re
import struct
import sys
from pathlib import Path

import capstone

import gen_tables

FRAMES = ["", "Frameless", "StubFrame", "KeepsNoFPRs"]
X86_REGISTERS = "rax rcx rdx rbx rsp rbp rsi rdi r8 r9 r10 r11 r12 r13 r14 r15".split()
# The immediate of these is the number of an identifier, which is another one in each program, and in the code.
WITH_NUMBERS_OF_NAMES = ("CallMethodOfBuiltinClass", "CallMethodOfProvenBuiltinClass", "CallMethodOfTable",
                         "CallMethodOfProvenTable")

decoder = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
decoder.detail = True


class Engine:
    def __init__(self, sources: Path):
        self.families, front_ends = gen_tables.read_stub_families(sources)
        self.number = {family["name"]: index for index, family in enumerate(self.families)}
        self.entry = {name: index for index, name in enumerate(gen_tables.read_runtime_entries(sources, front_ends))}

    def key(self, name: str) -> int:
        """the key for a name such as Family.Form.n2.StubFrame(rax)#24 (appendStubToSymbolName() of the engine)"""
        name, _, operation = name.partition(" to ")
        name, _, immediate = name.partition("#")
        name, _, register = name.partition("(")
        parts = name.split(".")
        number = self.number[parts.pop(0)]
        family = self.families[number]
        key = number + 1 << 55
        if family["forms"]:
            key |= family["forms"].index(parts.pop(0)) << 48
        if family["counted"]:
            key |= int(parts.pop(0)[1:]) << 42
        if parts:
            key |= FRAMES.index(parts.pop(0)) << 39
        if parts:
            sys.exit(f"no stub has the name {name}")
        if register:
            register = register.rstrip(")")
            key |= (X86_REGISTERS.index(register) if register in X86_REGISTERS else int(register.lstrip("xfp") or 29)) + 1 << 33
        if operation or immediate:
            key |= 1 << 32 | (8 * self.entry[operation] if operation else int(immediate))
        return key

    def order(self, key: int) -> tuple:
        """the place of a stub among all others (stubs/AOTStubBlob.cpp). Entries of one body have the same."""
        family = self.families[(key >> 55) - 1]
        body = self.number.get(family["body"], (key >> 55) - 1)
        return family["binding"] == "Every" and key >> 32 & 1, key & (1 << 55) - 1 | body + 1 << 55


class OrderOfEntries:
    """which of the entries of one body comes first"""

    def __init__(self):
        self.pairs = collections.Counter()

    def add(self, engine: Engine, keys: list[int]) -> None:
        for _, entries in itertools.groupby(keys, engine.order):
            self.pairs.update(itertools.combinations(entries, 2))

    def compare(self, a: int, b: int) -> int:
        return self.pairs[b, a] - self.pairs[a, b] or a - b


def x86_instructions(code: bytes) -> list | None:
    """for each instruction: the bytes without distances, those without numbers as well, and what it does"""
    result = []
    at = 0
    while at < len(code):
        instruction = next(decoder.disasm(code[at:at + 16], at), None)
        if not instruction:
            return None
        # The opcodes behind the prefixes of vector instructions are others.
        opcode = (0, 0) if code[at] in (0xC4, 0xC5, 0x62) else instruction.opcode
        raw = bytearray(code[at:at + instruction.size])
        ends = opcode[0] in (0xE9, 0xEB, 0xC3, 0xC2, 0xF4) or bytes(opcode[:2]) == b"\x0f\x0b" or instruction.mnemonic == "jmp"
        if opcode[0] in (0xE9, 0xEB):
            raw = b"\xe9"
        elif opcode[0] == 0xE8:
            raw = b"\xe8"
        elif 0x70 <= opcode[0] <= 0x7F:
            raw = bytes([0x0F, opcode[0] + 0x10])
        elif opcode[0] == 0x0F and 0x80 <= opcode[1] <= 0x8F:
            raw = bytes(opcode[:2])
        elif instruction.modrm & 0xC7 == 5 and instruction.disp_offset:
            raw[instruction.disp_offset:instruction.disp_offset + 4] = bytes(4)
        loose = raw
        compares = opcode[0] == 0x81 and instruction.modrm >> 3 == 0b11111
        if len(raw) >= 5 and (0xB8 <= opcode[0] <= 0xBF and not instruction.rex & 8 or compares):
            loose = raw[:-4] + bytes(4)
        is_move = instruction.mnemonic == "mov" and instruction.size == 3 and instruction.modrm >> 6 == 3
        result.append((bytes(raw), bytes(loose), ends, is_move, opcode[0] == 0xF4))
        at += instruction.size
    return result


def arm64_instructions(code: bytes) -> list:
    result = []
    for (word,) in struct.iter_unpack("<I", code[: len(code) // 4 * 4]):
        ends = word & 0xFC000000 == 0x14000000 or word & 0xFE1FFC1F in (0xD61F0000, 0xD65F0000) or word < 0x10000
        is_padding = word < 0x10000 or word == 0xD503201F  # udf, nop
        is_move = word & 0xFFE0FFE0 == 0xAA0003E0
        loose = word & 0xFFE0001F if word & 0x1F800000 == 0x12800000 else None
        if word & 0x7C000000 == 0x14000000:  # b, bl
            word &= 0xFC000000
        elif word & 0xFF000010 == 0x54000000 or word & 0x7E000000 == 0x34000000 or word & 0x3B000000 == 0x18000000:
            word &= 0xFF00001F  # b.cond, cbz, ldr of a literal
        elif word & 0x7E000000 == 0x36000000:  # tbz
            word &= 0xFFF8001F
        elif word & 0x1F000000 == 0x10000000:  # adr, adrp
            word &= 0x9F00001F
        result.append((struct.pack("<I", word), struct.pack("<I", word if loose is None else loose), ends, is_move, is_padding))
    return result


def fingerprint(instructions: list, without_numbers: bool = False) -> int:
    """FNV-1a, first of each instruction, then of those"""
    result = 0xCBF29CE484222325
    for one in instructions:
        value = 0xCBF29CE484222325
        for byte in one[1 if without_numbers else 0]:
            value = (value ^ byte) * 0x100000001B3 & (1 << 64) - 1
        result = (result ^ value) * 0x100000001B3 & (1 << 64) - 1
    return result


def without_rest(instructions: list) -> list:
    """without padding, and without the moves that are other entries of the next stub"""
    end = len(instructions)
    while end and instructions[end - 1][4]:
        end -= 1
    moves = 0
    while end - moves and instructions[end - moves - 1][3] and moves < 2:
        moves += 1
    if moves and end - moves and instructions[end - moves - 1][2]:
        end -= moves
        while end and instructions[end - 1][4]:
            end -= 1
    return instructions[:end]


class Image:
    def __init__(self, path: str):
        self.bytes = Path(path).read_bytes()
        self.format = struct.unpack_from("<I", self.bytes, 72)[0]
        self.architecture = {0: "ARM64", 1: "X86_64"}[self.bytes[90]]
        self.identity = self.bytes[16:32]
        self.code = struct.unpack_from("<Q", self.bytes, 40)[0]
        self.shared_size = struct.unpack_from("<I", self.bytes, 352)[0]
        self.is_x86 = self.architecture == "X86_64"

    def instructions(self, start: int, end: int) -> list:
        code = self.bytes[self.code + start:self.code + end]
        instructions = x86_instructions(code) if self.is_x86 else arm64_instructions(code)
        if instructions is None:
            sys.exit(f"cannot decode the stub at {start:#x}")
        return without_rest(instructions)


def rows_of_map(image: Image, path: str, engine: Engine):
    places = {}
    for line in open(path, errors="replace"):
        if line.startswith("T\t"):
            _, offset, name = line.rstrip("\n").split("\t")
            places.setdefault(int(offset), name)
    starts = sorted(places)
    for start, end in zip(starts, starts[1:] + [image.shared_size]):
        name = places[start]
        if name.endswith(" with arguments"):
            break
        key = engine.key(name)
        family = name.split(".")[0].split("#")[0]
        if "#" in name and family == "BuiltinCell":
            continue
        certainty = "Exact"
        if "#" in name and family in WITH_NUMBERS_OF_NAMES:
            certainty = "AllButImmediate"
            key &= ~0xFFFFFFFF
            name = name.partition("#")[0]
        if instructions := image.instructions(start, end):
            yield key, len(instructions), fingerprint(instructions), fingerprint(instructions, True), certainty, name


def merged(rows: list) -> list:
    """Key, length, code, whether that is the one without numbers, certainty and name, each once. Some stubs hold numbers
    of the program in their code: those of names, and how many names there are. They differ in nothing else."""
    codes = collections.defaultdict(set)
    for key, length, code, code_without_numbers, certainty, _ in rows:
        codes[key, length, code_without_numbers].add(code)
    result = {}
    for key, length, code, code_without_numbers, certainty, name in rows:
        is_loose = certainty == "AllButImmediate" or len(codes[key, length, code_without_numbers]) > 1 and code_without_numbers
        row = key, length, code_without_numbers if is_loose else code, bool(is_loose), certainty, name
        result.setdefault(row[:4], row)
    return list(result.values())


def tables_in(path: str) -> dict:
    """the lines of a table by format, architecture and identity"""
    text = Path(path).read_text()
    lines = {symbol: rows for symbol, rows in re.findall(r"constexpr CodeOfStub (\w+)\[\] = \{\n(.*?)\};\n", text, re.S)}
    builds = re.findall(r"\{ (\d+), Architecture::(\w+), \{ (.*?) \}, (\w+) \}", text)
    return {(int(format), architecture, bytes(int(byte, 16) for byte in identity.split(", "))): lines[symbol]
            for format, architecture, identity, symbol in builds}


def lines_of(rows: list, order: OrderOfEntries, engine: Engine) -> str:
    result = ""
    rows = sorted(merged(rows), key=lambda row: (engine.order(row[0]), functools.cmp_to_key(order.compare)(row[0]), row[1:3]))
    for key, length, code, is_loose, certainty, name in rows:
        certainty = "" if certainty == "Exact" else f", Certainty::{certainty}"
        result += f"    {{ 0x{code:016x}, 0x{key:016x}, {length}, {'true' if is_loose else 'false'}{certainty} }}, // {name}\n"
    return result


def main(sources: str, present: str, inputs: list[str]) -> None:
    engine = Engine(Path(sources))
    tables = tables_in(present)
    builds = {}
    for argument in inputs:
        path, _, names = argument.partition("=")
        image = Image(path)
        rows, order = builds.setdefault((image.format, image.architecture, image.identity), ([], OrderOfEntries()))
        rows_of_image = list(rows_of_map(image, names, engine))
        rows += rows_of_image
        order.add(engine, [row[0] for row in rows_of_image])
    tables |= {build: lines_of(rows, order, engine) for build, (rows, order) in builds.items()}

    print("// Generated by tools/gen_stub_names.py. Do not edit.\n")
    print("// The hash of the code, the key, the number of instructions and whether the hash leaves out numbers, in the order")
    print("// of the stubs in the code. A key has several rows if its code depends on what is next to it.")
    symbols = {}
    for (format, architecture, identity), lines in tables.items():
        symbol = f"stubs_v{format}_{architecture.lower()}"
        if symbol in symbols.values():  # another build with the same format
            symbol += f"_{identity[:4].hex()}"
        symbols[format, architecture, identity] = symbol
        print(f"inline constexpr CodeOfStub {symbol}[] = {{\n{lines}}};\n")
    print("inline constexpr CodeOfStubs codes_of_stubs[] = {")
    for (format, architecture, identity), symbol in symbols.items():
        identity = ", ".join(f"0x{byte:02x}" for byte in identity)
        print(f"    {{ {format}, Architecture::{architecture}, {{ {identity} }}, {symbol} }},")
    print("};")


if __name__ == "__main__":
    if len(sys.argv) < 4 or not all("=" in argument for argument in sys.argv[3:]):
        sys.exit(__doc__)
    main(sys.argv[1], sys.argv[2], sys.argv[3:])

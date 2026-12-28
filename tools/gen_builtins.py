#!/usr/bin/env python3
"""Generate src/aot_builtins.inc, the names of the engine's built-in functions and objects.

An image refers to them by number (BuiltinID), and neither the image nor a file
of the engine's sources lists the numbers: they are made when the engine is
built. Its executable has the table as constant data, though, which this finds
by its structure, without symbols (builtins/AOTBuiltinTable.h). The numbers
belong to one build of the engine, so the loader checks a list against what an
image says about them before it uses it (see src/builtins.cpp).

Usage:
  gen_builtins.py <format version>=<executable> ... > src/aot_builtins.inc

An executable is a `bun`, or a program that `bun build --compile` made, for any
processor. Several of one version must have the same list, as the builds of one
release for different processors do.

The lists in the repository are from these:
  6  a program from a build of WebKit 6b9bb889bd65b790a1c2b4ca0bad8f9f58797d92
  8  bun 1.5.0+9749a871a for Linux, x86-64 and ARM64
"""
import mmap
import struct
import sys

KINDS = "Namespace Constructor Function Prototype Method Accessor DataProperty Constant NativeBinding".split()
RECORD = struct.Struct("<6BHQ9H5B")  # struct Builtin and a byte of padding
SIZE_OF_RECORD = 40
NONE = 0xFFFF


def places(file: mmap.mmap, text: bytes):
    at = file.find(text)
    while at >= 0:
        yield at
        at = file.find(text, at + 1)


def word(file: mmap.mmap, at: int) -> int:
    return struct.unpack_from("<I", file, at)[0]


def texts_in_front_of(file: mmap.mmap, characters: int):
    """The texts of a storage whose characters start here: u32 count, u32 starts[count + 1], characters with zeros."""
    size = word(file, characters - 4)
    if not 0 < size < 1 << 22:
        return None
    count = 0
    start = size
    while start:
        count += 1
        next_start = word(file, characters - 4 - 4 * count)
        if next_start >= start:
            return None
        start = next_start
    if word(file, characters - 8 - 4 * count) != count:
        return None
    texts = file[characters : characters + size].split(b"\0")
    return [text.decode("latin1") for text in texts[:-1]] if len(texts) == count + 1 else None


def storage_with(file: mmap.mmap, limit: int, *wanted: str):
    """The text storage that has all these texts, and fewer than `limit`."""
    for at in places(file, b"\0" + wanted[0].encode() + b"\0"):
        for characters in range(at + 1 & ~3, max(at - (1 << 20), 1 << 12), -4):
            texts = texts_in_front_of(file, characters)
            if texts and len(texts) < limit and set(wanted) <= set(texts):
                return texts
            if texts:
                break
    sys.exit(f"no texts with {wanted[0]}")


def records(file: mmap.mmap, names: list[str]):
    """The array of Builtin. Record 0 is the global object, and each of its members says so."""
    start = struct.pack("<2H", NONE, names.index("globalThis"))
    for at in places(file, start):
        base = at - 16
        if base % 8 or file[base]:
            continue
        rows = []
        while True:
            row = RECORD.unpack_from(file, base + SIZE_OF_RECORD * len(rows))
            if row[0] >= len(KINDS) or row[9] >= len(names) or max(row[17:]) > 1:
                break
            rows.append(row)
        # What follows the array can look like a row; no holder has it as a member.
        end = max((row[13] + row[14] for row in rows if row[13] != NONE), default=0)
        if 100 < end <= len(rows):
            return rows[:end]
    sys.exit("no table of built-ins")


def build_id(file: mmap.mmap) -> str:
    """The identity in the header of an image is the start of the GNU build ID of the engine."""
    at = file.find(struct.pack("<3I4s", 4, 20, 3, b"GNU\0"), 0, 1 << 20)
    return file[at + 16 : at + 32].hex() if at >= 0 else ""


def groups_of(path: str):
    """[(number of the holder, its members)], where the members have the numbers behind those of the group before."""
    with open(path, "rb") as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as file:
        names = storage_with(file, 1 << 16, "globalThis", "prototype", "hasOwnProperty")
        symbols = storage_with(file, 64, "asyncIterator", "unscopables", "toStringTag")
        registered = storage_with(file, 64, "nodejs.util.promisify.custom", "nodejs.util.inspect.custom")
        # One row of numbers for all three, in this order (AOTBuiltinTable.cpp).
        texts = names + [f"[Symbol.{text}]" for text in symbols] + [f'[Symbol.for("{text}")]' for text in registered]
        rows = records(file, texts)
        identity = build_id(file)

    def member(row):
        text = texts[row[9]]
        if " " in text:
            sys.exit(f"{text!r} has a space in it")
        return f"{row[0]}{text}"

    first = next(number for number, row in enumerate(rows) if row[8] != NONE)
    groups = [(NONE, [member(row) for row in rows[:first]])]
    for holder, row in enumerate(rows):
        if row[13] == NONE or not row[14]:
            continue
        members = rows[row[13] : row[13] + row[14]]
        if row[13] != first or any(other[8] != holder for other in members):
            sys.exit(f"the members of built-in {holder} are not where they should be")
        groups.append((holder, [member(other) for other in members]))
        first += len(members)
    if first != len(rows):
        sys.exit("a built-in belongs to nothing")
    return groups, identity


def quoted(members: list[str], indent: str) -> str:
    lines = [""]
    for text in members:
        text = text.replace("\\", "\\\\").replace('"', '\\"')
        if len(lines[-1]) + len(text) > 110:
            lines.append("")
        lines[-1] += text + " "
    lines[-1] = lines[-1][:-1]
    return f"\n{indent}".join(f'"{line}"' for line in lines)


def main():
    lists = {}
    for argument in sys.argv[1:]:
        version, _, path = argument.partition("=")
        groups, identity = groups_of(path)
        known = lists.setdefault(int(version), (groups, []))
        if known[0] != groups:
            sys.exit(f"{path} has another list than the executable in front of it")
        known[1].append(identity)
    if not lists:
        sys.exit(__doc__)

    numbers = {}  # of the texts, which versions share
    for groups, _ in lists.values():
        for _, members in groups:
            numbers.setdefault(" ".join(members), len(numbers))

    print("// Generated by tools/gen_builtins.py. Do not edit.")
    print("// Members of one holder: for each its kind and its name, in the order of their numbers.")
    print("static constexpr std::string_view builtin_members[] = {")
    for text in numbers:
        print(f"    {quoted(text.split(' '), '    ')},")
    print("};")
    for version, (groups, _) in sorted(lists.items()):
        print(f"\n// {sum(len(members) for _, members in groups)} built-ins: {{ number of the holder, row above }}")
        print(f"static constexpr BuiltinGroup builtin_groups_v{version}[] = {{")
        line = "   "
        for holder, members in groups:
            item = f" {{ {holder}, {numbers[' '.join(members)]} }},"
            if len(line) + len(item) > 120:
                print(line)
                line = "   "
            line += item
        print(line)
        print("};")
    print("\nstatic constexpr BuiltinList builtin_lists[] = {")
    for version, (groups, identities) in sorted(lists.items()):
        print(f'    {{ {version}, "{" ".join(identities)}", builtin_groups_v{version} }},')
    print("};")


if __name__ == "__main__":
    main()

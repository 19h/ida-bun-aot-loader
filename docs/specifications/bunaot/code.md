[← BUNAOT01](README.md) · [Header](header.md) · [Stubs](machine/stubs.md) · [Regular expressions](regexps.md)

# Code regions

The code follows the metadata at `codeOffset`. Its first `executableSize` bytes
are mapped executable. The rest is read-only data. The [header](header.md#fixed-part)
has the boundary of each part as a code offset.

| Part | Start | End |
| --- | --- | --- |
| Shared stubs and thunks | 0 | First function |
| JavaScript functions | First function | `functionsEnd` |
| WebAssembly | `webAssemblyCode` | |
| Native calls for `bun:ffi` | `ffiCode` | |
| Regular expressions | `regExpCodeOffset` | `executableSize` |
| Constants | `constants` | |
| FFI directory | Behind the constants | End of the image |

The loader makes one IDA segment for each part and for each section, and extends it
to the next one so that padding is loaded as well.

## Padding and traps

| Bytes | x86-64 | ARM64 |
| --- | --- | --- |
| Padding | `f4` (`hlt`) | `brk` |
| Behind a call that never returns | `d6`, not an instruction in 64-bit mode | `udf` |
| Trap | `0f 0b` (`ud2`) | `brk` |

An ARM64 word below `0x10000` behind a call is usually not `udf`. It is an
[inline number](machine/literals.md#number-behind-the-call).

## Copies of shared code

`SharedCodeCopies` lists the code offset of each copy of the stubs. The first is 0.
Further copies stand between functions, so that the short direct calls of ARM64 reach
one. A copy has `sharedCodeSize` bytes and identical content. The loader names the stubs
of a copy `NAME__copyN`.

## Constants

The constants have no directory. The compiler sorts them by alignment, size and
content, and merges equal ones. The loader finds them from the instructions that use
them, and a constant extends to the next used address. The reader is
[`constants.cpp`](../../../src/constants.cpp).

| Order | Content | Recognized by |
| ---: | --- | --- |
| 1 | [`shapeSetBits`](program-tables/objects.md#layout-sets) | Its size in the program tables |
| 2 | Vectors, doubles, boxed values, text pieces | The instruction that loads the value |
| 2 | [String switches](#string-switches) | Their structure |
| 3 | Jump tables | Entries that lead into the function that uses them |

An entry of a jump table is an `i32`. The target is the start of the table plus the
entry.

### String switches

A `switch` over strings compares the text with one table.

| Part | Content |
| --- | --- |
| `u8` | Number of cases, 1 to 255 |
| `u8` | Number of buckets minus one |
| `u16[buckets]` | Distance of each bucket from the start of the table, 0 if empty |
| `u8` | Case of the empty string, or the number of cases |
| Buckets | Entries `{u8 length, u8 case, u8 characters[length]}`, ended by length 0 |

There is one bucket for up to four cases, otherwise half of the number of cases
rounded up to a power of two. The hash is

```text
((first character << 2) ^ last character) + length
```

`aot_dump` shows a table as `switch 0: "walrus", 1: "heron"`, and IDA has the text at
each comparison with a case number, as in `case "walrus"`.

## Native calls

The FFI directory is at `round_up(end of the constants, 4)` and ends the image. Its code
offsets count from `ffiCode`, not from the start of the code.

| Offset | Field |
| ---: | --- |
| 0 | Code that calls a native function |
| 4 | Context of the callbacks |
| 8 | Size of the context |
| 12 | Number of callback entries |
| 16 | `u32` for each entry |

Each callback entry loads its number and jumps to common code.

## WebAssembly

An image can contain modules that were compiled ahead of time. The
`WebAssemblyDirectory` section starts with `{modules, declined, catchRunway,
faultWithoutFrame}`. Its code offsets count from `webAssemblyCode`.

| Record | Bytes | Content |
| --- | ---: | --- |
| Module | 80 | Below |
| Declined module | 24 | SHA-1 of the source, size. The image has no code for it |
| Function | 20 | Entry, size, first handler, number of handlers, saved registers, uses vectors |
| Handler | 24 | Type, start, end, depth, exception or target, code |

| Module offset | Field |
| ---: | --- |
| 0 | `u8[20]` SHA-1 of the source |
| 20 | Size of the source |
| 24 | Number of functions |
| 28 | Number of imported functions |
| 32 | Section offsets of two lists of functions |
| 40 | Handlers |
| 44 | Import stubs |
| 48 | Import stubs for JavaScript functions |
| 52 | Saved registers |
| 56 | Number of entries for calls from JavaScript |
| 60 | These entries, `{u32 type, u32 code}` |
| 64 | Uses vectors |
| 68 | Ranges without a frame |
| 72 | Number of these ranges |
| 76 | Unused |

The two lists hold two variants of the same functions and can be identical. The loader
names those of the second one `_trapping`.

The loader decodes the directory, functions, imports and entries. Handlers, saved
registers and frameless ranges are typed only. No image with WebAssembly was available
to test this part.

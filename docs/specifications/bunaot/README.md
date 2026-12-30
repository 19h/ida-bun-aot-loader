[← Documentation home](../../../README.md) · [Reading a database](../../analysis/README.md) · [Sources](sources.md)

# BUNAOT01 image format

`bun build --compile --aot` puts one position-dependent or position-independent
image into the executable. It holds machine code for JavaScript functions, shared
stubs and regular expressions, and the metadata that JavaScriptCore needs to
run, unwind and describe them.

This specification covers image formats 6 to 10 as this loader reads them. The
engine's source is the authority for what a field means to the engine;
[Sources](sources.md) names the commits.

## Chapters

- [Container](container.md): the payload in ELF, PE, Mach-O and universal files
- [Header](header.md): fields, sections, flags and the checks that reject an image
- [Strings and property keys](strings.md): `StringID`, records, coded texts, constants
- [Functions](functions.md): number spaces, start addresses, kinds, closure words
- [Program tables](program-tables/README.md): the directory for each format version
  - [Objects and classes](program-tables/objects.md) · [Function tables](program-tables/functions.md)
  - [Statics and operation data](program-tables/statics-and-operations.md) · [Modules](program-tables/modules.md)
- [Runtime metadata](runtime-metadata/README.md): prefix codes and which table answers which question
  - [Side tables](runtime-metadata/side-tables.md) · [Fault sites](runtime-metadata/fault-sites.md) · [Source positions](runtime-metadata/positions.md)
  - [Frames and coroutines](runtime-metadata/frames-and-coroutines.md) · [Dispatch tables](runtime-metadata/dispatch.md)
- [Code regions](code.md): layout of the code, constants, FFI and WebAssembly
- [Regular expressions](regexps.md): records, matchers and shared routines
- [Machine model](machine/README.md): registers, boxed values and cell references
  - [Instance](machine/instance.md) · [Stubs](machine/stubs.md) · [Literals in code](machine/literals.md)
- [Sources and open questions](sources.md)

## Conventions

All integers are little-endian. `u24` is three bytes. `none` is a field with
all bits set. Struct layouts have no implicit padding.

An offset is meaningful only with its origin.

| Term | Origin |
| --- | --- |
| Image offset | The first byte of the magic |
| Section offset | The start of the named section |
| Table offset | The start of section `ProgramTables`, for every offset stored in it |
| Code offset | `codeOffset` in the header, the first byte of the code |
| Unit offset | The first instruction of a function unit |
| Displacement | The [instance register](machine/README.md#registers), signed |

IDA shows addresses. The records of [`aot_dump`](../../reference/aot-dump.md#output)
use image and code offsets.

Each layout carries one of three states.

| State | Meaning |
| --- | --- |
| **Decoded** | The loader interprets the fields and shows them in the database |
| **Bounds-checked** | The loader reads the record only to validate or skip it |
| **Typed only** | The loader applies a C type from the engine's headers and reads nothing |

A typed-only layout is a transcription. No value of it has been compared with
the behavior of code.

## Terms

| Term | Meaning |
| --- | --- |
| Unit | One compiled body in the code region. A JavaScript function can have several |
| Source function | A function of the program, numbered in source order |
| Closure function | What a closure object points at. Several can share a source function |
| Shape | The number of an object layout, stored negated in the object header |
| Statics | Module variables, class guards and caches, below the instance |
| Site | A place that can throw or appear in a stack trace |
| Stub | Shared code that a [key](machine/stubs.md#keys) identifies |
| Thunk | Shared code that sets registers and enters a stub |

## Format versions

Format 7 has two revisions with the same version number. The loader tells them
apart by the [size of the table directory](program-tables/README.md#the-two-revisions-of-format-7).

| Property | 6 | 7, early | 7, late | 8 | 9 | 10 |
| --- | --- | --- | --- | --- | --- | --- |
| Header `address` | Link address | Link address | Link address | Link address | Link address | Unused |
| Tables in the directory | 103 | 103 | 102 | 103 | 103 | 102 |
| `staticsLayout` | 45 | 45 | — | — | — | — |
| `identifiersOfEngineNames` | — | — | — | 54 | 54 | — |
| Index of `modules` | 66 | 66 | 65 | 66 | 66 | 65 |
| `LayoutData` | 32 bytes | 32 bytes | 28 bytes | 28 bytes | 28 bytes | 28 bytes |
| [String header](strings.md#string-headers), absolute image | 24 bytes | 24 bytes | 24 bytes | 24 bytes | 24 bytes, reordered | — |
| String header, position-independent image | 8 bytes | 8 bytes | 8 bytes | 8 bytes | 8 bytes | 8 bytes |
| [Cell in a data word](program-tables/statics-and-operations.md#data-words) | 3-bit tag | 3-bit tag | 3-bit tag | 3-bit tag | 4-bit tag | 4-bit tag |
| Kinds of [request](program-tables/statics-and-operations.md#requests) | 8 | 8 | 8 | 10 | 10 | 10 |
| Header field `fingerprintOfLayouts` | — | Present | — | — | — | — |

Format 9 has no engine tables of its own here. The loader uses those of format 8,
which its images fit. [Sources](sources.md#coverage) states which versions were
tested with images from an unmodified engine.

The gates are in [`aot_image.cpp`](../../../src/aot_image.cpp) and
[`aot_image.hpp`](../../../src/aot_image.hpp).

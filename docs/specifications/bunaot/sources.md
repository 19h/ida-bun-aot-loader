[← BUNAOT01](README.md) · [Verification](../../verification.md) · [Engine tables](../../development/engine-tables.md)

# Sources and open questions

The format has no public specification. This one is derived from the engine's source, from
the loader's source, and from images of released and preview builds.

## Engine source

All paths are in [oven-sh/WebKit](https://github.com/oven-sh/WebKit) below
`Source/JavaScriptCore/aot`.

| Format | Commit |
| --- | --- |
| 6 | [`6b9bb889bd65b790a1c2b4ca0bad8f9f58797d92`](https://github.com/oven-sh/WebKit/tree/6b9bb889bd65b790a1c2b4ca0bad8f9f58797d92/Source/JavaScriptCore/aot) |
| 7, early | [`57ca0aca91b8eff5bda32284ac723d3b6c154d7e`](https://github.com/oven-sh/WebKit/tree/57ca0aca91b8eff5bda32284ac723d3b6c154d7e/Source/JavaScriptCore/aot) |
| 7, late | [`10a8e1c69ff0cb8ff12985b76a13a181c47772bd`](https://github.com/oven-sh/WebKit/tree/10a8e1c69ff0cb8ff12985b76a13a181c47772bd/Source/JavaScriptCore/aot) |
| 8 | [`30fda2041ad716a800f28052693172d0655822e1`](https://github.com/oven-sh/WebKit/tree/30fda2041ad716a800f28052693172d0655822e1/Source/JavaScriptCore/aot) |
| 10 | [`0820451bc8418dc4e1c6c3e0abd991621484276a`](https://github.com/oven-sh/WebKit/tree/0820451bc8418dc4e1c6c3e0abd991621484276a/Source/JavaScriptCore/aot) |

| Subject | File |
| --- | --- |
| Header and sections | `image/AOTImageFormat.h` |
| Strings and identifiers | `image/AOTImageText.h` |
| Program tables | `object/AOTProgramTables.h`, `object/AOTFunctionData.h` |
| Object layouts | `object/AOTLayoutData.h`, `object/AOTSlotRepresentation.h` |
| Modules | `runtime/AOTModuleData.h` |
| Closure words | `object/AOTClosureWord.h` |
| Literals and requests | `runtime/AOTOperationData.h` |
| Instance | `runtime/AOTInstance.h`, `runtime/AOTInstanceLayout.h` |
| Stub keys and families | `stubs/AOTStubKey.h`, `stubs/AOTStubFamilies.def` |
| Prefix codes | `image/AOTPrefixCode.h` |
| Side tables, fault sites | `image/AOTSideTableCodes.h`, `image/AOTSideTables.cpp`, `image/AOTFaultTable.cpp` |
| Regular expressions | `runtime/AOTRegExpRecord.h` |
| WebAssembly directory | `image/AOTWasmInterface.h` |
| Payload of the executable | `StandaloneModuleGraph.rs` in [oven-sh/bun](https://github.com/oven-sh/bun) |

## Coverage

| Data for names | 6 | 7 | 8 | 9 | 10 |
| --- | --- | --- | --- | --- | --- |
| Program tables, stub families, operations | Own | Own | Own | From 8 | Own |
| Instance layouts | Own | Own | Own | From 8 | Own |
| [Stub fingerprints](machine/stubs.md#stubs-without-a-key), x86-64 | Own | None | Own | From 8 | From 8 |
| Stub fingerprints, ARM64 | None | None | Own | From 8 | From 8 |
| Built-in functions | Own | From 8 | Own | From 8 | From 8 |

"From 8" is subject to the same tests as a table of the right version.

| Format | Images that were read |
| --- | --- |
| 6 | Claude Code 2.1.358 for Linux x86-64, Linux ARM64 and macOS ARM64 |
| 7 | Converted from format 8 by [`tests/formats.py`](../../../tests/formats.py). None from an engine |
| 8 | Bun 1.5.0 for Linux x86-64 and ARM64 |
| 9 | None. The differences to format 8 are read from source only |
| 10 | A preview build of Bun, and converted images |

[Verification](../../verification.md) has the dates and commits.

## Checking a claim

1. Find the field in the engine source at the commit of the format.
2. Find the reader in the loader. Each page links it.
3. Extract an image with [`aot_dump --extract`](../../reference/aot-dump.md#extracting-an-image) and
   compare the bytes.

Agreement of the first two shows that the loader reads what the engine declares. Only the third
shows that an image has it.

## Open questions

- The meaning of side-table flag 64.
- How the loader could learn the page size of an ARM64 image from the image itself.
- Whether the layouts of WebAssembly records agree with an image that has such a module.
- The content of the 33 typed-only program tables, whose C types were never compared with the
  behavior of code.

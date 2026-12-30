[← BUNAOT01](README.md) · [Container](container.md) · [Code regions](code.md) · [Program tables](program-tables/README.md)

# Header

The header starts the image. It has a fixed part of 388 bytes, a bit set whose
length depends on the engine build, and a fixed tail. The loader reads it in
[`Image::read_header`](../../../src/aot_image.cpp).

## Fixed part

| Offset | Type | Field | Notes |
| ---: | --- | --- | --- |
| 0 | `u64` | `magic` | `0x3130544f414e5542`, the bytes `BUNAOT01` |
| 8 | `u64` | `stamp` | Shown, not checked |
| 16 | `u8[16]` | `identity` | Shown, not checked |
| 32 | `u64` | `size` | Of the whole image |
| 40 | `u64` | `codeOffset` | Image offset. Everything in front is metadata |
| 48 | `u64` | `codeSize` | Includes the constants |
| 56 | `u64` | `address` | [Link address](#address), unused in format 10 |
| 64 | `u64` | `executableSize` | The part of the code that is mapped executable |
| 72 | `u32` | `formatVersion` | 6 to 10 |
| 76 | `u32` | `sizeOfCodeOfStart` | |
| 80 | `u64` | `targetFeatures` | CPU features the code assumes |
| 88 | `u8` | `validates` | |
| 89 | `u8` | `omitsFunctionSource` | |
| 90 | `u8` | `architecture` | 0 ARM64, 1 x86-64 |
| 91 | `u8` | `referenceWidth` | 0 narrow, 1 wide. See [cell references](machine/README.md#cell-references) |
| 92 | `u8` | `admittedCode` | |
| 93 | `u8` | `imageForm` | 0 absolute, 1 position independent. Unused in format 10 |
| 94 | `u8` | `verifiesFastPathAnswers` | |
| 95 | `u8` | Reserved | |
| 96 | `f64` | `sizeClassProgression` | Heap parameter |
| 104 | `u32` | `markedBlockCageShift` | Heap parameter |
| 108 | `u32` | Reserved | |
| 112 | `{u32, u32}[28]` | `sections` | [Image offset and size](#sections) |
| 336 | `u32` | `functionCount` | Units in the code |
| 340 | `u32` | `maxRegExpOutputSize` | |
| 344 | `u32` | `functionsEnd` | Code offset behind the last unit |
| 348 | `u32` | `codeGranuleShift` | |
| 352 | `u32` | `sharedCodeSize` | Bytes of one copy of the shared code |
| 356 | `{u32, u32}` | `webAssemblyCode` | Code offset and size |
| 364 | `{u32, u32}` | `ffiCode` | Code offset and size |
| 372 | `u32` | `regExpCodeOffset` | Code offset |
| 376 | `{u32, u32}` | `constants` | Code offset and size |
| 384 | `u32` | `flags` | [Image flags](#flags) |
| 388 | `u32[n]` | `entriesUsed` | A bit for each entry of the [runtime table](machine/stubs.md#runtime-table) that the code uses |

## Tail

The tail starts at `388 + 4n`.

| Offset | Type | Field |
| ---: | --- | --- |
| 0 | `u32[20]` | `singleReturnSites`, not read |
| 80 | `u32` | `numberOfStubsFoundByKey`, rows of `StubAddresses` |
| 84 | `u32` | `lastShape` |
| 88 | `u32` | `endOfClosureNumbers` |
| 92 | `u32` | `endOfIdentifiers` |
| 96 | `u32` | `endOfStringHeaders` |
| 100 | `u32` | `numberOfStringWords` |
| 104 | `u32` | `numberOfCodedTexts` |
| 108 | `u32` | `numberOfPlacedConstants` |
| 112 | `u64` | `fingerprintOfLayouts`, early format 7 only, not read |

### Length of `entriesUsed`

The header does not store `n`. It follows from the number of entries in the
runtime table of the engine build. The loader tries `n = 1 … 128` and keeps the
last value for which the tail agrees with the section directory.

```text
end                         = 388 + 4n + 112,  round_up(end, 8) <= offset of Functions
endOfStringHeaders * row   == size of StringHeaders       row = 24 or 8
endOfIdentifiers           <= endOfStringHeaders
endOfIdentifiers           <= size of Identifiers
numberOfStringWords * 4    <= size of Strings
numberOfPlacedConstants * 8 <= size of StringConstants
numberOfStubsFoundByKey * 16 <= size of StubAddresses
```

The loader does not check that only one `n` fits.

## Sections

The numbers are the indices in `sections`. Ranges ascend, do not overlap and end
at or before `codeOffset`. A size of zero means that the image has no such section.

| # | Section | Element | Described in |
| ---: | --- | --- | --- |
| 0 | `Functions` | Coded | [Function numbers](functions.md#functions-section) |
| 1 | `FunctionStarts` | Coded | [Start addresses](functions.md#start-addresses) |
| 2 | `CodeGranules` | `u32` | Not read |
| 3 | `InnerEntries` | `{u32 codeOffset, u32 function}` | [Inner entries](runtime-metadata/dispatch.md#inner-entries) |
| 4 | `Frames` | 8 bytes | [Frames](runtime-metadata/frames-and-coroutines.md#frames) |
| 5 | `FrameMaps` | `u32` | [Frame maps](runtime-metadata/frames-and-coroutines.md#frame-maps) |
| 6 | `ClosureWords` | `u64` | [Closure words](functions.md#closure-words) |
| 7 | `Positions` | Coded | [Source positions](runtime-metadata/positions.md) |
| 8 | `FaultSites` | Coded | [Fault sites](runtime-metadata/fault-sites.md) |
| 9 | `SideTables` | Coded | [Side tables](runtime-metadata/side-tables.md) |
| 10 | `SharedCodeCopies` | `u32` | [Copies of shared code](code.md#copies-of-shared-code) |
| 11 | `Strings` | `u32`, then coded | [String words](strings.md#string-words) |
| 12 | `LongStrings` | `u32` | [Long strings](strings.md#long-strings) |
| 13 | `Text` | Latin-1 and UTF-16 | [Text](strings.md#text) |
| 14 | `Identifiers` | `u8`, then rows | [Property keys](strings.md#property-keys) |
| 15 | `StringConstants` | `u32` | [String constants](strings.md#string-constants) |
| 16 | `NamesOfSites` | `u16` | [Names of sites](runtime-metadata/dispatch.md#names-of-sites) |
| 17 | `StringHeaders` | 24 or 8 bytes | [String headers](strings.md#string-headers) |
| 18 | `RegExps` | 32 bytes | [Regular expressions](regexps.md#records) |
| 19 | `RegExpHashes` | `{u32 hash, u32 record}` | [Regular expressions](regexps.md#hashes) |
| 20 | `RegExpDetails` | Varies | [Details](regexps.md#details) |
| 21 | `WebAssemblyDirectory` | Varies | [WebAssembly](code.md#webassembly) |
| 22 | `ProgramTables` | Directory | [Program tables](program-tables/README.md) |
| 23 | `StubAddresses` | 16 bytes | [Stub addresses](machine/stubs.md#stub-addresses) |
| 24 | `StubReturnSites` | 8 bytes | [Return sites](runtime-metadata/dispatch.md#stub-return-sites) |
| 25 | `MethodTable` | `u32` | [Method table](runtime-metadata/dispatch.md#method-table) |
| 26 | `SlotHandlers` | `u32[22][28]` | [Slot handlers](runtime-metadata/dispatch.md#slot-handlers) |
| 27 | `InlinedStrings` | `u32`, then coded | [Inlined strings](strings.md#inlined-strings) |

## Flags

| Bit | Name | Bit | Name |
| ---: | --- | ---: | --- |
| 0 | `IsObfuscated` | 8 | `RunsEntryPointsAgain` |
| 1 | `AdmitsUnknownJavaScript` | 9 | `LetsGlobalObjectGo` |
| 2 | `LoadsModulesByName` | 10 | `SetsMainModulePath` |
| 3 | `AllowsLibrarySource` | 11 | `HasReloadableModules` |
| 4 | `ShowsWaysBetweenModuleObjects` | 12 | `RefusesOriginalsBesideMocks` |
| 5 | `LoadsCodeOutsideImage` | 13 | `RecordsOrder` |
| 6 | `IsBuiltWithLibrary` | 14 | `TakesNamesFromTables` |
| 7 | `ShowsEntriesOfRequireCache` | | |

Only `IsObfuscated` changes how the loader reads an image. It selects the
[form of `Positions`](runtime-metadata/positions.md#obfuscated-images). The
others appear in the comments of the database.

## Address

Absolute images contain pointers to themselves and must be mapped at `address`.
Format 10 has no address. Its images are always position independent, and the
loader treats the field at offset 56 as unused.

The loader rebases an image in IDA by rewriting the only absolute values that
it knows in the metadata: `address` itself and the character pointers of
24-byte [string headers](strings.md#string-headers).

## Rejected images

Any of these stops the load. The message is the text that IDA and `aot_dump`
print.

| Condition | Message |
| --- | --- |
| Wrong magic | `no BUNAOT01 magic` |
| Version below 6 or above 10 | `image format version N is not supported (only 6 to 10)` |
| `architecture > 1` | `unknown architecture N` |
| `size` exceeds the bytes that are there | `the image has N bytes but the file only M` |
| Code outside `size` | `the code lies outside the image` |
| `codeOffset` or `codeSize` above 32 bits | `the metadata or the code is larger than 4 GB` |
| `executableSize > codeSize` | `the executable part is larger than the code` |
| `address + size` overflows, before format 10 | `the image wraps around the address space` |
| Section overlaps, is out of order or reaches into the code | `section NAME is out of place` |
| `functionsEnd`, `sharedCodeSize`, `regExpCodeOffset` or a code range is out of bounds | `a part of the code is out of place` |
| No `n` fits | `the end of the header does not agree with the sections` |
| Format 10: size of `Identifiers` does not fit `endOfIdentifiers` | `the section Identifiers does not fit N identifiers` |

Damage behind the header is not fatal. The affected table is left out and the
loader [warns](../../reference/messages.md). Neither alignment nor `stamp` or
`identity` is checked.

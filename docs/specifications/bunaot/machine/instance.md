[← Machine model](README.md) · [Stubs](stubs.md) · [`AOTInstance` in IDA](../../../analysis/types.md#instance)

# Instance

The instance register points into the middle of a reserved area. Members of the engine
start at offset 0. The tables of the program are above and below, and code reaches all of
them with one displacement. The implementation is
[`instance.cpp`](../../../../src/instance.cpp).

## Parts

The sizes depend on five words in the [fixed part of the program tables](../program-tables/README.md#fixed-part)
and on the page size.

| Symbol | 16 KB pages | 64 KB pages |
| --- | ---: | ---: |
| `page` | 16 KB | 64 KB |
| `edge` | 0 | 16 KB |
| `shift = page − 16 KB` | 0 | 48 KB |
| `below` | 1 MB | 1 MB + 48 KB |

| Displacement | Part | Element |
| --- | --- | ---: |
| `−(below + reserved)` | [Statics](../program-tables/statics-and-operations.md#statics) | |
| In front of the statics | Cards, a byte for each 256 bytes of statics | 1 |
| `−below` | Loop poll page on x86-64 | |
| `−672 KB` | `prototypeChainFilters` | 32 |
| `−656 KB` | `missesOfPlaces` | |
| `−592 KB` | `siteAnswers` | 16 |
| `−80 KB` | `keyedValuePlaces` | 16 |
| `−64 KB` | `restOfPlacesForStores` | 16 |
| `−56 KB` | `acceptedKindsOfValues` | 8 |
| `−54 KB` | `headersOfPrototypeSlots` | 8 |
| `−48 KB` | `copiesWithoutFrame` | |
| `−0x100` | [Prefix](#members) | |
| `0` | [Members](#members) | |
| `128 KB + shift` | Built-in cells | 8 |
| `256 KB + shift` | Built-in values | 8 |
| `384 KB + shift` | String cells | 4 |
| Behind the string cells, aligned to 8 | Global bindings | 24 |
| Next page | [Method table](../runtime-metadata/dispatch.md#method-table) | 4 |
| Next page | Site caches | 16 |
| Next page | Indices of site answers | 2 |

`reserved` is the size of the statics, rounded up to 64 KB. "Next page" is the next
offset that is `edge` behind a multiple of `page`. On ARM64 the loop poll page is above the
instance unless the build is hardened.

`stringCells` is the part that matters most when reading code by hand. It starts at
`0x60000` with 16 KB pages and at `0x6c000` with 64 KB pages.

### Page size

The engine uses 64 KB pages for ARM64 on Linux and 16 KB pages elsewhere
(`runtime/AOTInstanceLayout.h`). The image does not state the size. The loader uses
64 KB for every ARM64 image, which is
[wrong for macOS and Windows](../../../analysis/README.md#known-limits).

## Members

The members near zero are the same in all supported formats.

| Offset | Member | Offset | Member |
| ---: | --- | ---: | --- |
| `−0x28` | `notUndefinedOrNullMask` | `0x50` | `closureCells` |
| `−0x20` | `arrayAllocator` | `0x58` | `singleCharacterStrings` |
| `−0x18` | `builtinCells` | `0x60` | `numberTag` |
| `−0x10` | `structureIDBase` | `0x68` | `notCellMask` |
| `−0x08` | `emptyString` | `0x70` | `globalObject` |
| `0x00` | `runtimeTable` | `0x78` | `cellCageBase` |
| `0x08` | `shapeSets` | `0x80` | `barrierHeaderThreshold` |
| `0x10` | `vm` | `0x88` | `typeStrings[8]` |
| `0x18` | `stackMirror` | `0xc8` | `propertyCaches` |
| `0x38` | `barrierThreshold` | `0xf8` | `hashedSlots` |
| `0x40` | `slimClosureHeaders[2]` | | |

Later members move between formats.

| Member | 6, 7 | 8, 9 | 10 |
| --- | ---: | ---: | ---: |
| `image.code` | `0x1868` | `0x1868` | `0x1878` |
| `image.tables` | `0x1870` | `0x1870` | `0x1880` |
| `image.programIdentifiers` | `0x1878` | `0x1878` | — |
| `image.stringRecords` | `0x1878` | `0x1878` | `0x1888` |
| `image.identifierSlots` | — | — | `0x1948` |
| `image.stringWords` | `0x1888` | `0x1888` | `0x1898` |
| `image.stringConstants` | `0x1890` | `0x1890` | `0x18a0` |
| `image.text` | `0x18a8` | `0x18a8` | `0x18b8` |
| `image.statics` | `0x1930` | `0x1930` | `0x1940` |
| `realm.linkTimeConstants` | `0x1d50` | `0x1d60` | `0x1da8` |
| `runtime.exceptions.thrownValue` | `0x2330` | `0x2340` | `0x2398` |
| `functionTables.closureWords` | `0x2438` | `0x2448` | `0x24a0` |
| `builtinBindings.directFunctions` | `0x32b0` | `0x32c0` | `0x3318` |

`image.programIdentifiers` and `image.stringRecords` are the same pointer. The first name
applies to absolute images, the second to position-independent ones.
`members_of_instance` in [`instance.cpp`](../../../../src/instance.cpp) has the full list that
the analysis uses.

## Identifying the layout

The number of link-time constants differs between builds with the same format version, and
members behind them shift. The loader has 16 layouts: formats 6, 7, 8 and 10 for both
processors, normal and hardened. It accepts one if every access of the shared code hits a
member of the right size, and takes the number of constants from the place of `pollIsDue`.
Format 9 uses the layouts of format 8.

Without a match, the members have no names and the loader
[warns](../../../reference/messages.md#engine-tables). The implementation is
[`engine_instance.cpp`](../../../../src/engine_instance.cpp).

## Hardened builds

A hardened build moves `runtimeTable` from 0 to `0x4000`. It also has the rows of boxed calls
outside the members: 256 rows of 64 bytes at `−32 KB` on x86-64, and at `+32 KB` on ARM64. A
normal ARM64 build has them at `−32 KB`.

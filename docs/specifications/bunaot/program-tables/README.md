[← BUNAOT01](../README.md) · [Functions](../functions.md) · [Strings](../strings.md)

# Program tables

Section `ProgramTables` is a header, a directory and the tables themselves. The
tables describe the program: object layouts, functions, variables, modules. The
parser is `Image::read_tables` in [`aot_image.cpp`](../../../../src/aot_image.cpp).

- [Objects and classes](objects.md)
- [Function tables](functions.md)
- [Statics and operation data](statics-and-operations.md)
- [Modules](modules.md)

## Fixed part

| Offset | Type | Field |
| ---: | --- | --- |
| 0 | `u32` | `magic`, `0x44505943` |
| 4 | `u32` | `flags` |
| 8 | `u32` | `sizeOfStatics` in bytes |
| 12 | `u32` | `numberOfStringCells` |
| 16 | `u32` | `numberOfGlobalBindings` |
| 20 | `u32` | `numberOfSiteCaches` |
| 24 | `u32` | `sizeOfMethodTable` in bytes |
| 28 | `u32` | `numberOfShapes` |
| 32 | `u32` | `firstEnvironmentShape` |
| 36 | `u32` | `numberOfLayoutIndices` |
| 40 | `u32` | `numberOfFieldTableRows` |
| 44 | `u32` | `numberOfFieldTableColumns` |
| 48 | `u32` | `numberOfClosureCells` |
| 52 | `u32` | `shiftOfTypeNumbers` |
| 56 | `u32` | `closureFunctions.first` |
| 60 | `u32` | `closureFunctions.end` |
| 64 | `u32` | `closureFunctions.omittedWordCount` |
| 68 | `{u32, u32}[]` | Directory |

The five words from offset 8 size the parts of the
[instance](../machine/instance.md#parts).

## Directory

An entry is a table offset and a number of **elements**, not bytes. The element
size is not stored. An offset counts from the start of the section and can lead
behind it: `shapeSetBits` lies in the constants of the code. The loader limits a
count to the bytes that remain in the image and checks every access to an element.

The first columns are the index of the table for each version. A linked name in
the last column is **decoded**. For the 34 others the loader applies the C type
of a row and reads nothing.

| 6, early 7 | Late 7, 10 | 8, 9 | Table | Bytes | Description |
| ---: | ---: | ---: | --- | ---: | --- |
| 0 | 0 | 0 | `types` | 4 | [Types](objects.md#types) |
| 1 | 1 | 1 | `typeSites` | 16 | Typed only |
| 2 | 2 | 2 | `layouts` | 4 | [Layouts](objects.md#layouts) |
| 3 | 3 | 3 | `classes` | 4 | [Classes](objects.md#classes) |
| 4 | 4 | 4 | `layoutSets` | 16 | [Layout sets](objects.md#layout-sets) |
| 5 | 5 | 5 | `allocationRows` | 6 | [Allocations](objects.md#allocations) |
| 6 | 6 | 6 | `allocationForms` | 10 | [Allocations](objects.md#allocations) |
| 7 | 7 | 7 | `constructedAllocations` | 6 | [Allocations](objects.md#allocations) |
| 8 | 8 | 8 | `shapeSetBits` | 8 | [Layout sets](objects.md#layout-sets) |
| 9 | 9 | 9 | `propertyRuns` | 4 | [Property runs](objects.md#property-runs) |
| 10 | 10 | 10 | `fieldTable` | 4 | [Field table](objects.md#field-table) |
| 11 | 11 | 11 | `fieldRecordIndices` | 2 | [Field table](objects.md#field-table) |
| 12 | 12 | 12 | `classMemberRows` | 4 | Typed only |
| 13 | 13 | 13 | `classAccessors` | 8 | Typed only |
| 14 | 14 | 14 | `methodTableDependents` | 12 | [Class guards](objects.md#class-guards) |
| 15 | 15 | 15 | `classGuardCounts` | 8 | [Class guards](objects.md#class-guards) |
| 16 | 16 | 16 | `namesOfClassGuards` | 4 | [Class guards](objects.md#class-guards) |
| 17 | 17 | 17 | `classesBelowWithGuardsOfNames` | 8 | [Class guards](objects.md#class-guards) |
| 18 | 18 | 18 | `assignedMembers` | 28 | [Class guards](objects.md#class-guards) |
| 19 | 19 | 19 | `closurePropertyNames` | 8 | [Function references](functions.md#function-references) |
| 20 | 20 | 20 | `addedPrototypeNames` | 8 | [Class guards](objects.md#class-guards) |
| 21 | 21 | 21 | `fieldGetters` | 12 | [Inlining hints](functions.md#inlining-hints) |
| 22 | 22 | 22 | `returnedCaptures` | 8 | [Inlining hints](functions.md#inlining-hints) |
| 23 | 23 | 23 | `keyedLookups` | 8 | [Inlining hints](functions.md#inlining-hints) |
| 24 | 24 | 24 | `parsedRecordNames` | 4 | [Parsed records](objects.md#parsed-records) |
| 25 | 25 | 25 | `parsedRecordStarts` | 4 | [Parsed records](objects.md#parsed-records) |
| 26 | 26 | 26 | `parsedRecordShapes` | 3 | [Parsed records](objects.md#parsed-records) |
| 27 | 27 | 27 | `functionNames` | 3 | [Names](functions.md#names) |
| 28 | 28 | 28 | `functionNameGroups` | 4 | [Names](functions.md#names) |
| 29 | 29 | 29 | `functionRecordNumbers` | 1 | [Records](../functions.md#records) |
| 30 | 30 | 30 | `functionRecords` | 4 | [Records](../functions.md#records) |
| 31 | 31 | 31 | `unsharedFunctionRecords` | 8 | [Records](../functions.md#records) |
| 32 | 32 | 32 | `sourceFunctions` | 4 | [Source functions](../functions.md#source-functions) |
| 33 | 33 | 33 | `implementedBuiltins` | 8 | [Function references](functions.md#function-references) |
| 34 | 34 | 34 | `closureFactNumbers` | 2 | [Closure facts](../functions.md#closure-facts) |
| 35 | 35 | 35 | `closureFacts` | 4 | [Closure facts](../functions.md#closure-facts) |
| 36 | 36 | 36 | `functionsWithLargeCounts` | 7 | [Closure facts](../functions.md#closure-facts) |
| 37 | 37 | 37 | `closureCells` | 4 | [Cells and names](statics-and-operations.md#cells-and-names) |
| 38 | 38 | 38 | `namedCaptures` | 1 | [Names](functions.md#names) |
| 39 | 39 | 39 | `functionSources` | 16 | [Source texts](functions.md#source-texts) |
| 40 | 40 | 40 | `quotedSourceGroups` | 16 | [Quoted sources](../runtime-metadata/positions.md#quoted-sources) |
| 41 | 41 | 41 | `quotedSourceRows` | 1 | [Quoted sources](../runtime-metadata/positions.md#quoted-sources) |
| 42 | 42 | 42 | `quotedSourceText` | 1 | [Quoted sources](../runtime-metadata/positions.md#quoted-sources) |
| 43 | 43 | 43 | `constructors` | 8 | [Function references](functions.md#function-references) |
| 44 | 44 | 44 | `constructEntrypoints` | 8 | [Function references](functions.md#function-references) |
| 45 | — | — | `staticsLayout` | 4 | Typed only |
| 46 | 45 | 45 | `staticsRuns` | 16 | [Statics](statics-and-operations.md#statics) |
| 47 | 46 | 46 | `staticsRoots` | 8 | Typed only |
| 48 | 47 | 47 | `staticsNarrowRoots` | 8 | Typed only |
| 49 | 48 | 48 | `staticsClearedEachCollection` | 8 | [Statics](statics-and-operations.md#statics) |
| 50 | 49 | 49 | `variablesWithViewMirror` | 8 | [Statics](statics-and-operations.md#statics) |
| 51 | 50 | 50 | `functionVariables` | 8 | [Function references](functions.md#function-references) |
| 52 | 51 | 51 | `namedVariables` | 1 | [Named variables](modules.md#named-variables) |
| 53 | 52 | 52 | `identifiersByHash` | 4 | [Identifier hash table](../strings.md#identifier-hash-table) |
| 54 | 53 | 53 | `identifiersOfEngineSymbols` | 4 | [Cells and names](statics-and-operations.md#cells-and-names) |
| — | — | 54 | `identifiersOfEngineNames` | 4 | [Cells and names](statics-and-operations.md#cells-and-names) |
| 55 | 54 | 55 | `keyCellIdentifiers` | 4 | [Cells and names](statics-and-operations.md#cells-and-names) |
| 56 | 55 | 56 | `bigIntConstants` | 4 | [Cells and names](statics-and-operations.md#cells-and-names) |
| 57 | 56 | 57 | `data` | 8 | [Data words](statics-and-operations.md#data-words) |
| 58 | 57 | 58 | `requests` | 4 | [Requests](statics-and-operations.md#requests) |
| 59 | 58 | 59 | `builtinCells` | 4 | [Cells and names](statics-and-operations.md#cells-and-names) |
| 60 | 59 | 60 | `eagerBuiltinCells` | 4 | Typed only |
| 61 | 60 | 61 | `constantAndUnlockedBuiltinMembers` | 4 | Typed only |
| 62 | 61 | 62 | `namesTakenForAbsent` | 4 | [Cells and names](statics-and-operations.md#cells-and-names) |
| 63 | 62 | 63 | `lockedAbsentNames` | 8 | [Cells and names](statics-and-operations.md#cells-and-names) |
| 64 | 63 | 64 | `globalBindings` | 4 | [Cells and names](statics-and-operations.md#cells-and-names) |
| 65 | 64 | 65 | `entryPoints` | 4 | [Entry points and start steps](modules.md#entry-points-and-start-steps) |
| 66 | 65 | 66 | `modules` | 40 | [Modules](modules.md#modules) |
| 67 | 66 | 67 | `moduleDirectories` | 6 | [Paths](modules.md#paths) |
| 68 | 67 | 68 | `moduleDisplayPaths` | 6 | [Paths](modules.md#paths) |
| 69 | 68 | 69 | `moduleRequests` | 3 | [Requests](modules.md#requests) |
| 70 | 69 | 70 | `linkRequests` | 2 | Typed only |
| 71 | 70 | 71 | `evaluationRequests` | 2 | Typed only |
| 72 | 71 | 72 | `groupsLoadedWithGroups` | 2 | Typed only |
| 73 | 72 | 73 | `entryPointLinkPlan` | 4 | Typed only |
| 74 | 73 | 74 | `moduleExports` | 8 | [Exports](modules.md#exports) |
| 75 | 74 | 75 | `indirectExports` | 8 | [Exports](modules.md#exports) |
| 76 | 75 | 76 | `syntheticExports` | 8 | [Exports](modules.md#exports) |
| 77 | 76 | 77 | `requiredNames` | 8 | Typed only |
| 78 | 77 | 78 | `exportStatements` | 12 | Typed only |
| 79 | 78 | 79 | `ambiguousExports` | 8 | Typed only |
| 80 | 79 | 80 | `sourceStamps` | 12 | Typed only |
| 81 | 80 | 81 | `moduleFailures` | 12 | Typed only |
| 82 | 81 | 82 | `namesOfStatements` | 8 | Typed only |
| 83 | 82 | 83 | `starsAsWritten` | 12 | Typed only |
| 84 | 83 | 84 | `writersOfExports` | 12 | Typed only |
| 85 | 84 | 85 | `modulesByPath` | 2 | Typed only |
| 86 | 85 | 86 | `modulesByHashOfPath` | 4 | Typed only |
| 87 | 86 | 87 | `firstModulesByHashOfPath` | 2 | Typed only |
| 88 | 87 | 88 | `directoriesOfModulesByPath` | 4 | Typed only |
| 89 | 88 | 89 | `modulesOfUncompiledCode` | 8 | Typed only |
| 90 | 89 | 90 | `modulesRejectingUncompiledCode` | 4 | Typed only |
| 91 | 90 | 91 | `modulesWithReadOnlyBuiltins` | 4 | Typed only |
| 92 | 91 | 92 | `importedModuleAliases` | 4 | Typed only |
| 93 | 92 | 93 | `modulesThatDependOnMoreThanSource` | 4 | Typed only |
| 94 | 93 | 94 | `asyncFunctionsWithoutAwait` | 4 | [Names](functions.md#names) |
| 95 | 94 | 95 | `functionsImportingOwnOriginal` | 4 | Typed only |
| 96 | 95 | 96 | `requestedOriginals` | 8 | Typed only |
| 97 | 96 | 97 | `importsOfHeldFiles` | 8 | Typed only |
| 98 | 97 | 98 | `compiledRuntimeModules` | 8 | Typed only |
| 99 | 98 | 99 | `stateOfLibraryModules` | 12 | Typed only |
| 100 | 99 | 100 | `compiledRuntimeFunctions` | 12 | [Function references](functions.md#function-references) |
| 101 | 100 | 101 | `moduleStarts` | 4 | [Entry points and start steps](modules.md#entry-points-and-start-steps) |
| 102 | 101 | 102 | `moduleStartSteps` | 4 | [Entry points and start steps](modules.md#entry-points-and-start-steps) |

`namedCaptures` and `namedVariables` have one-byte elements because they are
[packed streams](../runtime-metadata/README.md#packed-streams).

`identifiersByHash` is an exception to the rule about checks. In format 10 a
malformed one rejects all program tables, as the
[engine does](../strings.md#identifier-hash-table).

## Number tables

Two encodings recur in tables of `u32`. Both have two words for each 32 entries.

### Sparse numbers

The words are a bit set and a base. An entry whose bit is clear is 0. With `r` as
the number of set bits below it, the value is `base + r`, or word
`(base & 0x7fffffff) + r` of the table if bit 31 of the base is set.
`closureCells` and `parsedRecordNames` have this form.

### Ascending numbers

The words are a base and a place. With `e` as the index in the group:

| Place | Value |
| --- | --- |
| Bit 31 set | Word `(place & 0x7fffffff) + e` of the table |
| Bit 31 clear, `e = 0` | `base` |
| Bit 31 clear, `e > 0` | `base + d − (e − 1)`, where `d` is the distance from bit `place` of the table to the `e`-th set bit |

The bits of one group span at most 512 bits. `sourceFunctions` and
`parsedRecordStarts` have this form.

## The two revisions of format 7

Early builds of format 7 have the directory of format 6, later ones omit
`staticsLayout`. The version number is the same.

The loader assumes 102 entries, which end at section offset 884. In a late
image the next four bytes are padding and zero. In an early one they are the
offset of `moduleStartSteps`, which is never zero. If the word at 884 is not
zero, the range there must start at or behind offset 892, be aligned to four
and fit into the section. Otherwise the program tables are rejected.

The revision also decides the size of
[`LayoutData`](objects.md#layouts).

## When the tables cannot be read

The loader continues with `cannot read the program tables: …`. Functions keep
their addresses and lose their names, modules, objects and literals. The
[messages](../../../reference/messages.md#image) describe the other effects.

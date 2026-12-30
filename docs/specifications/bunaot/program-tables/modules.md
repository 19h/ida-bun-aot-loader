[← Program tables](README.md) · [Statics](statics-and-operations.md#statics) · [Functions](../functions.md)

# Modules

The module tables keep the paths, imports, exports and variables of the program.
The loader derives most names from them. The reader is
[`modules.cpp`](../../../../src/modules.cpp).

## Modules

A row of `modules` is 40 bytes. The last row only ends the lists of the row in
front of it.

| Offset | Type | Field |
| ---: | --- | --- |
| 0 | `u32` | `StringID` of the file name |
| 4 | `u24` | Directory, or `0xffffff` |
| 7 | `u8` | Characters in front of the display path |
| 8 | `u32` | [Slot](objects.md#fields) of the namespace or `module.exports` |
| 12 | `u16` | [Flags](#flags) |
| 14 | `u8` | Bits 0–2 kind, 3 external kind, 4–5 export rule, 6–7 result of `require` |
| 15 | `u24` | Body, a source function. `0xfffffe` and above mean none |
| 18 | `u24` | Referrer or load group |
| 21 | `u24` | First row in `moduleRequests` |
| 24 | `u24` | First row in `moduleExports` |
| 27 | `u24` | First row in `syntheticExports` |
| 30 | `u24` | First row in `requiredNames` |
| 33 | `u24` | First row in `linkRequests` |
| 36 | `u24` | First row in `evaluationRequests` |
| 39 | `u8` | Bit 2 of a source-text module: it wraps the CommonJS module of its first request |

A list ends where the list of the next module starts.

| Kind | Name | Content |
| ---: | --- | --- |
| 0 | `SourceText` | ECMAScript module |
| 1 | `CommonJs` | CommonJS module |
| 2 | `Data` | JSON, text and other data |
| 3 | `RuntimeSource` | Module of the runtime with source |
| 4 | `Runtime` | Module in the engine |
| 5 | `External` | Not in the program |

### Flags

The loader reads only `HasValue`. The names come from `runtime/AOTModuleData.h`. Where
two share a bit, the kind of the module decides.

| Bit | Name |
| ---: | --- |
| 0 | `HasTopLevelAwait`, `RunsAgainAfterThrow` |
| 1 | `IsSynchronous` |
| 2 | `IsSimple` |
| 3 | `NeedsLink` |
| 4 | `ReachesUncompiledCode` |
| 5 | `HasDynamicStarExport`, `HasUnescapedExports` |
| 6 | `IsEntryPoint` |
| 7 | `CachesEvaluationError`, `BodyMayRunAgain` |
| 8 | `HasDeferredRequest` |
| 9 | `HasValue`: the slot at offset 8 is valid |
| 10 | `NeedsEvaluation` |
| 11 | `IsLinkedWithEntryPoint` |
| 12 | `EvaluatesItself` |
| 13 | `IsLibraryCodeWithFilePath`, `HasTypeInPath` |
| 14 | `IsOfLibrary` |
| 15 | `CapturesOnDemand`, `OnlyPassesLinkOn` |

### Bodies

The source functions that are module bodies ascend in the order of the modules that
have code. This assigns a body to each module, and all functions up to the next
body to the same module. Code from a library can break the second rule. Its owners
are in [`namedVariables`](#named-variables).

## Paths

| Table | Row |
| --- | --- |
| `moduleDirectories` | `{u24 parent, u24 name}`, parent `0xffffff` ends the chain |
| `moduleDisplayPaths` | `{u24 module, u24 path}` |

The path of a module is its chain of directories and its file name. A module
without one is called `#n`. The bundler makes such modules from parts of a file,
and `moduleDisplayPaths` can say which file.

## Requests

A row of `moduleRequests` is three bytes: the target module in bits 0–19, then
`isHoisted`, `isDeferred`, `isDynamicStarExport` and `isRequire`.

## Exports

A row of `moduleExports` is two words. The first has the name in bits 0–23 and the
kind in bits 24–26.

| Kind | Name | Second word |
| ---: | --- | --- |
| 0 | `Variable` | Slot in the statics, or a function as `DeferredClosure` |
| 1 | `Namespace` | Module |
| 2 | `Indirect` | Row of `indirectExports`, `{module, importName}` |
| 3 | `Field` | Not decoded |

Other kinds are for the runtime only, and the loader skips them.

`syntheticExports` holds what an importer sees of a CommonJS module. Bit 25 of the
first word says that the second one is a slot.

## Named variables

`namedVariables` is a [packed stream](../runtime-metadata/README.md#packed-streams)
of varints with one record for each module that has named variables.

| Varint | Meaning |
| --- | --- |
| Module | Difference to the previous record |
| Count | Number of variables |
| Name | Difference to the `StringID` in front |
| Place | Bit 0: a new representation follows. Above it a signed difference |
| Representation | Only if bit 0 of the place is set |
| Runs | Number of runs of closures that belong to the module |
| Run | Signed distance from the end of the previous run, count |

Places count in units of four bytes. A variable of the representation
`DeferredClosure` is a function, whose number has a difference chain of its own.

## Entry points and start steps

`entryPoints` lists the modules that the program starts with.

`moduleStarts` has a word for each module. `moduleStartSteps` is a program that
starts modules without generated code.

| Bits of a step | Field |
| --- | --- |
| 0–3 | Operation. 0 `Trap`, 1 `CallStart`, 2 `CallBody`, 3 `Begin`, 4 `BeginOrReturn`, 5 `Finish`, … |
| 4 | Flag |
| 5–31 | Operand |

The loader decodes `CallBody`, whose operand is a unit, and comments it with
`run NAME`.

[← Program tables](README.md) · [Function numbers and records](../functions.md) · [Names in IDA](../../../analysis/names.md)

# Function tables

These tables name functions and connect them to the rest of the program. The
readers are [`functions.cpp`](../../../../src/functions.cpp),
[`function_names.cpp`](../../../../src/function_names.cpp) and
[`function_texts.cpp`](../../../../src/function_texts.cpp).

## Names

`functionNameGroups` has two words for each 32 source functions: a bit set of those
with a name, and the number of the first name. `functionNames` holds the names as
`u24` `StringID`.

`namedCaptures` is a [packed stream](../runtime-metadata/README.md#packed-streams)
with one record for each closure that has captures.

| Varint | Meaning |
| --- | --- |
| Closure | Difference to the previous record |
| List | See below |
| Names | One for each slot, except with a repeated list |

| List | Slots |
| --- | --- |
| Bit 0 set | `list >> 1` is an index in the last 64 lists, most recent first |
| Bit 0 clear, not 0 | `list >> 1` is a bit set of slots |
| 0 | A count follows, then pairs of slot and name |

A slot number with bit 8 set is a module variable instead of a capture. It gives
the loader a name but no place in the closure.

`asyncFunctionsWithoutAwait` lists the `FunctionID` of async functions that
never suspend.

## Function references

Each table is a list of rows that name a function. The loader comments the row
and adds a reference to the code.

| Table | Row |
| --- | --- |
| `implementedBuiltins` | `{u32 function, u32 builtin}` |
| `constructors` | `{u32 function, u32 layoutIndex}` |
| `closurePropertyNames` | `{u32 function, u32 name}` |
| `constructEntrypoints` | `{u32 closure, u32 entry}`, see below |
| `compiledRuntimeFunctions` | `{u32 id, u32 function, …}` |
| `functionVariables` | `{u32 offset in the statics, u32 function}` |

In `constructEntrypoints`, bits 0–30 of `entry` are the `FunctionID` that `new`
enters. Bit 31 says that it allocates `this`. `0xffffffff` marks a closure whose
construct entry only returns.

## Source texts

`functionSources` is present if the program can call `toString()` on functions.

| Offset | Field |
| ---: | --- |
| 0 | Number of entries |
| 4 | Table offset of the entries |
| 8 | Table offset of the source |
| 12 | Size of the source |

An entry is 11 bytes: `{u24 closure, u32 start, u32 end}`. Texts nest, because the
text of a function contains those of the functions in it.

## Inlining hints

The compiler records what small functions do, so that callers can skip the call.

| Table | Row |
| --- | --- |
| `fieldGetters` | `{u32 function, u32 field, u32 answeredName}` |
| `returnedCaptures`, `keyedLookups` | `u64`, see below |

| Bits | Field |
| --- | --- |
| 0–21 | Closure number plus one |
| 22–31 | Base: 0 statics, 1 closure, above that an environment of the closure |
| 32–55 | Offset from the base |
| 56–63 | [Representation](objects.md#fields), or a special form from `0x7b` |

Both `u64` tables are hash tables, so rows of zero are empty slots. The loader uses
`fieldGetters` to explain calls that it finds inlined.

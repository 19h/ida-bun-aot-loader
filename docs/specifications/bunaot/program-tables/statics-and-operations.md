[← Program tables](README.md) · [Objects and classes](objects.md) · [Instance](../machine/instance.md)

# Statics and operation data

Statics are the mutable data of the program. Operation data are the constant
arguments of runtime operations: object literals, templates, class definitions.
The readers are [`modules.cpp`](../../../../src/modules.cpp) and
[`operation_data.cpp`](../../../../src/operation_data.cpp).

## Statics

The statics lie [below the instance](../machine/instance.md#parts) and have
`sizeOfStatics` bytes. No table lists their parts. The loader derives the
boundaries from what tables say about single places. The order is fixed.

| Part | Element | Derived from |
| --- | ---: | --- |
| Variables | 4 or 8 | [`namedVariables`](modules.md#named-variables), `staticsRuns` |
| Counts of changed class members | 4 | `classGuardCounts` |
| Guards of class members | 1 bit | `classGuardCounts` |
| Literal cells | 8 | [Requests](#requests) of kind `Data` |
| Exports of modules | 8 | Slot in [`modules`](modules.md#modules) |
| Variables that hold typed arrays | 32 | `variablesWithViewMirror` |
| Variables that hold functions | 8 | `functionVariables` |
| Last arrays that sites made | 8 | `staticsClearedEachCollection` |
| Caches of property reads | 136 | `staticsClearedEachCollection` |
| Environments for the next call | 8 | `staticsClearedEachCollection` |

`staticsClearedEachCollection` has rows `{u32 offset, u32 size}`, one for each of
the last three parts. Images with two rows have no last arrays.

`staticsRuns` states initial values as `{u32 firstWord, u32 words, u64 value}` in
units of eight bytes. Places without a run start as zero.

## Cells and names

| Table | Row |
| --- | --- |
| `closureCells` | [Sparse numbers](README.md#sparse-numbers) by closure number: the function-object cell |
| `globalBindings` | Identifier in bits 0–27 |
| `keyCellIdentifiers` | `StringID` of the key that a symbol cell stands for |
| `bigIntConstants` | `StringID` of the digits |
| `builtinCells` | Built-in in bits 0–23, kind in bits 24–31: 0 object, 1 getter, 2 setter, 3 value |
| `identifiersOfEngineSymbols` | `StringID` |
| `identifiersOfEngineNames` | `StringID`. The last word is a fingerprint of the names |
| `namesTakenForAbsent` | `u32` hash of a name |
| `lockedAbsentNames` | `{u32 hash, u32 holder}`, the holder is a built-in |

The number of a built-in means nothing without the list of the engine build. The
loader has lists for [some builds](../sources.md#coverage) and tests each against
the kinds in this table.

## Data words

Table `data` holds object and array literals as `u64` words. Word 0 is unused. Nodes
follow without gaps, each with a header.

| Bits | Field |
| --- | --- |
| 0–31 | `count` |
| 32–34 | Kind |
| 35–63 | `operand` |

| Kind | Name | Words behind the header |
| ---: | --- | --- |
| 0 | `Array` | One reserved word, `count` values |
| 1 | `Object` | `count` values, `count` field numbers of 16 bits |
| 2 | `ObjectWithOtherMembers` | As `Object`, then a word that refers to an `OtherMembers` node |
| 3 | `OtherMembers` | `count` values, `count` keys of 32 bits |
| 4 | `ObjectBody` | `count` words, the object behind its 16-byte header |
| 5 | `OrdinaryObject` | As `OtherMembers` |

Field numbers and keys are padded to eight bytes. For kinds 1, 2 and 4 the operand
is a row of [`allocationRows`](objects.md#allocations). An array whose operand ends
in the byte 7 holds plain doubles, and NaN is a hole.

A value is a [boxed value](../machine/README.md#boxed-values), 0 for a hole, or a
reference. A reference has a tag in its low bits and a number plus one above.

| Tag, formats 6–8 | Tag, formats 9–10 | Number |
| ---: | ---: | --- |
| 0 | 0 | [String constant](../strings.md#number-spaces) |
| 1 | 8 | Row of `bigIntConstants` |
| 4 | 4 | Word of a node in `data` |

The tag has three bits up to format 8 and four from format 9.

In a field of 32 bits, a word below `0x200000` is a boxed `null` or `undefined`.
Above it, bits 0–1 of the difference select no reference, a string constant, a
BigInt or a node, and the number is in the bits above, without the plus one.

## Requests

Table `requests` holds the arguments of operations as `u32` words. Code passes the
word index. The table stores neither the kinds nor the boundaries.

| Order | Kind | Words |
| ---: | --- | --- |
| 1 | `NewClass` | Layout index |
| 2 | `TemplateObject` | Count `n`, then `n` pairs of cooked and raw string constant |
| 3 | `DirectEval` | `4 + 8n`, where word 3 is `n` |
| 4 | `Data` | Word of the node, offset of its cell in the statics or none |
| 5 | `CollectionData` | Table offset of a `Set` or `Map`, or a node |
| 6 | `FormatPattern` | Header of 20 bytes, then the arguments of an `Intl` formatter |
| 7 | `ImportChecks` | `1 + 2n`, where word 0 is `n` |
| 8 | `Prefetch` | `1 + 2n`, where word 0 is `n` |
| 9 | `AccessorsOfLiteral` | `1 + 2n`, from format 8 |
| 10 | `AccessorsInSlots` | `1 + 2n`, from format 8 |

Requests of one kind stand together, and the kinds stand in this order. Layout
indices and nodes ascend within their kinds. The loader finds the boundaries by
parsing from the end and keeping only divisions in which every request is valid.
If none exists, it warns with `cannot read the arguments of runtime operations`.

A `Set` or `Map` starts with 24 bytes: count at 8, capacity at 16, the shift of its
hash table at 21 and `isMap` at 22. The hash table, the keys and the values follow.

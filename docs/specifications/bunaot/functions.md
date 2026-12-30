[← BUNAOT01](README.md) · [Function tables](program-tables/functions.md) · [Names in IDA](../../analysis/names.md)

# Functions

One JavaScript function can have several bodies in the code, and several closure
functions can lead to one body. The format therefore numbers units, functions
and closures separately.

## Number spaces

| Number | Range | Identifies |
| --- | --- | --- |
| Unit | `0 … functionCount − 1` | A body in the code, in address order |
| `FunctionID` | `0 … count(functionRecordNumbers) − 1` | A source function, a closure function or a further unit |
| Closure number | `FunctionID − closureFunctions.first` | A row of `ClosureWords` and `closureFactNumbers` |

`closureFunctions` in the [fixed part of the program tables](program-tables/README.md#fixed-part)
splits the `FunctionID` range.

| `FunctionID` | Content |
| --- | --- |
| Below `closureFunctions.first` | Source functions |
| `first … end − 1` | Closure functions |
| From `end` | Further units: coroutine bodies, module starts, slow bodies, parameter guards, method-table entries |

The function comment in IDA shows all three. `fn 4, id 321 of 3, async body` is
unit 4, `FunctionID` 321, made from source function 3.

## Start addresses

`FunctionStarts` begins with one `u16` step for each unit. The bases follow at
word `(functionCount + 2) / 2`, one for each group of 32 units.

| Base | Start of unit `i` |
| --- | --- |
| Bit 31 clear | `base + step[i]` |
| Bit 31 set | Word `bases + (base & 0x7fffffff) + i % 32` |

Starts ascend strictly and end at `functionsEnd`. A unit therefore extends to
the next start. The loader rejects the whole table if one start is out of order.

## `Functions` section

| Words | Content |
| --- | --- |
| 0 | Number of listed side-table places, or `none` |
| 1 | Not read |
| 2 | `functionCount` |
| Places | `u16` for each unit, or `u32` for each if word 0 is `none` |
| Groups | Three words for each 32 units: bit set, first listed ID, side-table base |
| Listed places | `u32`, only with `u16` places |
| Listed IDs | `u24` |

The bit set says how to find the `FunctionID` of a unit. A clear bit marks a
listed one. A set bit means one more than the unit in front of it.

A `u16` place with bit 15 set is an index in the listed places. Otherwise it is
added to the side-table base of the group. The result is the section offset of
the unit's [side table](runtime-metadata/side-tables.md).

## Source functions

Program table `sourceFunctions` gives the source function of every `FunctionID`
from `closureFunctions.first` on, as
[ascending numbers](program-tables/README.md#ascending-numbers). A `FunctionID`
below that is its own source function.

## Records

`functionRecordNumbers` has one byte for each `FunctionID`, an index in
`functionRecords`. `0xff` means that the record is in `unsharedFunctionRecords`,
which ascends by `FunctionID`. A record is two `u16`.

### `FunctionKind`

| Bit | Meaning | Bit | Meaning |
| ---: | --- | ---: | --- |
| 0 | Closures get only listed names | 7 | CommonJS module |
| 1 | `prototype` stays as made | 8 | In a runtime module |
| 2 | Of a runtime function | 9–10 | 1 getter, 2 setter |
| 3 | Slim | 11 | Constructor |
| 4 | Async | 12–13 | 1 arrow, 2 method |
| 5 | Generator | 14 | Derived constructor |
| 6 | Takes `new.target` | 15 | Has an inferred name |

### `FunctionTrace`

| Bit | Meaning | Bit | Meaning |
| ---: | --- | ---: | --- |
| 0–1 | Visibility in stack traces | 10 | Named by its owner |
| 2–3 | Built-in kind | 11 | Naked constructor |
| 4–5 | Code type, 3 is module code | 12 | Implements a built-in |
| 6 | Rejects on throw | 13 | Named by a computed key |
| 7 | Strict | 14 | Makes the promise of a call |
| 8 | Constructor | 15 | Closures are said never to reach unseen code |
| 9 | Async | | |

## Roles

No table states what a unit is for. The loader derives it from the order in which
the compiler numbers functions, then verifies the order with the visibility bits.

| Role | Position in the `FunctionID` range |
| --- | --- |
| `Body` | Source functions |
| `CallEntry` | Closure functions |
| `ConstructEntry`, `AllocatingConstructEntry` | Closure functions that `constructEntrypoints` names |
| `CoroutineBody` | First further unit of an async function or generator |
| `ModuleStart` | Next further unit of module code |
| `SlowBody`, `ParameterGuard` | Next further units, in this order |
| `TableEntry`, `TableLookup` | Behind all of these, where source numbers start again |

If the order does not hold, the loader warns that it cannot read the roles and
keeps the functions without them. The check is in
[`functions.cpp`](../../../src/functions.cpp).

## Closure words

Section `ClosureWords` has a `u64` for each closure function. The first
`omittedWordCount` source functions are left out of the section in front of them.

```text
section offset of closure c = 8 * (closureFunctions.first - omittedWordCount + c)
```

| Bits | Field |
| --- | --- |
| 0–31 | Code offset of the entry, divided by 4 on ARM64 |
| 32–53 | Closure number, as a check |
| 54–55 | Borrowed arguments |
| 56 | Ends its tail calls |
| 57 | Takes `new.target` |
| 58–61 | 15 minus the number of parameters |
| 62 | Always 1 |
| 63 | Cannot be called without `new` |

The loader decodes bits 0–53, 57–61 and 63 and requires bit 62. The meaning of
bits 54–56 comes from the engine's `object/AOTClosureWord.h`.

## Closure facts

`closureFactNumbers` has a `u16` for each closure, an index in `closureFacts`.

| Offset | Type | Field |
| ---: | --- | --- |
| 0 | `u16` | `FunctionKind` |
| 2 | `u8` | `length`, the JavaScript property |
| 3 | `u8` | References in bits 0–3, captures in bits 4–7 |

A `0xff` in either byte moves the counts to `functionsWithLargeCounts`, which
ascends by `FunctionID`: `{u24 function, u8 references, u8 captures, u16 length}`.

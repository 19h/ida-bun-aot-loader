[← Program tables](README.md) · [Object types in IDA](../../../analysis/types.md#object-structures) · [Boxed values](../machine/README.md#boxed-values)

# Objects and classes

A shape is a number for one object layout. The compiler knows the shape at many
places and addresses fields directly. These tables say what is at an offset. The
reader is [`objects.cpp`](../../../../src/objects.cpp).

## Object header

| Object offset | Content |
| ---: | --- |
| 5 | JSC cell type |
| 8 | Order word, which records the order of keys |
| 12 | Negated shape |
| 16 | First field |

An environment holds captured variables. Its first one is at offset 8.

## Layouts

`layouts[shape]` is a table offset, or 0. Shapes below `firstEnvironmentShape`
lead to a `LayoutData` record, the others to `EnvironmentData`.

### `LayoutData`

| Offset, 32 bytes | Offset, 28 bytes | Field |
| ---: | ---: | --- |
| 0 | 0 | Bits 0–3 kind, bit 28 has extra properties, bit 29 has an extension |
| 4 | 4 | Layout index |
| 8 | 8 | Shape |
| 12, `u32` | 12, `u16` | Object size in bytes, a multiple of 16 |
| 16, `u16` | 16, `u16` | Number of fields |
| 18, `u16` | 18, `u16` | Words of function operands, a multiple of 3 |

The [version](../README.md#format-versions) determines the size of the record.

| Kind | Name | Kind | Name |
| ---: | --- | ---: | --- |
| 0 | `Record` | 4 | `Closure` |
| 1 | `Instance` | 5 | `CoroutineFrame` |
| 2 | `Container` | 6 | `BuiltinResult` |
| 3 | `Environment` | 7 | `ModuleNamespace` |

Parts in front of the record are present only if a bit or the kind says so. In
the direction of lower offsets they are:

| Part | Bytes | Condition |
| --- | ---: | --- |
| Slot of the extra properties | 4 | Bit 28 |
| Extension: slot, size, … | 16 | Bit 29 |
| [`ClassData`](#classes) | 56 | Kind 1 |

Lists follow the record in this order.

| List | Bytes for each | Content |
| --- | ---: | --- |
| Fields | 12 | See below |
| Function operands | 12 | `{u32 field, u32 closure, …}`, for a field that holds a known function |
| Methods, static methods | 8 | [Members](#classes) |
| Static fields | 12 | Like fields, with offsets in the statics |

### Fields

| Offset | Type | Field |
| ---: | --- | --- |
| 0 | `u32` | Key in bits 0–23. 0 for a field without a name |
| 4 | `u16` | Flags. Bit 1: the field is in the extension |
| 6 | `u16` | Type, shifted right by `shiftOfTypeNumbers`. The result is a table offset |
| 8 | `u32` | Slot |

A slot is `offset | representation << 24`.

| # | Representation | Bytes | # | Representation | Bytes |
| ---: | --- | ---: | ---: | --- | ---: |
| 0 | `JSValue` | 8 | 10 | `OptionalDouble` | 8 |
| 1 | `Cell` | 8 | 11 | `Float` | 4 |
| 2 | `Cell32` | 4 | 12 | `Boolean` | 1 |
| 3 | `OptionalCell32` | 4 | 13 | `OptionalBoolean` | 1 |
| 4 | `Int32` | 4 | 14 | `Uint8` | 1 |
| 5 | `OptionalInt32` | 4 | 15 | `Int8` | 1 |
| 6 | `Uint32` | 4 | 16 | `Uint16` | 2 |
| 7 | `Int64` | 8 | 17 | `Int16` | 2 |
| 8 | `OptionalInt64` | 8 | 18 | `DeferredClosure` | 4 |
| 9 | `Double` | 8 | | | |

The [optional representations](../machine/README.md#unboxed-optional-values) reserve
bit patterns for a missing value. A `DeferredClosure` has a function number in
place of the offset until the program first uses the function.

### `EnvironmentData`

28 bytes: `u8` kind at 0, layout index at 4, shape at 8, `u32` size at 16, `u32`
number of variables at 20. Each variable is 8 bytes with its slot at 4. The
names are in [`namedCaptures`](functions.md#names).

## Classes

`classes` is a bit set with ranks. For each 32 layout indices it has the words
`{bits, number of classes in front}`. The table offsets of the class records
follow. A class record is a `LayoutData` of kind `Instance`. It exists even if
the class has no instances.

| `ClassData` offset | Field |
| ---: | --- |
| 0 | Layout index of the base class, or `none` |
| 4 | Alternative if the word at 0 is `none` |
| 8 | `FunctionID` of the constructor |
| 16 | Number of methods |
| 20 | Number of static methods |
| 24 | Number of static fields |
| 44 | Table offset of the guards, or 0 |

A method is `{u32 key, u32 function}`. Bits 24–25 of the first word are 0 for a
method, 1 for a getter and 2 for a setter. Key 0 means that the program computes
the name.

The guards are a count and rows `{u32 name, u32 bit}`. The
[method table](../runtime-metadata/dispatch.md#method-table) uses them.

## Types

`types` leads to the runtime types of fields and parameters. Its first word is
the number of types. Two words for each 32 types follow, a bit set and a rank,
then the table offsets.

| Record offset | Type | Field |
| ---: | --- | --- |
| 0 | `u16` | Primitives |
| 2 | `u8` | Flags. Bit 0: an integer range follows |
| 4 | `u16` | Number of cell tests |
| 6 | `u16` | Number of string literals |
| 8 | `{u32, u32}[]` | Cell tests |
| | `u32[]` | `StringID` of each literal |
| | `i64[2]` | Lowest and highest value, if flag 0 is set |

| Bit | Primitive | Bit | Primitive |
| ---: | --- | ---: | --- |
| 0 | `undefined` | 5 | Whole number |
| 1 | `null` | 6 | Fractional number |
| 2 | `false` | 7 | String |
| 3 | `true` | 8 | Symbol |
| 4 | Integer | 9 | BigInt |

A cell test is a test number in the low byte and an operand in the second word.

| # | Test | # | Test |
| ---: | --- | ---: | --- |
| 0 | `IsObject` | 6 | `IsBuiltinCell` |
| 1 | `IsCallable` | 7 | `IsClosureOf` |
| 2 | `CellTypeIs`, first and last type in bytes 1 and 2 | 8 | `IsSymbol` |
| 3 | `ShapeIn`, table offset of a [shape test](#layout-sets) | 9 | `SharingModeIs` |
| 4 | `InheritsClassInfo` | 10 | `IsNamespaceOf` |
| 5 | `IsPristine` | | |

A type with the single test `IsClosureOf` identifies the function in a field.
The loader uses it to name functions and to resolve calls.

## Layout sets

A shape test is `{last, count, bitSetLocation}` and accepts shapes in
`last − count + 1 … last`. A row of `layoutSets` is a shape test and the `StringID`
of a name.

If only some shapes in the range match, `bitSetLocation` selects a paged bit set
in `shapeSetBits`. Bits 3–31 are the index of its first `u64` and bits 0–1 the form
of its page entries. The table lies at the start of the
[constants](../code.md#constants), so its table offset leads behind the section.
The loader shows the location as a table offset, which it is not.

## Allocations

A stub that creates an object receives a row number of `allocationRows`.

| Table | Row |
| --- | --- |
| `allocationRows` | `{u24 shape, u24 form}` |
| `allocationForms` | `{u16 orderWord[2], u24 shape, u8 bits, u16 lowWords}` |
| `constructedAllocations` | `{u24 allocation, u24 constructor}`, ascending |

In `bits`, bit 0 is "born unfinished", bit 1 is "constructed" and bits 2–7 are the
high part of the size. The size is `(bits >> 2 << 16 | lowWords) * 8` bytes.

## Property runs

`propertyRuns` lists names for operations that take several, such as rest
properties. The table starts with the word index of each run and the end of the
last one. Its first word is therefore also the length of this list. Code counts
runs from 1, and 0 means none.

```text
start = table[run - 1]
count = table[start] & 0xffff
key i = table[start + 1 + i]
```

## Field table

`fieldTable` finds a field by shape and name at run time. It is a compressed matrix.
The first `R = numberOfFieldTableRows` words hold a displacement for each shape,
stored in reverse. The entries follow.

```text
row    = fieldTable[R - shape]
entry  = fieldTable[R + row + name]
match  = entry != 0 && entry >> 16 == name
```

| Bits of an entry | Field |
| --- | --- |
| 0–12 | Operand |
| 13–15 | Form: 0 inline value, 1 inline int32, 2 inline narrow cell, 3 out-of-line value, 4 field |
| 16–31 | Name |

`fieldRecordIndices` has a `u16` for each entry: the field number of the layout in
bits 0–12, then "defined by every int32", "takes every int32" and "stored without a
type test".

## Class guards

Programs can replace methods. A guard is a bit in the statics that records it, so
that code tests a bit instead of looking up the method.

| Table | Row |
| --- | --- |
| `methodTableDependents` | `{guardBit, distanceToEntry, lookup}`, see [Method table](../runtime-metadata/dispatch.md#method-table) |
| `classGuardCounts` | `{guardBit, offsetOfCount}`, offset in the statics |
| `namesOfClassGuards` | [Not a list](#tables-with-a-misleading-comment) |
| `classesBelowWithGuardsOfNames` | `{name, classAndSide}`, side in bit 31 |
| `assignedMembers` | `{classAndSide, name, guardBit, method, getter, setter, holdsValue}` |
| `addedPrototypeNames` | `{class layout index, name}` |

Bits 0 and 31 of `guardBit` are flags. The byte in the statics is
`(guardBit & 0x7ffffffe) / 8`.

## Parsed records

These tables give the shapes that `JSON.parse` can use for a record with a certain
first key.

| Table | Content |
| --- | --- |
| `parsedRecordNames` | [Sparse numbers](README.md#sparse-numbers) by identifier: the number of the name, from 1 |
| `parsedRecordStarts` | [Ascending numbers](README.md#ascending-numbers): the first row in `parsedRecordShapes` |
| `parsedRecordShapes` | `u24` shape |

## Tables with a misleading comment

The loader comments the words of three tables as if each were one row. The
encodings below are those of the engine's `object/AOTProgramTables.h`. Only the
row comments are affected.

| Table | Encoding | Comment in the database |
| --- | --- | --- |
| `namesOfClassGuards` | Bit set by identifier | `name of class guard N` |
| `parsedRecordNames` | Sparse numbers | `parsed record N: name …` |
| `parsedRecordStarts` | Ascending numbers | `parsed record N: first shape …` |

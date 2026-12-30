[← Runtime metadata](README.md) · [Objects and classes](../program-tables/objects.md) · [Stubs](../machine/stubs.md)

# Dispatch tables

These sections hold code offsets that the engine copies into the instance. Code
reaches them with indirect calls and jumps, which the loader resolves where it can.

## Method table

Code calls a method of an unknown subclass through one shared table. Each method name
has an origin, and the entry for a class is at the origin minus the shape of its
objects:

```text
target = table[origin - shape]        shape = -(object word at 12)
```

The section has two parts. All entries are `u32`: 0 for none, else the code offset of
a unit, divided by 4 on ARM64.

| Words | Content |
| --- | --- |
| Below `sizeOfMethodTable / 4` | Entries |
| Behind | For each name, the unit that finds the method if the entry is not valid |

The image does not state the origins. The loader derives them in
[`method_table.cpp`](../../../../src/method_table.cpp).

1. A lookup unit contains the key of its method.
2. `methodTableDependents` connects a guard bit, an entry and a lookup.
3. The [guards of a class](../program-tables/objects.md#classes) connect the bit and
   the name with a shape.
4. Entry plus shape is a candidate for the origin. The most frequent one wins, if it
   agrees with all entries of the name.

A call that loads the address of an origin then has a name and a set of targets. IDA
shows `.area(), one of 3 methods` and a reference to each.

## Slot handlers

`SlotHandlers` has 22 tables of 28 code offsets. A property access reads the kind of
its cache slot and jumps through one of them.

| Tables | Use |
| --- | --- |
| 0–3 | `ReadById`, `ReadByIdPacked`, `ReadByIdInStubFrame`, `ReadByIdPackedInStubFrame` |
| 4 | `ReadByVal` |
| 5–7 | `StoreStrictById`, `StoreStrictByIdPacked`, `StoreStrictByVal` |
| 8–10 | `StoreSloppyById`, `StoreSloppyByIdPacked`, `StoreSloppyByVal` |
| 11–13 | `DefineById`, `DefineByIdPacked`, `DefineByVal` |
| 14–17 | `Read`, `ReadOfTruth`, `ReadOfFurtherAnswer`, `ReadOfTruthOfFurtherAnswer` |
| 18–21 | The same four with `UnderNameOfField` |

| Kinds | Names |
| --- | --- |
| 0–7 | `Empty`, `Value`, `FarValue`, `Absent`, `Getter`, `Setter`, `CustomGetter`, `CustomSetter` |
| 8–11 | `Field`, `FieldGetter`, `FieldCreation`, `FieldOrInherited` |
| 12–14 | `FieldOrInheritedAccessor`, `InheritedField`, `FieldOrInheritedField` |
| 15–20 | `Variable`, `ExtraProperty`, `ExtraGetter`, `ExtraSetter`, `ExtraPropertyAddition`, `Transition` |
| 21–25 | `ArrayLength`, `TypedArrayLength`, `StringLength`, `ClosureLength`, `ClosureName` |
| 26–27 | `Constant`, `Uncacheable` |

The kinds index tables 0 to 13. The others are indexed by the form of an answer,
which the loader does not name. In the instance the offsets are pointers.

## Stub return sites

A row is `{u32 codeOffset, u8 kind, u8[3]}` in ascending order. It marks a return
address in shared code whose frame has a special form. There are 20 kinds.

| Kind | Meaning | Kind | Meaning |
| ---: | --- | ---: | --- |
| 1 | The engine calls a function | 8 | Runs an async generator |
| 2 | The engine constructs | 9 | Calls with a list of arguments |
| 3 | Resumes a suspended function | 11 | Reads the method |
| 4 | Runs a microtask | 13, 14 | `new` with a plain function |
| 5 | Calls the engine out of the frame of the caller | 15 | The engine constructs |
| 7 | Runs a generator | 19 | Runs the body of a module |

The loader shows the others as `kind N`.

## Inner entries

A row of `InnerEntries` is `{u32 codeOffset, u32 function}`, a second way into a unit.
The loader uses them as labels when it follows control flow.

## Names of sites

`NamesOfSites` has a `u16` for each cached access of the program: the identifier of the
property. `0xffff` means that the identifier takes the next two halves, low one first,
and these site numbers are not used. The instance keeps
[two parts](../machine/instance.md#parts) with the same numbering.

A site number appears in code as an immediate. IDA shows the name behind it, as in
`ReadAtSiteAskingStructureFirst_of_rax; flow.ts:3:117 error.message`.

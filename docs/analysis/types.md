[← Reading a database](README.md) · [Names](names.md) · [Machine model](../specifications/bunaot/machine/README.md)

# Types and operands

All types are in Local Types. The loader sets them on data items, function prototypes and instruction
operands.

## Instance

| Type | Content |
| --- | --- |
| `AOTInstance` | [Members](../specifications/bunaot/machine/instance.md#members) from offset 0 |
| `AOTInstancePrefix` | The `0x100` bytes in front of them |
| `AOTInstanceArea` | Both, in one struct |
| `AOTInstancePointer` | Shifted pointer to `AOTInstance` in `AOTInstanceArea` |
| `AOTRuntimeTable` | [Runtime table](../specifications/bunaot/machine/stubs.md#runtime-table) with a typed pointer for each operation |
| `AOTStatics` | [Statics](../specifications/bunaot/program-tables/statics-and-operations.md#statics) of the program |
| `AOTBuiltinCells` | [Built-in cells](../specifications/bunaot/program-tables/statics-and-operations.md#cells-and-names) |

The decompiler writes an access through a shifted pointer with `ADJ`:

```c
ADJ(inst)->notCellMask
```

An offset outside these types is in one of the other [parts](../specifications/bunaot/machine/instance.md#parts).
There, the comment has the meaning, as in `mov rax, [r13+20048h]; JSON`.

If the engine is unknown, the members have no names.
[Messages](../reference/messages.md#engine-tables) describes this case.

## Values and cells

| Type | Use |
| --- | --- |
| `JSValue` | [Boxed value](../specifications/bunaot/machine/README.md#boxed-values), with `JSNull`, `JSFalse`, `JSTrue`, `JSUndefined`, and `JSInt_…` or `JSDouble_…` for the boxed numbers among the constants of the code, at most 4,096 |
| `JSOptBool` | Optional boolean in one byte |
| `JSCell` | Object header |
| `JSType` | Type of a cell, the byte at offset 5 |
| `AOTShape` | `is_X` is the shape word of `X`. `is_X_marked` is the same word with the mark cleared |
| `AOTClosure`, `AOTSlimClosure` | Function object |

`cmp dword ptr [rdi], is_Point` is a class test.

## Object structures

Each [layout](../specifications/bunaot/program-tables/objects.md) of the program is a structure.

| Name | Object |
| --- | --- |
| `JSObj_Point` | Instance of a class |
| `JSRec_8_value_done` | Object literal with these first properties, by shape number |
| `…_ext` | Properties that are stored out of line |

```text
type JSObj_Point 32 Point
  +0x0 JSObjectHeader header[1]
  +0x10 JSCell32 extraProperties[1]
  +0x14 int y[1]
  +0x18 double x[1]
```

This is the output of [`aot_dump --notes`](../reference/aot-dump.md#notes) for
`class Point { constructor(public x: number, public y: number) }`. The compiler chose the order and stores `y`
as an integer, because the program only passes an integer.

The type of a member follows its [representation](../specifications/bunaot/program-tables/objects.md#fields):
a narrow cell reference is a 32-bit number, not a pointer. Two source classes with one layout share a
structure.

A large program has thousands of layouts. The option
[`no-types`](../reference/loader-options.md#groups) omits only these structures.

## Numbers as enums

The number that a stub takes has an enum, so that the call reads as
`stub_CreateConstant_String_rcx(str_bad_json)`.

| Enum | Number | Prefix |
| --- | --- | --- |
| `AOTRuntimeOffset` | Offset in the runtime table | `at_` |
| `AOTKey` | Identifier | `k_`, `sym_`, `priv_` |
| `AOTStringCellNumber` | String constant | `str_` |
| `AOTKeyCellNumber` | Cell of a key | `key_` |
| `AOTGlobalBindingNumber` | Global binding | `global_` |
| `AOTBuiltinCellNumber` | Built-in cell | `builtin_` |
| `AOTDirectFunctionOffset` | C function that is called directly | `native_` |
| `AOTErrorKind`, `AOTRuntimeErrorKind` | Error | `error_`, `throw_` |
| `AOTAllocationSite` | Allocation row | `site_` |
| `AOTClassNumber`, `AOTClassRank` | Class | None, `rank_of_` |
| `AOTFunctionNumber` | Function object | `closure_` |
| `AOTModuleNumber` | Module | `module_` |
| `AOTClassRequest` | Request | `request_` |

The image has no names for the C functions. `native_console_log` is the one that all calls with this number use for the
built-in `console.log`. If calls differ, the number stays a number. If two numbers belong to one built-in, the second name
ends with the number, as in `native_console_log_5348`.

## Prototypes

| Function | Prototype |
| --- | --- |
| Entry for calls from any code | From its closure word: boxed arguments, `this_`, `callee`, `argc` |
| Body | From the registers it reads. Doubles are `double` in `xmm` or `d` registers |
| Stub | From its key, or from its code |
| `stub_CallDirectFunction_WithHostFrame` | [Fixed](README.md#calls-of-native-functions), if its code uses these registers |
| Regular expression | [Fixed](../specifications/bunaot/regexps.md#code) |
| Handler | `frame` instead of arguments |

```c
JSValue __usercall js_Array_prototype_map@<rax>(JSValue a1@<rdi>, JSValue a2@<rsi>, JSValue this_@<rax>, AOTInstancePointer inst@<r13>, JSCell *cage@<r14>);
double __usercall js_Point_length@<xmm0>(__int64 a1@<rdi>, AOTInstancePointer inst@<r13>, JSCell *cage@<r14>);
```

A stub that keeps more registers than the platform convention says so with `__spoils`. This matters
for the decompiler: without it, a value that survives a call in `rdx` would look undefined.

Parameters of a body have no source names. The [function comment](comments.md#at-functions) lists those of the
source, but a body only has the registers that its code reads.

A wrong register count shows as an undefined variable or a missing argument. Change the prototype
with Y. The loader does not set it again.

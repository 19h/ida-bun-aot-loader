[← Machine model](README.md) · [Names in IDA](../../../analysis/names.md#stubs-and-operations) · [Engine tables](../../../development/engine-tables.md)

# Stubs

Shared code starts at code offset 0. It has allocation, property access, calls and slow
paths for all functions. An image contains only the stubs that it uses, in the order of
their keys.

## Keys

A stub is generated from a 64-bit key.

| Bits | Field |
| --- | --- |
| 0–31 | Immediate |
| 32 | Has an immediate |
| 33–38 | Operand register plus one |
| 39–41 | Frame of the caller |
| 42–47 | Count, such as the number of arguments |
| 48–54 | Form |
| 55–63 | Family plus one |

The number of a family or form means nothing without the enums of the engine build. The
meaning of the immediate depends on the family.

| Family | Immediate |
| --- | --- |
| Property access | Identifier or site number |
| `CallOperation…` | Offset in the runtime table |
| `CreateConstant` | String constant or key cell |
| `ClosureOfTable` | `FunctionID` |
| `BuiltinCell` | Built-in cell |
| `CallDirectFunction` | Offset into `builtinBindings.directFunctions` |

## Stub addresses

`StubAddresses` lists only the stubs that the engine finds by key at run time.

| Offset | Type | Field |
| ---: | --- | --- |
| 0 | `u64` | Key |
| 8 | `u32` | Code offset, `0xffffffff` if the image does not have the stub |
| 12 | `u32` | Uses the calling convention |

The header field `numberOfStubsFoundByKey` is the number of rows. In a program of ordinary
size, most stubs are not listed.

## Runtime table

The instance has a table of pointers to functions of the engine. A stub loads the address of the table and
goes to the entry at `8 * n`:

```text
850  mov  r10, qword ptr [r13]            ; x86-64
854  call qword ptr [r10 + 0x798]         ; ThrowAtSite

58c  ldur x11, [x26]                      ; ARM64
590  ldr  x11, [x11, #0x780]
594  br   x11                             ; Catch
```

Compiled functions call such a stub, or pass `8 * n` to `CallOperation`. The bits in
[`entriesUsed`](../header.md#fixed-part) say which entries the image uses. The names come from
the engine: entry `ThrowNotIterable` is `operationAOTThrowNotIterable`.

| Format | Stub families | Entries | Forms |
| --- | ---: | ---: | ---: |
| 6 | 378 | 651 | 2,128 |
| 7 | 381 | 652 | 2,128 |
| 8, 9 | 382 | 655 | 2,130 |
| 10 | 382 | 655 | 2,130 |

## Choosing the names

A wrong table gives plausible but wrong names, so the loader tests it first. The tests are in
`find_tables` and `fits` in [`shared_code.cpp`](../../../../src/shared_code.cpp).

- The number of entries gives the size of `entriesUsed`.
- No bit is set for an entry that the table does not have.
- The listed keys have known families, forms and counts.
- The calling convention of each listed stub agrees with its family.
- The listed stubs are in the order of their keys.

Tables of the same format version are tried first. If none fits, stubs have no names and the
loader [warns](../../../reference/messages.md#engine-tables).

## Stubs without a key

The loader identifies unlisted stubs by their code. A fingerprint hashes the instructions of a
stub without the numbers that differ between images. The repository has fingerprints for
these engines.

| Fingerprints | Stubs | Used for |
| --- | ---: | --- |
| Format 6, x86-64 | 1,976 | Format 6 |
| Format 8, x86-64 | 5,674 | Formats 8, 9 and 10 |
| Format 8, ARM64 | 5,010 | Formats 8, 9 and 10 |

There are none for format 6 on ARM64 or for format 7. Most stubs of such an image have
[no names](../../../analysis/README.md#known-limits).

The order of the code makes the match reliable. Stubs stand in the order of their keys, so the
loader looks for the longest ascending sequence of matches and discards the rest. It rejects a
list if the code of listed stubs contradicts it. Code shorter than eight instructions counts
only in the right place of the order. The implementation is
[`stub_recognition.cpp`](../../../../src/stub_recognition.cpp).

## Direct calls

`CallDirectFunction` calls the C function of a native binding, such as the one behind `console.log`. The caller puts the
arguments in the registers for C, and the stub passes them on. The form decides what they are. For `WithHostFrame`:

| C argument | x86-64 | ARM64 | Content |
| ---: | --- | --- | --- |
| 0 | `rdi` | `x0` | Global object |
| 1 | `rsi` | `x1` | Address of the boxed arguments, on the stack of the caller |
| 2 | `edx` | `w2` | Their number |
| 3 | `rcx` | `x3` | `this` |
| 4 | `r8` | `x4` | The function object |
| — | `r10d` | `w9` | Offset of the function, if the key has no immediate |

The order comes from x86-64 code of format 8. For ARM64 it is assumed. The loader uses it only if the code of the stub reads
or passes on all five registers. For the forms `WithFrame`, `Leaf` and `LeafReturningNumber`, the arguments depend on the C
function.

## Thunks

A thunk sets one or two registers and enters a stub. The compiler makes them for frequent
combinations and does not name them. The loader derives the name from the target and the
constants, as in `GetById_x` or `WriteBarrier_of_rbx`.

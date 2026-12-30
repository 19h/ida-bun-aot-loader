[← BUNAOT01](../README.md) · [Reading a database](../../../analysis/README.md) · [Frames](../runtime-metadata/frames-and-coroutines.md)

# Machine model

Compiled functions follow the platform's C convention with fixed registers for the
engine. The numbers in the code are those of the engine: boxed values, references
relative to a cage, and offsets from one instance register.

- [Instance](instance.md): the memory around the instance register
- [Stubs](stubs.md): shared code, its keys and the runtime table
- [Literals in code](literals.md): how code names strings and other constants

## Registers

| Role | x86-64 | ARM64 |
| --- | --- | --- |
| Instance | `r13` | `x26` |
| Cage base | `r14` | `x25` |
| Number tag | Memory, instance + `0x60` | `x27` |
| Mask of non-cells | Memory, instance + `0x68` | `x28` |
| `this` | `rax` | `x8` |
| Argument count, resume mode or site word | `r10` | `x9` |
| Callee | `r8` | `x10` |
| Arguments | `rdi rsi rdx rcx` | `x0`–`x7` |
| Result | `rax`, or `xmm0` for a double | `x0`, or `d0` for a double |
| Kept by a function | `rbx rbp rsp r13`–`r15` | `x19`–`x29 sp` |

A direct call between compiled functions can also use `r8 r9 rax r10 xmm0`–`xmm7`, or
`x8`–`x10 v0`–`v7`. The compiler passes unboxed values if it knows the types.
Such a function has a separate [entry for calls](../functions.md#roles) that checks and
converts boxed arguments.

Runtime operations are C++ functions. Their first argument is the instance.

## Boxed values

A value of unknown type is 64 bits.

| Bits | Value |
| --- | --- |
| `0` | No value, such as a hole in an array |
| `2` | `null` |
| `6` | `false` |
| `7` | `true` |
| `10` | `undefined` |
| `0xfffe` in the upper 16 | Integer in the lower 32 |
| Upper 16 from 2 to `0xfffc` | Double, encoded as its bits plus `2^49` |
| Upper 16 clear and no bit of `2` set | Cell: address of an object, string, symbol or BigInt |

The two masks test for these forms:

```text
numberTag   = 0xfffe000000000000     value & numberTag == 0            not a number
notCellMask = 0xfffe000000000002     value & notCellMask == 0          a cell, or no value
```

The byte at offset 5 of a cell is its type. [Object layouts](../program-tables/objects.md#object-header)
describe the rest.

## Cell references

Most images store a cell in 32 bits. The address is

```text
cell = cage + 8 * reference
```

A header with `referenceWidth = 1` selects wide references, which are addresses. In
an image with narrow references, `lea r32, [r14 + n]` can also be a constant: the cage is
aligned, so the low half of the result is `n`.

## Unboxed optional values

A field or variable with a known type can still be missing. The representation then
reserves bit patterns.

| Representation | No value | `undefined` | `null` |
| --- | --- | --- | --- |
| `OptionalInt32` | `0x80000001` | `0x80000002` | `0x80000003` |
| `OptionalInt64` | `0x4002 << 48` | `0x4000 << 48` | `0x4001 << 48` |
| `OptionalDouble` | `0x7ffc << 48` | `0x7ffa << 48` | `0x7ffb << 48` |
| `OptionalCell32` | 0 | 10 | 2 |

These appear in code as comparisons that look arbitrary. `cmp dword ptr [rdi+1Ch],
7FFA0000h` asks whether the double at offset `0x18` is `undefined`.

## Example

```ts
function parse(text: string): unknown {
  try { return JSON.parse(text); }
  catch (error) { console.error("bad json", (error as Error).message); return null; }
}
```

Bun 1.5.0 for x86-64 produces this code, shown with the comments of the loader:

```text
push    rbp
mov     rbp, rsp
sub     rsp, 10h
...
mov     r8, rax; callee
mov     rax, rcx; thisValue
; try { // catch at +0x4c
call    stub_CallHostFunctionWithoutBoxedCall_n1; flow.ts:3:59 JSON.parse(text)
; } // try
test    [r13+AOTInstance.notCellMask], rax
...
cmp     byte ptr [rax+5], StringType
```

The first `test` separates cells from other values with the mask of the instance, and
the `cmp` reads the type of the cell. Nothing in the code leads to the handler:

```text
call    rt_Catch_by_jump; catch for +0x1b..+0x20
mov     edi, 68000h; site
call    ReadAtSiteAskingStructureFirst_of_rax; flow.ts:3:117 error.message
...
mov     ecx, 3; constant
call    stub_CreateConstant_String_rcx; StringConstant[3] "bad json"
...
call    CallDirectFunction_WithHostFrame_48740; flow.ts:3:98 console.error("bad json", error.message)
```

The range in the first comment comes from the [side table](../runtime-metadata/side-tables.md#handlers),
the position from [`Positions`](../runtime-metadata/positions.md), and the text of the call
from the quoted sources.

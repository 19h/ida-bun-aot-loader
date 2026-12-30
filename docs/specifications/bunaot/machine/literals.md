[← Machine model](README.md) · [Strings](../strings.md) · [References in IDA](../../../analysis/README.md#references)

# Literals in code

Code does not contain the address of a string. It contains a number, and the string is
created on first use. The loader follows the numbers through registers and comments the
instruction that uses one.

## String constants

A string constant is a number `n` with a [text](../strings.md#string-constants) and a cell in the
[instance](instance.md#parts).

```text
reference = u32 [instance + stringCells + 4 * n]
```

The reference is 0 until the string exists. Code reads the cell itself or calls a stub that
also creates the string.

### Number in a register

```text
36cb6  mov  r15d, 4
36cbc  call 0x1a83              ; StringConstant[4] "walrus"
```

```text
4109c  mov  w12, #4
410a0  bl   0x1afc              ; StringConstant[4] "walrus"
```

The stub is `CreateConstant_String`. The register is part of its [key](stubs.md#keys) and also holds
the result.

### Number behind the call

```text
44b41  call 0x23cf              ; StringConstant[2] "quince jelly"
44b46  test eax, 2
```

On x86-64 the number is the operand of a `test eax, imm32` behind the call. The instruction has no
other purpose. On ARM64 it is a plain word below `0x10000`, and the stub adds 4 to the return
address.

IDA disassembles that word as `UDF` and would end the function there. The loader replaces it with
`NOP` in the database, unless the option [`no-patches`](../../../reference/loader-options.md#behavior)
is set. The original bytes stay available as patched bytes.

### Number in a thunk

A frequent string has a thunk that sets the number. Its name has the text, and its callers
have a comment.

## Property names

An access by name passes an identifier, or a site number whose name is in
[`NamesOfSites`](../runtime-metadata/dispatch.md#names-of-sites). Code compares a string with a
known atom by address.

| Formats | Address of the atom |
| --- | --- |
| 6–9, absolute | `image.programIdentifiers + 24 * identifier` |
| 10 | The pointer at `image.identifierSlots + 8 * identifier` |

## Text in instructions

Short strings are compared without a cell. The compiler loads up to eight characters as one
number.

```text
36efa  mov  r10, [rip + 0x10c7] ; "walrus"
```

The loader reads immediates and constants of 1, 2, 4 and 8 bytes as text if they are compared with
the characters of a string, and joins the pieces of a longer one. Longer lists of cases use a
[string switch](../code.md#string-switches).

## Other numbers

| Number | Leads to |
| --- | --- |
| Allocation row | [Object layout](../program-tables/objects.md#allocations) |
| Request | [Class, template or literal](../program-tables/statics-and-operations.md#requests) |
| `FunctionID` | [Function](../functions.md#number-spaces) |
| Site number | Property name |
| Built-in cell | [Built-in](../program-tables/statics-and-operations.md#cells-and-names) |
| Statics offset | [Variable](../program-tables/modules.md#named-variables) |
| Word of a throw | [Error](../runtime-metadata/fault-sites.md#first-word) |

The meaning comes from the instruction or stub that takes the number. The loader derives it from
the [signature of the stub](stubs.md#keys) and, inside stubs, from the member of the instance that
the number indexes.

## Method

The analysis tracks the value of each register through a whole function. Where paths join with
different values, the value is unknown. Calls clear the registers that their target can change,
which the loader finds out for each stub. A number that does not fit its table has no comment.
The implementation is in [`references.cpp`](../../../../src/references.cpp) and
[`code_walk.cpp`](../../../../src/code_walk.cpp).

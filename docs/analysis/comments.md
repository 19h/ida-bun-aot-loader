[← Reading a database](README.md) · [Names](names.md) · [Loader options](../reference/loader-options.md)

# Comments

Comments state what the code cannot show: the source position, the text behind a number, the
meaning of an offset. They are regular, non-repeatable comments, so you can edit or delete them.

## At instructions

A comment consists of parts in a fixed order, joined by ` | `. Each part has a topic that an
[option](../reference/loader-options.md#comment-topics) can turn off.

| Topic | Content | Example |
| --- | --- | --- |
| `source` | Position, and the text if the image has it | `flow.ts:3:59 JSON.parse(text)` |
| `property` | Property that is accessed | `.@nextPosition` |
| `argument` | Constant that is passed | `"gooseberry"`, `new {done, value}` |
| `call` | Target of the call, or what is inlined | `console.log` |
| `control` | Exceptions, suspension, cases | `catch for +0x1b..+0x20`, `case "walrus"` |
| `data` | Meaning of a memory operand or number | `StringConstant[4] "walrus"`, `captured count` |
| `note` | Everything else | `x must be a string` |

Lines and columns count from 1. The text comes from
[quoted sources](../specifications/bunaot/program-tables/modules.md) and exists only if the
program was built with them. Otherwise the comment has the position alone.

Property names use the notation of the language: `.name`, `["two words"]`, `[Symbol.iterator]`,
`.#private`. A name with `@` is private to the engine.

Two texts need care.

- `StringConstant[n]` is certain about the number, and the text follows from the image. Whether the
  instruction uses the number as a string constant is an inference. It is wrong on
  [some ARM64 images](README.md#known-limits).
- A source position belongs to a call or to an instruction that can fault. Instructions between two
  positions belong to neither.

A [direct call of a native function](README.md#calls-of-native-functions) has the name of the built-in, such as
`foo.ts:9:9 | console.log`. The name is left out if the source text already has it.

The loader cuts a comment of more than 1,020 bytes and ends it with `...`.

## At functions

The function comment has one statement per line.

```text
async body: async function load, flow.ts:5:1
catch without a value at +0x9c for +0x66..+0x7a
frame of 0x30 bytes, saves rbx r15, checks for a stack overflow
await at +0x5d, +0x75
fn 4, id 321 of 3, async body
handlers, which its pseudocode does not have: js_load__async__catch_9c
```

| Line | Meaning |
| --- | --- |
| First | Kind, name and position of the source function. A [role](../specifications/bunaot/functions.md#roles) stands in front of it |
| Second, maybe | The text of a short function |
| `2 parameters: x, y` | Parameters, `length` if it differs, and the number of captured variables |
| `inlined: …` | Functions whose code is part of this one |
| `catch at … for …` | Handler and the ranges it protects, from the start of the function |
| `frame of …` | Size, saved registers and stack check |
| `await at …`, `yield at …` | Suspension points |
| `never used, calls go to …` | Entry that exists for form only |
| `fn 4, id 321 of 3` | Row in `Functions`, `FunctionID`, `FunctionID` of the source function |

The last numbers connect a function to the [tables](../specifications/bunaot/functions.md#number-spaces)
and to the output of [`aot_dump`](../reference/aot-dump.md).

Comments of stubs describe the operation, the caller that the form is for, and the full
[key](../specifications/bunaot/machine/stubs.md#keys) if the name does not contain it.

## Lines between instructions

Protected ranges have lines of their own:

```text
             ; try { // catch at +0x4c
0x9c5ad31 call    stub_CallHostFunctionWithoutBoxedCall_n1; flow.ts:3:59 JSON.parse(text)
             ; } // try
```

A range starts and ends at call boundaries, because only calls and faults can raise an exception.
One `try` of the source can therefore have several ranges.

## In pseudocode

The decompiler shows a selection, so that a line has one short comment.

- At calls and jumps: all topics except `note`, joined by `, `.
- At other instructions: `property`, `data` and `case …` only.
- A source text of more than 60 characters is reduced to its last link: `.sort()` instead of
  `items.filter(…).map(…).sort()`.
- A string that the pseudocode shows as an enum member is not repeated.
- `goes on in NAME` marks a jump into another function, and `unreachable` a trap.

Pseudocode comments are attached to addresses. If you change a function so that no statement has
the address any more, Hex-Rays lists the comment as orphaned.

## In data

Each decoded row has a comment, except where the item type already says all. Program tables start
with a comment on their purpose and element size. The metadata is therefore searchable: look for
`module 3`, a class name or a file name with Alt+T in the segment `ProgramTables`.

[← Documentation home](../../README.md) · [Loader options](loader-options.md) · [Known limits](../analysis/README.md#known-limits)

# Messages

The loader writes to IDA's Output window, or to the log file with `-L`. Messages about an image start with
`Bun AOT image:`. [`aot_dump`](aot-dump.md) prints the same warnings as `warning` lines.

A warning means that one part of the result is missing or doubtful. The loader goes on with the others.
`N` and `M` stand for numbers.

## Loading

| Message | Meaning |
| --- | --- |
| `This executable contains a Bun AOT image. To load only that, start IDA with -Obun_aot:executable` | [Batch mode](../getting-started/loading.md#batch-mode) without the option. IDA goes on with its own loader |
| `option X means nothing` | Unknown [option word](loader-options.md), or a bad `base` |
| `The image does not fit behind X` | `base` is too high |
| `Cancelled` | Cancel was pressed. IDA stops loading |
| `Cannot analyze the image: …` | Unexpected failure. No database |

Reasons to reject an image, such as an unknown format version, are in
[Header](../specifications/bunaot/header.md#rejected-images).

## Summary

```text
Bun AOT image: format 8, code at 0x9C12000, 23 JavaScript functions, of which 23 have a name
Bun AOT image: 27252 comments, 18681 references, 7056 operands, 22 types of objects
Bun AOT image: a function decompiles to a JUMPOUT until the analysis has reached it. …
```

The last message always appears. [Decompiler](../analysis/README.md#decompiler) has the command it refers to.

## Engine tables

These say that the image is from an engine build that the loader has no matching names for.

| Message | Consequence |
| --- | --- |
| `the stubs are of an engine that this loader has no names for; regenerate src/aot_*.inc` | Stubs, runtime operations and thunks have no names. Numbers in code have no meaning |
| `the instance is that of an engine that this loader does not know, so its members have no names; regenerate src/aot_abi.inc` | `[r13+x]` stays a number |
| `the names of built-in functions are from another build of the engine; all N numbers in the image fit them` | Names are probably right. All checks passed |
| `built-in functions stay without names: the image is from an engine that numbers them differently` | No `builtin_…` names |
| `built-in functions stay without names: the image is from an unknown build of the engine and says too little about them` | The same. The image uses fewer than 150 built-ins, too few to test a list |

[Engine tables](../development/engine-tables.md) describes how to add a build.

## Image

| Message | Consequence |
| --- | --- |
| `cannot read the X: …` | Table or section `X` is damaged or has an unknown layout. Its results are missing |
| `N X make no sense, the first: …` | Rows of `X` were skipped |
| `N functions have no record` | Their kind and source function are unknown |
| `N functions have the FunctionID of another one` | Damaged image. Names get an additional number |
| `N of M functions are not numbered like those around them; it is not said where functions are` | No `… inside NAME`. Unnamed functions are named after the module |
| `cannot place the parts of the instance: …` | No meaning for string cells, statics and built-ins |
| `N regular expressions have code outside of the image` | They have no function |
| `the matchers of the regular expressions are not in order` | `re_…_match` can be missing |

## Runtime metadata

| Message | Consequence |
| --- | --- |
| `cannot read the side tables: …` | No handlers, `try` lines, frames or positions |
| `cannot read the side tables of N functions; the first is …` | The same for these functions |
| `cannot read the positions in the source: …` | No source positions |
| `cannot read the quoted sources: …` | Positions without text |
| `N of M call sites have no call in front of them` | Side tables and code disagree. Positions can be at wrong calls |
| `cannot read the instructions that can fault: …` | No comments at memory accesses that throw |
| `the jumps to handlers of slots do not fit the table of handlers` | No references from cache slots to handlers |
| `cannot tell where N generators go on` | No `yield at` for them |
| `N methods in the table of methods have no name` | Calls through the table have a number instead |
| `N of M methods in the table of methods have no place` | No references from calls to these methods |

`cannot read the table of methods: row 0 of its guards makes no sense` is expected for ARM64 images for macOS.
See [known limits](../analysis/README.md#known-limits).

## Code

| Message | Consequence |
| --- | --- |
| `functions go on behind N of M calls of stubs that should not return` | Stubs are recognized wrongly or not at all. A function can end too early |
| `the stubs have more code to follow than those of the compiler; prototypes can lack parameters` | An analysis limit was reached. Typical for ARM64 images of format 6 |
| `the stubs have more code to follow than those of the compiler; what they change is not known` | Values are not tracked across some calls. Comments are missing |
| `N registers of stubs hold numbers; what they are is not followed far` | Some numbers have no meaning |
| `N of M numbers of X in the code are out of range; there are no comments on them` | The numbers are probably not of the kind `X`, so none are commented |
| `N of M comparisons with small constants in the code are not with undefined, null, true or false; these constants stay numbers` | No `JSNull` and similar names |
| `N functions are too large to look for references in them` | More than 8 MB of code |
| `N of M places that make classes name none; names of classes are missing` | Classes have numbers |
| `cannot use all names that the code gives away: …` | Fewer function names |

## Database

| Message | Meaning |
| --- | --- |
| `N functions start with something that this IDA does not take for an instruction` | The decoder of this IDA version lacks an instruction, or a stub is only a trap |
| `N of M functions could not be created` | IDA refused their bounds |
| `N types of functions cannot be parsed, such as …` | These functions have no prototype |
| `N types of objects could not be created` | Members in instructions stay numbers |
| `N numbers behind calls are NOP in the database now, …` | Expected on ARM64. See [inline numbers](../specifications/bunaot/machine/literals.md#number-behind-the-call) |
| `There is no decompiler, or it is too old for names and comments from this loader` | No register names, comments or types of arguments on the stack in pseudocode. [Building](../getting-started/building.md#ida-93-and-later) explains the version limit |

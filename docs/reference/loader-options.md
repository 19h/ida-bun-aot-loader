[← Documentation home](../../README.md) · [Loading](../getting-started/loading.md) · [Messages](messages.md)

# Loader options

Options are words after `-Obun_aot:`, separated by commas and without spaces.

```sh
ida -Obun_aot:executable,no-source,base=0x200000000 program
```

They apply when the file is loaded. To change one later, load the file into a new database. A word that
means nothing is [reported](messages.md#loading) and ignored. The parser is
[`options.cpp`](../../src/options.cpp).

## Behavior

| Word | Effect |
| --- | --- |
| `executable` | Offers the loader for a whole executable and prefers it. [Needed in batch mode](../getting-started/loading.md#batch-mode) |
| `base=<hex>` | Loads the image at this address, a multiple of `0x1000`. `0x` is optional |
| `no-patches` | ARM64: leaves the [numbers behind calls](../specifications/bunaot/machine/literals.md#number-behind-the-call) in the code instead of `NOP`. The decompiler then ends a function there |

## Comment topics

| Word | Leaves out |
| --- | --- |
| `no-comments` | All topics below |
| `no-source` | Source positions and text |
| `no-property` | Property names |
| `no-argument` | Constants that are passed |
| `no-call` | Targets of calls, inlined functions |
| `no-control` | Exceptions, suspension, cases |
| `no-data` | Meaning of memory operands, and comments on metadata |
| `no-note` | Other remarks |

[Comments](../analysis/comments.md#at-instructions) has an example of each. Function comments are not a topic
and always stay.

## Groups

| Word | Leaves out |
| --- | --- |
| `no-pseudocode` | Comments in the decompiler |
| `no-handlers` | [Functions for exception handlers](../analysis/README.md#exception-handlers) |
| `no-lines` | `try {` and `} // try` |
| `no-operands` | Struct members and enum members in instructions |
| `no-types` | [Structures of object layouts](../analysis/types.md#object-structures). Engine types and enums stay |
| `no-prototypes` | Function prototypes, and in the decompiler the type of arguments on the stack |
| `no-registers` | Names of the engine registers in the decompiler |
| `no-references` | References that the loader adds |
| `no-folders` | Folders in the function list |
| `no-strings` | String literals in the text sections |

## Combinations

| Purpose | Words |
| --- | --- |
| Compare two builds, where positions and numbers differ | `no-source,no-data` |
| Smallest database | `no-comments,no-pseudocode,no-lines,no-references,no-types` |
| Find a problem in the loader | One group at a time |

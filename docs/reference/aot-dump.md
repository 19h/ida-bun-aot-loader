[← Documentation home](../../README.md) · [Building](../getting-started/building.md) · [BUNAOT01](../specifications/bunaot/README.md)

# aot_dump

`aot_dump` runs the analysis of the loader without IDA and prints the result. It reads the same files:
an image, or an ELF, PE or Mach-O executable that contains one. The build puts it next to the loader.

```text
usage: aot_dump <file> [--items] [--notes] [--tables] [--exits] [--string-constants] [--extract <output>]
```

| Option | Adds |
| --- | --- |
| None | [Summary](#summary) |
| `--items` | [Functions, stubs and other code](#items) |
| `--notes` | [Comments, names, references, data, operands, types](#notes) |
| `--tables` | Offset and count of each program table |
| `--string-constants` | [String constants](#string-constants) |
| `--exits` | Jumps out of functions |
| `--extract <output>` | Writes the image to a new file and does nothing else |

| Exit code | Meaning |
| ---: | --- |
| 0 | Done |
| 1 | The file cannot be read, has no image, or the image is rejected. The reason is on standard error |
| 2 | Wrong arguments |

Time for each step goes to standard error, so standard output is the same for each run and two versions of the
loader can be compared with `diff`.

## Extracting an image

```sh
aot_dump program --extract program.bin
```

The output must not exist yet. The extracted image loads in IDA without the
[`executable`](loader-options.md#behavior) option. Its container address is lost, so an image
of format 10 loads at `0x100000000` instead.

## Output

Each line starts with the kind of record. Offsets come in two forms:

| Form | Counts from |
| --- | --- |
| `0x48840` | Start of the code |
| `@410` | Start of the image, in metadata |

`region`, `address`, `code_start` and the second number of `first_function` are addresses. `table` lines have image
offsets.

### Summary

```text
container ELF at 0x42f2000
format 8
address 0x9bae000
code_offset 0x64000
code_start 0x9c12000
first_function 0x48840 0x9c5a840
function 23 named 23 noreturn 0 prototypes 23
stub 1394 named 1394 noreturn 44 prototypes 1380
...
region stubs                0x9c12000 0x9c5a840 rx
```

The container is `image`, `ELF`, `PE`, `Mach-O`, `program` or `scan`. [Container](../specifications/bunaot/container.md)
explains them. `warning` lines are the [messages](messages.md) that IDA would show.

### Items

```text
item function 4 0x4536a 0x45420 js_label__slow body for arguments of unexpected types: …
```

| Record | Fields |
| --- | --- |
| `item` | Kind, number, start, end, name or `-`, comment with a vertical bar for each line break |
| `prototype` | Start, C declaration with the name `f` |
| `undeclared` | Start of a stub, registers that its code takes from the caller and its prototype does not have |
| `folder` | Start, folder |
| `noreturn` | Start |
| `tail` | Start, end, function that the piece belongs to |
| `number` | Place of a number behind a call (ARM64) |
| `hidden` | Instruction that no other one leads to |
| `entry` | Start, module path |
| `exit` | From, to, `unreachable` |

The kind is `function`, `stub`, `thunk`, `regexp`, `ffi`, `wasm`, `handler` or `part`. End 0 means that nothing
states the end.

### Notes

```text
comment 0x44b41 StringConstant[2] "quince jelly"
name 0x4c020 double_1_25
reference @410 0x48840 data
operand 0x3 1 member AOTInstance 0
```

| Record | Fields |
| --- | --- |
| `comment`, `line` | Place, text |
| `pseudocode` | Function, place, text |
| `name` | Place, name |
| `reference` | From, to, `call`, `jump` or `data` |
| `data` | Place, type, count |
| `stack_array` | Function, offset from the lowest place of its frame, count: arguments of a native function |
| `operand` | Place, operand number, `member`, `constant` or `callee`, type, delta |
| `type` | Name, size, comment. A line for each member follows, indented |
| `enum` | Name, size. A line for each value follows, indented |
| `declaration` | C declarations on the next lines |

`--notes` prints more than 17 million lines for a program with 326,000 functions. Pipe it through `grep`.

### String constants

```text
constant 1 word 0x1c714 placed latin1 0x1a8b9 6 "failed"
```

The fields are the number, the image offset of its word, the storage, the encoding, the image offset and
size of the text, and the text. A text that is not stored as plain bytes has no encoding and offset.

## Examples

```sh
aot_dump program                                    # what is it
aot_dump program --items | grep ' js_.*login'       # functions by name
aot_dump program --notes | grep '^comment 0x.*"api_key"'
aot_dump program --string-constants | cut -d'"' -f2-
```

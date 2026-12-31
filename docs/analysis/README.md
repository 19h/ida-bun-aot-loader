[← Documentation home](../../README.md) · [Loading](../getting-started/loading.md) · [BUNAOT01](../specifications/bunaot/README.md)

# Reading a database

The loader writes what the image states before IDA starts its own analysis. Functions,
prototypes, names and references are therefore there at once, and autoanalysis adds
instructions and stack frames.

- [Names and folders](names.md)
- [Comments](comments.md)
- [Types and operands](types.md)

## Where to start

- **Entry points** (Ctrl+E) are the modules that the program starts with.
- **The function list** has a folder for each source file, if the image has its path.
- **References to a string** lead to its uses. Search for the text in the comments or go to
  `strconst_…`.
- **`js_…__entry`** checks arguments and calls `js_…`. Read the one without a suffix first.
- **`js_…__catch_…`** is an exception handler. The function comment lists all of them.

## Segments

Each section of the image and each [part of the code](../specifications/bunaot/code.md) is a
segment. The segment comment states its range and purpose:

```text
0x0..0x250 (592 bytes): Bun AOT image header, format 8, x86-64, linked at 0x9BAE000
0x64000..0xAC840 (297024 bytes): shared stubs and thunks
```

| Segment | Class | Content |
| --- | --- | --- |
| `header`, `Functions` … `InlinedStrings` | `CONST` | [Metadata](../specifications/bunaot/header.md#sections) with typed data items |
| `stubs` | `CODE` | Stubs and thunks |
| `functions` | `CODE` | JavaScript functions |
| `regexp`, `wasm`, `ffi` | `CODE` | Regular expressions, WebAssembly, native calls |
| `constants`, `code_rodata`, `code_tail` | `CONST` | Data of the code |

There is no segment for the [instance](../specifications/bunaot/machine/instance.md). It exists only at
run time, so `[r13+x]` has a type but no address.

## Functions

| Kind | Flags in IDA |
| --- | --- |
| JavaScript function | |
| Stub, thunk, regular expression, FFI, WebAssembly | Library function |
| Function that is only a jump | Thunk |
| Function that never returns, as the traps behind its calls show | Does not return |
| [Exception handler](#exception-handlers) | See [known limits](#known-limits) |

IDA's own search for functions that never return is off. The [traps](../specifications/bunaot/code.md#padding-and-traps)
are more reliable, and IDA would misjudge async functions that always throw.

### Exception handlers

Nothing in the code leads to a handler, so a decompiler would drop it. The loader makes each
handler a function of its own. It runs in the frame of its function, and `frame` in the
pseudocode is that frame pointer.

```text
js_parse
  function parse, flow.ts:3:1
  catch at +0x4c for +0x1b..+0x20
  handlers, which its pseudocode does not have: js_parse__catch_4c
```

The option [`no-handlers`](../reference/loader-options.md#groups) keeps handlers in their functions.
Other separate pieces are called [`__inner`](names.md#suffixes).

## References

| From | To | Kind |
| --- | --- | --- |
| Call through the instance | Function | Call |
| Call of a method of unknown class | Each method that it can reach | Call |
| Instruction with the number of a string constant | Row of `StringConstants` | Data |
| Row of a table | Function, string or row that it names | Data |
| Access to a function object | The function | Data |
| Call that can throw | Its exception handler | Data |
| Jump through a cache slot | Each handler | Jump |
| Last instruction of a stub that runs into the next one | The next stub | Jump |

IDA finds direct calls itself. The loader adds only what needs the metadata.

## Decompiler

The loader sets `__usercall` prototypes, names the engine registers and copies the useful
comments to the pseudocode.

- `inst` is the [instance](../specifications/bunaot/machine/instance.md), so members read as
  `ADJ(inst)->notCellMask`.
- `cage` is the base of cell references. `*(_DWORD *)(x + 16)` with `8 * … + cage` is a reference to a
  cell.
- [Boxed constants](../specifications/bunaot/machine/README.md#boxed-values) appear as members of the
  enum `JSValue`, for example `JSNull` or `JSInt_minus_200`.

### Calls of native functions

Compiled code calls the C function behind `console.log` and others with
[one stub](../specifications/bunaot/machine/stubs.md#direct-calls). The arguments are an array on the stack. For
`console.log(-200)` the pseudocode is:

```c
globalObject = ADJ(inst)->globalObject;
arguments = JSInt_minus_200;
v3 = builtin_console_log();
v4 = stub_CallDirectFunction_WithHostFrame(v3, JSUndefined, &arguments, 1u, globalObject, native_console_log);
```

| Parameter | Meaning |
| --- | --- |
| `callee` | The function object, here from `builtin_console_log()` |
| `thisValue` | `this` |
| `arguments`, `argumentCount` | The boxed arguments. With two or more, `arguments` is an array |
| `globalObject` | The global object |
| `functionOffset` | The C function, as an [enum](types.md#numbers-as-enums) |

### The plugin

`bun_aot_hexrays` is installed with the loader. It tells the decompiler that the lower half of `cage` is
[0](../specifications/bunaot/machine/README.md#cell-references), so that a constant reads as one:

| Without the plugin | With it |
| --- | --- |
| `(unsigned int)cage + JSUndefined` | `JSUndefined` |
| `(int)cage + 1` | `1u` |

It is only active in databases of this loader, has no menu item, and does not change the database.

### Before autoanalysis

Before autoanalysis reaches a function, it can decompile to a `JUMPOUT`. To analyze only the one at
the cursor, run in Python:

```python
f = ida_funcs.get_func(here())
ida_auto.plan_and_wait(f.start_ea, f.end_ea)
```

## Rebasing

Rebase the whole program with Edit → Segments → Rebase program. The loader corrects the pointers in
the metadata. Moving a single segment does not do that.

## Known limits

- **ARM64 images of format 6 have few stub names.** There are
  [no fingerprints](../specifications/bunaot/machine/stubs.md#stubs-without-a-key) for that engine. In
  Claude Code 2.1.358 for Linux ARM64, 999 of 126,511 stubs have a name, against 7,287 of 7,301 on
  x86-64. The loader finds no thunks, about a third of the string constants in code, and fewer
  references. Format 7 has no fingerprints for either processor.
- **ARM64 images for macOS and Windows get wrong string comments.** The loader assumes the
  [64 KB pages](../specifications/bunaot/machine/instance.md#page-size) of Linux. In Claude Code 2.1.358 for
  macOS, about 51,800 instructions have a `StringConstant` comment. With the right page size there are
  about 35,000. Check a surprising string against the code around it. The table of methods is lost as well.
- **Handler functions have the wrong flags.** `__catch_` functions have none, and `__finally_` functions are
  marked as catch handlers. The names and comments are correct.
- **Some rows have a misleading comment.** See
  [these tables](../specifications/bunaot/program-tables/objects.md#tables-with-a-misleading-comment).
- **Some stubs read registers that their prototype does not have.** The decompiler can then drop what the caller puts
  there. Most are handlers of cache slots and calls of unknown functions. [`aot_dump --items`](../reference/aot-dump.md#items)
  lists them as `undeclared`, 245 of 1,186 stubs in a program of one line.
- **Three forms of `CallDirectFunction` show only `functionOffset`.** For `WithFrame`, `Leaf` and `LeafReturningNumber`,
  the other arguments depend on the C function.
- **A double as an argument stays a number**, such as `0x4006000000000000LL` for 2.5. The bits alone do not prove that it is
  a boxed value.
- **Other plugins can hide `JSInt_…`.** One that evaluates constants itself, for example against obfuscation, leaves
  `0xFFFE0000FFFFFF38LL`.
- **Numbers that only exist at run time have no name.** Examples are the entries of caches and the
  contents of the statics.
- **WebAssembly support is not tested** with an image that has a module.

[Verification](../verification.md) has the origin of the numbers.

[← Documentation home](../../README.md) · [New format version](new-format-version.md) · [Contributing](../../CONTRIBUTING.md)

# Engine tables

An image refers to stubs, runtime operations, instance members and built-ins by number. The names come from the engine
and are in generated files.

| File in `src/` | Content | Generator in `tools/` | Input |
| --- | --- | --- | --- |
| `aot_tables.inc` | Stub families, forms, runtime entries, program tables | `gen_tables.py` | WebKit sources |
| `aot_stubs.inc` | Registers and signatures of stubs | `gen_tables.py --stubs` | WebKit sources, `stub_descriptions.txt` |
| `aot_operations.inc` | Signatures of runtime operations | `gen_tables.py --operations` | WebKit sources |
| `aot_abi.inc` | Instance layouts, records, constants | `gen_abi.py` | WebKit sources, `aot_types.h` |
| `aot_builtins.inc` | Built-in functions and objects | `gen_builtins.py` | Executables |
| `aot_stub_names.inc` | Stub fingerprints | `gen_stub_names.py` | Images with maps |

Do not edit these files. Change the generator or its input, and commit both.

The format version does not identify the engine. Enumerators move whenever a stub or an operation is added. Every
table is therefore tested against the image before it gives a name. The tests are described with
[stubs](../specifications/bunaot/machine/stubs.md#choosing-the-names) and the
[instance](../specifications/bunaot/machine/instance.md#identifying-the-layout).

## From sources

The commits of the tables in the repository are in the header of each generator and in
[Sources](../specifications/bunaot/sources.md#engine-source). Regenerate with all versions in one command, because a file
contains only what the command names.

```sh
tools/gen_tables.py --stubs src/aot_stubs.inc --operations src/aot_operations.inc \
    6=$V6/Source/JavaScriptCore/aot 7=$V7/Source/JavaScriptCore/aot \
    8=$V8/Source/JavaScriptCore/aot 10=$V10/Source/JavaScriptCore/aot > tables.inc
mv tables.inc src/aot_tables.inc

tools/gen_abi.py 6=$V6/Source/JavaScriptCore 7=$V7/Source/JavaScriptCore \
    8=$V8/Source/JavaScriptCore 8=$V8B/Source/JavaScriptCore \
    10=$V10/Source/JavaScriptCore > abi.inc
mv abi.inc src/aot_abi.inc
```

`V6` to `V10` are checkouts of oven-sh/WebKit. `V8B` is commit `98ba5155977261a0fdb17431816ab17b7fff031b`, which differs from
`V8` in the list of link-time constants.

| Generator | Needs |
| --- | --- |
| `gen_tables.py` | `cpp` or `$CPP` |
| `gen_tables.py --stubs` | GCC with C++23 or `$GXX`, about 30 s for each version |
| `gen_abi.py` | `clang++` or `$CLANG`, and `cpp` |

Format 9 has no entry of its own. `gen_tables.py` repeats the tables of format 8 for it.

## Built-ins

The numbers of built-ins are made when the engine is built, so they are not in its sources. `gen_builtins.py` finds the list in an
executable by its structure.

```sh
tools/gen_builtins.py 6=<executable> 8=<executable> > builtins.inc
mv builtins.inc src/aot_builtins.inc
```

An executable is `bun` itself or a compiled program, for any processor. Several executables of one version must have the same list.

## Fingerprints

Fingerprints come from images whose stubs are known. The compiler writes a map if `BUN_JSC_aotMapFilePath` names a file:

```sh
BUN_JSC_aotMapFilePath=app.map bun build --compile --aot --outfile app app.ts
aot_dump app --extract app.bin
tools/gen_stub_names.py $V8/Source/JavaScriptCore/aot src/aot_stub_names.inc app.bin=app.map > names.inc
mv names.inc src/aot_stub_names.inc
```

- Use several large programs of different kinds. An image contains only the stubs that its program needs.
- For ARM64, build with an ARM64 Bun, on such a machine or in an [emulator](../../CONTRIBUTING.md#tests). Bun 1.5.0 refuses
  `--target` for another platform: `--aot can't cross-compile`.
- Rows for builds without an image in the command are taken over from the present file.
- The rows of format 6 cannot be generated again. They come from a comparison of one image with the sources.
- The generator needs the Python package `capstone`.

There are no rows for format 6 on ARM64 and for format 7. This is the main
[gap in stub names](../analysis/README.md#known-limits).

## After regenerating

1. Build, and run the [tests](../../CONTRIBUTING.md#tests).
2. Run `aot_dump` on an image of each version. The number of named stubs must not fall, and there must be no new `warning`.
3. Compare `aot_dump --items` before and after. A name that changes for an old version is an error.
4. Update the commits in the generator header and in [Sources](../specifications/bunaot/sources.md).

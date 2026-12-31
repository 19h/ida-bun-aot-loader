[← Documentation home](../../README.md) · [Building](building.md) · [Reading a database](../analysis/README.md)

# Loading

The loader accepts an executable from `bun build --compile --aot`, the [payload](../specifications/bunaot/container.md)
in it, or an extracted image. It does not run the file.

## In the dialog

1. Open the executable in IDA.
2. Select **Bun AOT image (JavaScriptCore)**. IDA preselects its own ELF, PE or Mach-O loader.
3. Keep the processor that is proposed.

The database then contains the compiled program and nothing else. The Bun runtime, JavaScriptCore and native modules are in
the rest of the executable. To see both, load the executable with IDA's own loader into a second database.

An extracted image has the loader as first choice.

If the loader is not offered, the file has no image, or its header is rejected. The Output window has the reason
in the second case. Run [`aot_dump`](../reference/aot-dump.md) on the file to check without IDA. A program that was compiled without
`--aot` contains source or bytecode instead of an image.

## Batch mode

In batch mode an executable needs the option `executable`:

```sh
idat -A -c -Sscript.py -Lload.log -Obun_aot:executable program
```

Without it, IDA uses its own loader and the log has a
[message](../reference/messages.md#loading). An extracted image needs no option:

```sh
aot_dump program --extract program.bin
idat -A -c -Sscript.py -Lload.log program.bin
```

The script runs when the loader is done. If it needs only what the loader writes, do not call `auto_wait()`:

```python
# idat -A -c -Snames.py -Obun_aot:executable program
import idautils, ida_name, ida_pro

for start in idautils.Functions():
    print(hex(start), ida_name.get_name(start))
ida_pro.qexit(0)
```

`-B` instead of a script waits for the whole autoanalysis and also writes a listing (`.asm`), which is very large for a large
program.

All [option words](../reference/loader-options.md) work in both modes.

## Address

The first that exists is used:

1. The option `base=<hex>`
2. The address in the header, in formats 6 to 9
3. The address of the payload in the executable
4. `0x100000000`

Addresses are therefore those of a running process, if the executable is not relocated.
Format 10 is position-independent and has no address of its own.

## Time and size

For a program with 326,000 functions, the analysis takes about half a minute and 3 GB of memory. Writing the database comes on
top, and its files need well over 1 GB of disk space while they are open. IDA's autoanalysis then takes about
[half an hour](../verification.md#performance). Names, prototypes, comments and references are there before it starts, so you can
work while it runs.

To speed up the first look:

- Turn off autoanalysis (Options → General → Analysis) and [analyze single functions](../analysis/README.md#decompiler).
- Leave groups out, for example `-Obun_aot:no-references,no-types`.

## Problems

| Symptom | Cause |
| --- | --- |
| Loader is not in the dialog | Wrong [install directory](building.md), or the file has no image |
| Batch mode loads the whole ELF | Option `executable` is missing |
| `image format version N is not supported` | The image is from a newer Bun. See [New format version](../development/new-format-version.md) |
| Stubs are called `sub_…` | [No fingerprints](../specifications/bunaot/machine/stubs.md#stubs-without-a-key), or an [unknown engine](../reference/messages.md#engine-tables) |
| Function ends in `JUMPOUT` | Autoanalysis has not reached it |
| Strings make no sense on ARM64 | [Page size](../analysis/README.md#known-limits) |
| Functions are named by number only | The image has no names, for example because it is obfuscated |
| No pseudocode comments | [Decompiler version](building.md#ida-93-and-later) |
| Pseudocode has `(unsigned int)cage + …` | [The plugin](../analysis/README.md#the-plugin) is not installed |
| An update of the loader changes nothing | The database is older. Load the program again |

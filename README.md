<h1 align="center">Bun AOT images for IDA Pro</h1>

<p align="center">
  A native C++23 loader for programs that <code>bun build --compile --aot</code> turned
  into x86-64 or ARM64 machine code. It opens the executable, names the JavaScript
  functions, and shows source positions, strings, classes and exception handlers in
  the disassembly and in the decompiler.
</p>

## Load a program

Build with CMake 3.25+, a C++23 compiler and the [IDA SDK](https://github.com/HexRaysSA/ida-sdk) 9.3 or later.

```sh
export IDASDK="$HOME/ida-sdk"
make
make install
```

Restart IDA, open the executable and select **Bun AOT image (JavaScriptCore)**. In batch mode, name the loader:

```sh
idat -A -c -Sscript.py -Lload.log -Obun_aot:executable program
```

The database opens at the entry point of the main module. Names, prototypes and comments are there before autoanalysis
starts. See [Building](docs/getting-started/building.md) for Windows, macOS and IDA 9.3, and
[Loading](docs/getting-started/loading.md) for addresses, scripts and problems.

## What IDA shows

```ts
function parse(text: string): unknown {
  try { return JSON.parse(text); }
  catch (error) { console.error("bad json", (error as Error).message); return null; }
}
```

```text
; function parse, flow.ts:3:1
; catch at +0x4c for +0x1b..+0x20
js_parse:
  ...
  ; try { // catch at +0x4c
  call    stub_CallHostFunctionWithoutBoxedCall_n1; flow.ts:3:59 JSON.parse(text)
  ; } // try
  test    [r13+AOTInstance.notCellMask], rax

js_parse__catch_4c:
  ...
  mov     ecx, 3; constant
  call    stub_CreateConstant_String_rcx; StringConstant[3] "bad json"
```

| In the image | In IDA | Page |
| --- | --- | --- |
| Function tables, modules, classes | `js_…` names, folders by source file | [Names](docs/analysis/names.md) |
| Positions, literals, side tables | Comments, `try` lines, handler functions | [Comments](docs/analysis/comments.md) |
| Object layouts, closure words, stub keys | Structures, enums, `__usercall` prototypes | [Types](docs/analysis/types.md) |

## Supported images

| Format | Example | Evidence |
| ---: | --- | --- |
| 6 | Claude Code 2.1.358 | Released programs. On ARM64, most stubs have no names |
| 7 | — | Converted images only |
| 8 | Bun 1.5.0 | Compiled programs, integration tests |
| 9 | — | Engine source only |
| 10 | Preview build of Bun | Compiled programs, converted images |

Containers are ELF, PE, Mach-O and extracted images. Read the [known limits](docs/analysis/README.md#known-limits)
before you rely on string comments in an ARM64 image for macOS or Windows.

## Documentation

- Getting started: [Building](docs/getting-started/building.md) · [Loading](docs/getting-started/loading.md)
- [Reading a database](docs/analysis/README.md): segments, functions, references, decompiler, known limits
  - [Names and folders](docs/analysis/names.md) · [Comments](docs/analysis/comments.md) · [Types and operands](docs/analysis/types.md)
- Reference: [Loader options](docs/reference/loader-options.md) · [aot_dump](docs/reference/aot-dump.md) · [Messages](docs/reference/messages.md)
- [BUNAOT01 image format](docs/specifications/bunaot/README.md), versions 6 to 10
  - [Container](docs/specifications/bunaot/container.md) · [Header](docs/specifications/bunaot/header.md) · [Strings and property keys](docs/specifications/bunaot/strings.md) · [Functions](docs/specifications/bunaot/functions.md)
  - [Program tables](docs/specifications/bunaot/program-tables/README.md): [objects](docs/specifications/bunaot/program-tables/objects.md) · [functions](docs/specifications/bunaot/program-tables/functions.md) · [statics and operations](docs/specifications/bunaot/program-tables/statics-and-operations.md) · [modules](docs/specifications/bunaot/program-tables/modules.md)
  - [Runtime metadata](docs/specifications/bunaot/runtime-metadata/README.md): [side tables](docs/specifications/bunaot/runtime-metadata/side-tables.md) · [fault sites](docs/specifications/bunaot/runtime-metadata/fault-sites.md) · [positions](docs/specifications/bunaot/runtime-metadata/positions.md) · [frames](docs/specifications/bunaot/runtime-metadata/frames-and-coroutines.md) · [dispatch](docs/specifications/bunaot/runtime-metadata/dispatch.md)
  - [Machine model](docs/specifications/bunaot/machine/README.md): [instance](docs/specifications/bunaot/machine/instance.md) · [stubs](docs/specifications/bunaot/machine/stubs.md) · [literals in code](docs/specifications/bunaot/machine/literals.md)
  - [Code regions](docs/specifications/bunaot/code.md) · [Regular expressions](docs/specifications/bunaot/regexps.md) · [Sources and open questions](docs/specifications/bunaot/sources.md)
- [Contributing](CONTRIBUTING.md): [engine tables](docs/development/engine-tables.md) · [new format version](docs/development/new-format-version.md) · [verification](docs/verification.md)

The loader analyzes code that was compiled ahead of time. JavaScript source, bytecode and the Bun runtime in the same executable
are outside its scope.

## License

The loader and its documentation are licensed under the [MIT License](LICENSE).
See [Third-party notices](THIRD_PARTY_NOTICES.md) for attribution and applicable terms.

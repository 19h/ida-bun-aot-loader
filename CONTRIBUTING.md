[← Documentation home](README.md) · [Building](docs/getting-started/building.md) · [Verification](docs/verification.md)

# Contributing

## Build boundaries

`aot_image` is a static library with the parser and the whole analysis. It depends on the standard library only and does not
include an SDK header. The module `bun_aot` turns its result into a database. `aot_dump` prints the same result.

A change to the analysis can therefore be tested without IDA. Keep it that way: offsets in the library count from the start of
the image or of the code, and only `src/database.cpp` adds the base.

The plugin `bun_aot_hexrays` does not use the library. IDA unloads a loader when the database is made, so what the decompiler has
to be told later needs a plugin. Put there only what no type or prototype can say: a database must be readable without it.

```text
file ─ find_image ─ Image ─ Analysis ─┬─ database.cpp, decompiler.cpp   IDA
                                      └─ aot_dump.cpp                   text
```

## Source map

| Files in `src/` | Task |
| --- | --- |
| `find_image`, `aot_image`, `packed_numbers`, `prefix_code` | Container, header, strings, tables |
| `modules`, `objects`, `functions`, `function_names`, `source_text` | Model of the program |
| `side_table_reader`, `side_tables`, `fault_sites`, `source_positions`, `runtime_maps`, `suspensions`, `method_table` | Runtime metadata |
| `x86`, `arm64`, `code_walk`, `control_flow`, `register_use`, `register_effects` | Decoding and value tracking |
| `shared_code`, `shared_reader`, `stub_*`, `engine`, `engine_instance`, `instance`, `builtins` | Stubs and engine tables |
| `references`, `reference_*`, `compared_texts`, `constants`, `numbers`, `operation_data`, `regexp*` | Meaning of numbers in code |
| `types`, `object_types`, `parameters`, `function_texts`, `section_notes`, `pseudocode`, `code_parts` | What the user sees |
| `analysis`, `annotations` | Order of the steps, and the result |
| `loader`, `database`, `database_types`, `decompiler`, `options` | IDA |
| `hexrays_plugin` | The plugin. `format_name` is how it recognizes a database of the loader |
| `*.inc` | [Generated](docs/development/engine-tables.md) |

`literals.cpp` is the first version of the literal analysis. It is not part of the build.

## Rules

- **The input is not trusted.** Check each read against the size of its section. Do not allocate by a count that was not
  compared with the bytes that are there.
- **An error stays local.** A damaged header rejects the image. A damaged table becomes a warning, and the rest is still shown.
- **A name must be proven or absent.** Test tables against the image, and leave out what does not fit.
- **The result is deterministic.** Work runs on several threads, but the output must not depend on their order.
- **One binary for all versions of IDA.** `add_segm_ex` and `add_func_ex` are deprecated in later SDKs. Their
  replacements do not exist in 9.3.

Five properties of IDA that explain the order in `database.cpp`:

1. `add_func_ex` refuses an explicit end if no instruction exists at the start.
2. A stub without a known end can run into the next function, so that one must exist first. A run of such stubs is created from
   the last to the first.
3. Inserting a name or a function moves all later ones, so both are created in ascending order as far as possible.
4. `create_insn` removes a function that starts right behind the instruction, with its name. So the first instructions of all
   functions exist before any function, and the last ones of stubs that run into the next.
5. Autoanalysis removes a function that only the instruction in front of it leads to, unless it has a reference.

## Tests

```sh
make
ctest --test-dir build --output-on-failure
```

This runs `constants`, the unit tests without IDA. The integration tests need IDA with IDAPython, Python 3 and Bun 1.5.0:

```sh
cmake -S . -B build -DIDASDK="$IDASDK" \
    -DBUNAOT_TEST_IDAT=/path/to/idat -DBUNAOT_TEST_BUN=/path/to/bun
cmake --build build --parallel
ctest --test-dir build --output-on-failure -j4
```

| Test | Checks |
| --- | --- |
| `constants` | Parser, tables, options and constants, with synthetic images |
| `texts`, `loop` | Function bounds, names, string constants and references in IDA, before and after autoanalysis |
| `direct` | The same, and calls of native functions in the pseudocode with the plugin. Needs IDA 9.4 and a decompiler for that |
| `formats` | The same example converted to formats 7 and 10 |

The tests compile their programs with Bun, and use a temporary loader directory and database. Each has a limit of 240 seconds.

`BUNAOT_TEST_BUN` is a CMake list, so it can name an emulator. This tests ARM64 code on x86-64:

```sh
-DBUNAOT_TEST_BUN='qemu-aarch64;-L;/usr/aarch64-linux-gnu;/path/to/arm64/bun'
```

For a change to the analysis, also compare the output for a large program:

```sh
aot_dump program --items --notes > before.txt      # then change, build, and write after.txt
diff before.txt after.txt | head
```

## Documentation

- The [root README](README.md) is the only index of all pages. A `README.md` below `docs/` lists its section.
- Each fact has one page. Others link to it.
- The [specification](docs/specifications/bunaot/README.md) describes the file, [analysis](docs/analysis/README.md) what
  IDA shows.
- State for each layout whether it is decoded, bounds-checked or typed only.
- Put measurements in [Verification](docs/verification.md) with commit, image and IDA version.

A change to an option, a message, a name or a layout needs its page in the same commit.

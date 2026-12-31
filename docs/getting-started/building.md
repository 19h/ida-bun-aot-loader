[← Documentation home](../../README.md) · [Loading](loading.md) · [Contributing](../../CONTRIBUTING.md)

# Building

| Requirement | Version |
| --- | --- |
| [IDA SDK](https://github.com/HexRaysSA/ida-sdk) | 9.3 or later |
| CMake | 3.25 or later |
| C++ compiler | C++23 with `<expected>`, `<format>` and `std::ios::noreplace` |

`IDASDK` names the SDK, or a checkout of its repository with the SDK in `src/`.

```sh
export IDASDK="$HOME/ida-sdk"
make
make install
```

`make install` copies the loader and a [plugin for the decompiler](../analysis/README.md#the-plugin) to the user directory of IDA:

| Host | Directory | Files |
| --- | --- | --- |
| Linux | `~/.idapro` | `loaders/bun_aot.so`, `plugins/bun_aot_hexrays.so` |
| macOS | `~/.idapro` | `loaders/bun_aot.dylib`, `plugins/bun_aot_hexrays.dylib` |
| Windows | `%APPDATA%\Hex-Rays\IDA Pro` | `loaders\bun_aot.dll`, `plugins\bun_aot_hexrays.dll` |

Restart IDA afterwards. To remove them, delete the files. The loader works without the plugin.

A database keeps what the loader wrote when it was made. After an update, load the program again.

## Variables

| Variable of `make` | Default |
| --- | --- |
| `IDAHOMEDIR` | User directory of IDA |
| `BUILD_DIR` | `build` |
| `CONFIG` | `Release` |
| `CMAKE` | `cmake` |

If you use `$IDAUSR`, set `IDAHOMEDIR` to one of its directories. `make clean` removes `BUILD_DIR`.

## CMake

```sh
cmake -S . -B build -DIDASDK=/path/to/ida-sdk -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release --parallel
cmake --install build --config Release --prefix "$HOME/.idapro"
```

On Windows, run this in a developer prompt and use `"%APPDATA%\Hex-Rays\IDA Pro"` as the prefix. Builds on Windows
and macOS are configured but [not verified](../verification.md#not-verified).

| Target | Result |
| --- | --- |
| `bun_aot` | The loader |
| `bun_aot_hexrays` | The plugin for the decompiler |
| `aot_dump` | [Command-line tool](../reference/aot-dump.md) |
| `aot_image` | Static library with the analysis, without IDA |
| `test_constants` | [Unit tests](../../CONTRIBUTING.md#tests) |

## IDA 9.3 and later

The loader uses only functions that exist in 9.3 and in later versions, so one source builds against each SDK.
A binary built with the 9.3 SDK also loads in later versions.

The decompiler is stricter: it refuses a client that was built with a newer SDK. With such a build, IDA 9.3
loads the image but has [no names and comments in pseudocode](../reference/messages.md#database), and the plugin stays
inactive. Build with the SDK of the oldest IDA that you use.

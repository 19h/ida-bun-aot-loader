[← Documentation home](../README.md) · [Known limits](analysis/README.md#known-limits) · [Contributing](../CONTRIBUTING.md)

# Verification

Each result names the commit of the loader, the image and the IDA version. A result says nothing about later commits.
Unless stated otherwise, the host was Linux x86-64.

## Images

| Name | Format | Origin |
| --- | --- | --- |
| Sample | 6 | x86-64, 231,981,056 bytes, 326,303 functions |
| Claude Code 2.1.358 | 6 | Linux x86-64, Linux ARM64, macOS ARM64, Windows x86-64 |
| `texts.ts`, `loop.ts` | 8 | [`tests/`](../tests), compiled with Bun 1.5.0 for Linux x86-64 and ARM64 |
| `direct.ts` | 8 | The same directory and Bun, for Linux x86-64 only |
| `texts.ts`, `loop.ts` | 10 | The first two, compiled with a [preview build of Bun](https://github.com/oven-sh/bun/pull/51583), `e82bb3811` |
| Converted | 7, 10 | Format 8 of `texts.ts`, converted by [`tests/formats.py`](../tests/formats.py) |

## Current state

Commit `1167853`, 2026-12-30.

| Check | Result |
| --- | --- |
| Release build with Clang, SDK 9.4 | No warnings |
| `constants` | Passed |
| `texts`, `loop`, IDA 9.6, Bun 1.5.0 x86-64 | Passed in 33 s and 59 s |
| `formats`, IDA 9.6 | Passed in 71 s. An earlier run on a busy host exceeded the limit of 240 s |
| Extracted image and whole executable in IDA 9.6 | Same functions, names and addresses |
| ARM64 builds of three small programs, `aot_dump` | The same string constants at as many places as on x86-64 |

### Calls of native functions

The change after `fcdb234` that adds their arguments to the pseudocode, 2026-12-31. IDA 9.6, Bun 1.5.0, x86-64.

| Check | Result |
| --- | --- |
| `constants`, `texts`, `loop`, `direct`, `formats` | Passed |
| Stubs in the database after autoanalysis, four small programs | All present. At `fcdb234`, 52 of 1,411 functions of `loop.ts` were missing or had lost their name after loading |
| All functions decompiled, a program of one line and `loop.ts` | 1,188 and 1,411, no failure |
| The same with and without the plugin | 1 and 6 texts differ, only in constants made with `cage` and what follows from them |
| `aot_dump --items --notes`, Claude Code 2.1.358 for Linux x86-64 | No new warning. Four prototypes changed, all of `CallDirectFunction` |

### Large programs

`aot_dump --notes` on Claude Code 2.1.358:

| | Linux x86-64 | Linux ARM64 | macOS ARM64 |
| --- | ---: | ---: | ---: |
| JavaScript functions, all named | 326,311 | 325,540 | 327,278 |
| Stubs | 7,301 | 126,511 | 126,736 |
| Stubs with a name | 7,287 | 999 | 997 |
| Thunks | 128,581 | 0 | 0 |
| Exception handlers | 38,677 | 42,303 | 42,302 |
| Comments | 9,005,872 | 6,355,114 | 6,304,239 |
| References | 7,996,250 | 4,942,873 | 4,972,323 |
| Object types | 8,039 | 7,991 | 8,007 |
| Warnings | 0 | 3 | 5 |
| `StringConstant` comments in code | 454,688 | 35,041 | 51,788 |
| String constants among them | 166,580 | 12,760 | 12,234 |

The program has about 208,000 string constants. The ARM64 columns show two defects, which
[known limits](analysis/README.md#known-limits) describes:

- Stubs without names. Most ARM64 code passes the number of a string to a stub, so these uses are lost as well.
- The page size for macOS. With 16 KB pages in a test build, the last column has 35,013 comments for 12,764 constants, and the
  warning about the table of methods is gone. So about 16,800 comments at `1167853` are wrong.

The numbers count what the loader found. They do not measure what it missed.

## Performance

| Step | Commit | Image | Time | Memory |
| --- | --- | --- | ---: | ---: |
| Analysis, `aot_dump` without options | `1167853` | Claude Code, Linux x86-64 | 26–30 s | 3.0 GB |
| Load in IDA 9.6 | `53a569d` | Claude Code, Linux x86-64 | 32 s | 0.9 GB |
| Load in IDA 9.6 | `bfb2359` | Claude Code, Linux x86-64 | 25 s | 0.8 GB |
| Complete autoanalysis in IDA 9.6 | `bfb2359` | Sample | 34 min | 2.5 GB |

The host has 32 processors, and other work was running on it. The two loads are from before the current analysis existed, which reads far
more. A complete load at `1167853` was not measured. Autoanalysis of the sample found 484,100 functions, 356,344 of them from the loader. The
database had 2.2 GB.

## Earlier checks

| Commit | Check | Result |
| --- | --- | --- |
| `bfb2359` | Starts, numbers and names against a separate reader in Python | Identical for all 326,303 functions of the sample |
| `bfb2359` | Function bounds in IDA 9.3 and 9.6 | All present. After autoanalysis, two ends had moved by 2 bytes |
| `bfb2359` | 867 randomly damaged images with AddressSanitizer and UndefinedBehaviorSanitizer | No finding |
| `53a569d` | Function bounds of all eight images of `texts.ts`, `loop.ts` and four of Claude Code, against a separate reader | Identical |
| `1167853` | Format 10 from a Bun build, IDA 9.6, both processors | Comparisons with three property names labeled, before and after autoanalysis |

At `53a569d`, IDA 9.6 could not create 22 functions of the macOS image. They contain `FJCVTZS`, which its ARM module did not decode.

The literal access patterns and the first results for format 8, ARM64 and position-independent images are from
[issue #1](https://github.com/19h/ida-bun-aot-loader/issues/1) by gua1.

## Not verified

- Calls of native functions and the plugin on ARM64
- The plugin in IDA 9.3 to 9.5, and in a large program
- Building and loading on Windows and macOS
- Claude Code 2.1.358 for Windows at the current commit
- An image of format 7 or 9 from an engine build
- An image with WebAssembly modules
- The current analysis in IDA 9.3
- Damaged images with sanitizers at the current commit

# Third-party notices

The loader uses the Hex-Rays IDA SDK supplied by the builder. No SDK, IDA binaries, Bun executables or images are bundled with the
source distribution.

## JavaScriptCore

The following files contain names, record layouts, signatures and constants from
[oven-sh/WebKit](https://github.com/oven-sh/WebKit), below `Source/JavaScriptCore`:

- `src/aot_tables.inc`, `src/aot_stubs.inc`, `src/aot_operations.inc` and `src/aot_abi.inc`, generated from the sources
- `src/aot_builtins.inc` and `src/aot_stub_names.inc`, generated from builds of the engine and from its sources
- `tools/aot_types.h`, `tools/stub_signatures.h` and `tools/stub_descriptions.txt`, written after its headers

[Sources](docs/specifications/bunaot/sources.md#engine-source) lists the commits.

### Headers outside `aot/`

`src/aot_abi.inc` also uses headers of JavaScriptCore with other terms. Names, numbers and field offsets were taken from
them, not their text.

| Header | Used for | Copyright | License |
| --- | --- | --- | --- |
| `runtime/JSType.h` | Names of cell types | Apple Inc., Sosuke Suzuki, Tetsuharu Ohzeki | GNU Library GPL, version 2 or later |
| `runtime/JSCell.h`, `runtime/JSCJSValue.h` | Layout of cells, boxed values | Harri Porten, Peter Kelly, Apple Inc. | GNU Library GPL, version 2 or later |
| `bytecode/LinkTimeConstant.h` | Names of link-time constants | Apple Inc. | BSD-2-Clause |

### Files in `aot/`

The files of the ahead-of-time compiler have this notice:

Copyright (C) 2026 Oven, Inc. All rights reserved.
SPDX-License-Identifier: BSD-2-Clause

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions
are met:

1. Redistributions of source code must retain the above copyright
   notice, this list of conditions and the following disclaimer.
2. Redistributions in binary form must reproduce the above copyright
   notice, this list of conditions and the following disclaimer in the
   documentation and/or other materials provided with the distribution.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
POSSIBILITY OF SUCH DAMAGE.

## Names

Bun is a project of Oven. IDA, IDA Pro and Hex-Rays are trademarks of Hex-Rays SA. This project is not affiliated with Oven.

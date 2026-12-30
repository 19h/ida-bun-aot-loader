[← BUNAOT01](README.md) · [Header](header.md) · [Loading executables in IDA](../../getting-started/loading.md)

# Container

Bun appends a payload to its runtime executable. The payload holds the module
graph and, in AOT builds, one image. The implementation is
[`find_image.cpp`](../../../src/find_image.cpp).

## Finding the payload

| First bytes | Container | Payload |
| --- | --- | --- |
| `BUNAOT01` | `image` | The file is a bare image |
| `7f 45 4c 46` | `ELF` | Segment of type `0x6fb00002` (`PT_BUN_PAYLOAD`), else `PROGBITS` section `.bun` |
| `4d 5a` | `PE` | First section named `.bun` or `.bundata` |
| `cf fa ed fe` | `Mach-O` | Segment `__BUN`, section `__bun` or `__bun_data` |
| `ca fe ba be`, `ca fe ba bf` | `Mach-O` | First slice that has an image |
| Anything else | `program` | Offset 0, if the first `u64` is less than the file size |

ELF must be 64-bit little-endian, PE must be PE32+, and Mach-O slices must be
64-bit little-endian. `bun build --compile --no-compile-runtime` writes the
`program` form, which is the payload without an executable around it.

A PE or Mach-O payload can continue in further sections. They follow the first
one without gaps, so its start is enough.

## Payload

| Part | Size | Content |
| --- | --- | --- |
| Length | 8 | Bytes that follow, including the tail |
| Module graph | Varies | Strings and module contents |
| Module records | 52 each | At `modules_offset` |
| Optional records | See below | Immediately behind the module records |
| Other data | Varies | Includes the image |
| Tail | 48 | Ends the payload |

All offsets in the payload count from the byte behind the length.

| Tail offset | Type | Field |
| ---: | --- | --- |
| 0 | `u64` | `byte_count` |
| 8 | `u32` | `modules_offset` |
| 12 | `u32` | `modules_size`, a multiple of 52 |
| 16 | `u32` | `entry_point` |
| 20 | `u32` | `arguments_offset` |
| 24 | `u32` | `arguments_size` |
| 28 | `u32` | `flags` |
| 32 | `char[16]` | `\n---- Bun! ----\n` |

## Optional records

Each set flag adds one record. The records stand in ascending order of the
bit, so reaching the image record means skipping the ones in front of it.

| Bit | Record | Bytes |
| ---: | --- | --- |
| 5 | Source hashes | 4 for each module |
| 6 | Bytecode of built-ins | `4 + 12 * n`, where the first word is `n` |
| 7 | Bytecode strings | 8 |
| 8 | Number of startup modules | 4 |
| 9 | Module-information strings | 8 |
| 11 | Prelinked module graph | `12 + 4 * n`, where the third word is `n` |
| 12 | Runtime options | 8 |
| 13 | Linked bytecode | 32 |
| 14 | AOT image | 16 |

The image record starts with `u32 offset` and `u32 size`. The loader does not
use its other eight bytes. Without bit 14 the program has no image.

The image lies at `payload + 8 + offset` in the file. If the container maps
the payload at address `A`, the image is mapped at `A + 8 + offset`. The loader
uses that address when the [header has none](header.md#address).

## Scan

If no container leads to an image, the loader searches the first 512 MiB for the
magic. It takes the first of at most 64 candidates whose header states a size
from 584 bytes to the end of the file and a format from 5 to 10. `aot_dump`
reports the container as `scan`. Such an image has no container address.

A format-5 image passes the scan and is then rejected by the
[header check](header.md#rejected-images).

## Limits on hostile input

At most 512 ELF segments, ELF sections, PE sections or Mach-O load commands are
read, 64 sections of one Mach-O segment, and 16 slices of a universal file. The
last limit also separates universal files from Java classes, which share the
magic `cafebabe`.

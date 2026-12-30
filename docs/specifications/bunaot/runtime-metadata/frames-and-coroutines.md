[← Runtime metadata](README.md) · [Side tables](side-tables.md) · [Machine model](../machine/README.md)

# Frames and coroutines

Functions use `rbp` or `x29` as frame pointer. Async functions and generators
leave their frame in the middle and continue in it later. The reader is
[`suspensions.cpp`](../../../../src/suspensions.cpp).

## Frames

A row of section `Frames` is 8 bytes. Many units share one.

| Offset | Type | Field |
| ---: | --- | --- |
| 0 | `u32` | Saved registers, a bit for each |
| 4 | `u16` | First slot of the saved registers |
| 6 | `u16` | Size of the frame, divided by 16 |

Bits 0–15 are general registers: the hardware numbers on x86-64, so bit 3 is `rbx`,
and `x16` to `x31` on ARM64. Bits 16–31 are `xmm0` or `d0` and up. The function comment
shows `frame of 0x30 bytes, saves rbx r15`.

## Frame maps

A frame map says what a suspended function keeps. It is a header word, a bit for each
live value slot, and a bit for each live [narrow reference](../machine/README.md#cell-references).

| Header bits | Field |
| --- | --- |
| 0–7 | Words of value bits |
| 8–15 | Words of reference bits |
| 16 | Long form: both counts are 0 and stand in the next two words |

Value bit `n` is the slot at `rbp − 8n`, reference bit `n` is the half at `rbp − 4n`.

## Coroutines

Async functions and some generators call a stub that copies the frame to the heap.
They pass a site word in `r10` or `x9`.

| Bits | Field |
| --- | --- |
| 0–17 | Frame map, relative to the maps of the unit |
| 18–19 | Saved registers: `rbx` and `r15`, or the number of pairs on ARM64 |
| 24–39 | Slot of the promise, 0 for `rbx` |

The image does not list these stubs. The loader takes a stub as one of them if every
caller that has frame maps passes a valid word. IDA shows
`await, keeps rbx rbp-18h rbp-20h`.

Other generators keep their values in an object from the start and have an entry for
each `yield`.

| Step | Code |
| --- | --- |
| Suspend | Store the address of the next entry at offset `0x20` of the saved frame |
| Return | A generator returns, an async generator calls a stub |
| Resume | The entry begins with a prologue of its own |

An async generator has its state at offset `0x10` as a boxed integer: 4 while it
awaits, 5 or 6 for a `yield`. The loader uses it to tell the two apart.

A decompiler sees the first return as the end of the function. The function comment
therefore lists the entries as `next() goes on at +0x…`. If the entries that the loader
finds do not match the stored addresses, it shows none and
[warns](../../../reference/messages.md#runtime-metadata).

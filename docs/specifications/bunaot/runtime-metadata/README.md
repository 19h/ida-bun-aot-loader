[← BUNAOT01](../README.md) · [Comments in IDA](../../../analysis/comments.md) · [Functions](../functions.md)

# Runtime metadata

The engine unwinds, throws and prints stack traces without a symbol table. It
looks up an address in these sections instead. The loader uses the same
sections for exception handlers, inlined functions and source positions.

- [Side tables](side-tables.md)
- [Fault sites](fault-sites.md)
- [Source positions](positions.md)
- [Frames and coroutines](frames-and-coroutines.md)
- [Dispatch tables](dispatch.md)

## Which table answers what

| Question | Start at |
| --- | --- |
| Which handler covers this call? | [Handler rows](side-tables.md#handlers) of the unit |
| Which function was inlined here? | [Inline frames](side-tables.md#inline-frames) |
| Which file, line and column is this? | [Source positions](positions.md) |
| What does this access throw on `null`? | [Fault sites](fault-sites.md) |
| Which registers does this function save? | [Frames](frames-and-coroutines.md#frames) |
| Where does execution continue after `await`? | [Coroutines](frames-and-coroutines.md#coroutines) |
| Which methods can this indirect call reach? | [Method table](dispatch.md#method-table) |

## Site addresses

A call site is identified by its return address. An access that can fault has no
return address, so the compiler records the address as if a direct call stood
there.

| Site | x86-64 | ARM64 |
| --- | --- | --- |
| Call | Return address | Return address |
| Access that can fault | Its start plus 5 | Its start plus 4 |
| Loop poll | Its start plus 7 | Its start plus 4 |

`FaultSites` stores the start of the instruction, or 5 bytes in front of the return
address for a call. The loader matches both forms in
[`fault_sites.cpp`](../../../../src/fault_sites.cpp).

## Prefix codes

`SideTables`, `FaultSites`, `Positions` and coded texts use the same coding of bytes
by context. A section has a fixed number of codes, and the format says which code
applies to the next byte. The reader is
[`prefix_code.cpp`](../../../../src/prefix_code.cpp).

The codes start with `count + 1` words. Bits 6–31 of a word are the byte offset of
the code. Bits 0–5 are `64 − shortBits`. The last word is the end of the codes.

| Part of a code | Size | Content |
| --- | --- | --- |
| Short table | `2 << shortBits` bytes | `{u8 symbol, u8 length}` by the next `shortBits` bits |
| First long word | `u16` | The first code word of length `shortBits + 1` |
| Short count | `u16` | Number of code words in the short table |
| Counts | `u8[15]` | Code words of each length from 1 to 15 |
| Symbols | `u8[]` | In order of the code words |

Code words are canonical and at most 15 bits long, and bits are read from the most
significant end. `shortBits` is at most 12. Where a stream is aligned to a byte, the
unused bits are ones.

### Numbers

A coded number is a LEB128 varint whose first byte uses one code and whose other
bytes use a second one. In the tables on these pages, "number" means this form,
and "signed" adds zigzag coding: `(n >> 1) ^ −(n & 1)`.

## Packed streams

`namedCaptures` and `namedVariables` are streams of varints. The first word is the
number of bytes. If its bit 31 is set, plain bytes follow. Otherwise 16 prefix codes
follow in the form above, and the two previous bytes `p` and `q` select the next one:

```text
code = (p >> 7) << 3 | (q >> 7) << 2 | (p & 3)
```

The reader is [`packed_numbers.cpp`](../../../../src/packed_numbers.cpp).

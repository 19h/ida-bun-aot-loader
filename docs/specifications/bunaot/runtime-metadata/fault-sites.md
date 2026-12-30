[← Runtime metadata](README.md) · [Side tables](side-tables.md) · [Source positions](positions.md)

# Fault sites

Compiled code reads a property of `null` or `undefined` without a check. The access
faults, and the engine turns the signal into a `TypeError` with the text that this
section describes. Calls that throw and polls in loops have rows as well. The
section is **decoded** by [`fault_sites.cpp`](../../../../src/fault_sites.cpp).

## Section

| Offset | Content |
| ---: | --- |
| 0 | `u32` number of sites |
| 4 | `u32` number of first words |
| 8 | `u32` default second word |
| 12 | `u32` size of the prefix codes |
| 16 | `{u32 codeOffset, u32 step}` for each 64 sites, the state in front of the block |
| | `u32` first words |
| | 8 [prefix codes](README.md#prefix-codes) |
| | Steps |

Sites are in ascending order. Each block is aligned to a byte.

| Step | Content |
| --- | --- |
| Distance | Number: bit 0 call, bit 1 loop poll, code distance above |
| Word | Number: bit 0 has a second word, index of the first word above. Not for polls |
| Second word | See below, only if bit 0 of the word is set |

| Byte | Second word |
| ---: | --- |
| 0 | The default |
| 1–61 | Repeats the word with this number in the block |
| 62 | A number follows |
| 63 | A number follows, and a third word that the loader skips |
| 64–255 | `(byte − 64) << 16 \| high << 8 \| low`, two bytes follow, low first |

## First word

| Bits | Field |
| --- | --- |
| 0–4 | Register, or the kind of the error |
| 5–7 | Kind |
| 8–11 | Representation of the value. 11 with kind 6 means a runtime error |
| 12 | The argument is in the second word |
| 14 | The callee is a member of the receiver. With kind 6, a false proof |
| 15–31 | Argument, a `StringID`. `0x1ffff` means none |

| Kind | Name | Text in IDA |
| ---: | --- | --- |
| 0 | `NullishRead` | `.name` |
| 1 | `NullishWrite` | `.name =` |
| 2 | `NullishIterate` | `throws if null or undefined` |
| 3 | `NullishSpread` | `throws if null or undefined` |
| 4 | `UninitializedBinding` | `TDZ check of name` |
| 5 | `NotAFunction` | `name()` |
| 6 | `ErrorWithMessage` | `throws TypeError: text` |
| 7 | `NullishUpdate` | `throws if null or undefined` |

Error kinds are `Error`, `EvalError`, `RangeError`, `ReferenceError`, `SyntaxError`,
`TypeError`, `URIError` and `AggregateError`, from 0. The 29 kinds of runtime errors
are listed in [`runtime_maps.cpp`](../../../../src/runtime_maps.cpp).

## False proofs

The compiler can prove a type and omit the conversion. Where it leaves a check, a
failure stops the process instead of throwing. The argument then states what was
proved.

| Argument in | Source of the value | Types |
| --- | --- | --- |
| First word | Bits 0–3 | Bits 4 and above |
| Second word | Bits 17 and above | Bits 0–9, and bit 16 as type 10 |

IDA shows `parameter must be a string`, for example.

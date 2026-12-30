[← BUNAOT01](README.md) · [Prefix codes](runtime-metadata/README.md#prefix-codes) · [Literals in code](machine/literals.md)

# Strings and property keys

The metadata names every text by a `StringID`. Compiled code uses smaller
number spaces that lead to the same storage. All layouts here are **decoded** by
[`aot_image.cpp`](../../../src/aot_image.cpp).

## Number spaces

A `StringID` selects one of three stores. Zero means that there is no string.

| `StringID` | Store |
| --- | --- |
| `1 … endOfIdentifiers − 1` | [String header](#string-headers) with this number |
| Next `numberOfStringWords` | [String word](#string-words) |
| Next `numberOfCodedTexts` | [Coded text](#coded-texts) |

| Other number | Counts |
| --- | --- |
| String constant | Words of [`StringConstants`](#string-constants) without the hashes. This is the number that code passes for a literal |
| Identifier | A `StringID` below `endOfIdentifiers`, used as a [property key](#property-keys) |
| Text offset | Bytes in section `Text` |

## Text

Section `Text` holds Latin-1 characters and UTF-16LE code units without
terminators. Strings overlap: one can lie inside another. A reference states
the length, and the width comes from the record that refers to it.

## String words

Section `Strings` begins with `numberOfStringWords` words.

| Bits | Field |
| --- | --- |
| 0–23 | `number` |
| 24 | `is16Bit` |
| 25 | `isAtom` |
| 26 | `hasIdentifierNumber` |
| 27 | `hasNoHeader` |
| 28 | `hasText` |
| 29 | `hasListedHash` |
| 30 | `isShorterThanTwo`, unused in format 10 |
| 31 | `isCoded` |

Resolve a word in this order.

| Condition | Text |
| --- | --- |
| Word is 0 | None |
| Bit 27 clear, bit 26 set and `0 < number < endOfIdentifiers` | `StringID` `number` |
| Bit 27 clear | String header `number` |
| Bits 31 and 29 set | Placed constant: `StringConstants[number]` is `offset << 7 \| length` in `Text` |
| Bit 31 set, bit 29 clear | Coded text `number` |
| Otherwise | [Long string](#long-strings) at word `number` |

## String headers

Section `StringHeaders` has `endOfStringHeaders` rows. The form of a row depends
on the version and on whether the image is position independent.

### Absolute images

The row is a ready-made `WTF::StringImpl` of 24 bytes.

| Field | Formats 6–8 | Format 9 |
| --- | ---: | ---: |
| `u32 refCount` | 0 | 4 |
| `u32 length` in characters | 4 | 16 |
| `u64 characters`, an address in `Text` | 8 | 8 |
| `u32 hashAndFlags` | 16 | 0 |
| Unused | 20 | 20 |

| `hashAndFlags` | Meaning |
| ---: | --- |
| `0x04` | 8-bit characters |
| `0x08` | Did report cost |
| `0x10` | Atom |
| `0x20` | Symbol |
| `0x40` | Never atomize |
| `0x80` | In an image |

### Position-independent images

Format 10, and any earlier image with `imageForm` set, has rows of 8 bytes.

| Offset | Bits | Field |
| ---: | --- | --- |
| 0 | 0–7 | `length`, or 0 for a long string |
| 0 | 8–31 | Offset in `Text`, or the word in `LongStrings` |
| 4 | 0–23 | Hash |
| 4 | 24 | 16-bit characters |
| 4 | 25 | Atom, before format 10 |

A zero second word means that the row has no text. Format 10 does not mark atoms
here. An identifier is an atom there if its [key kind](#property-keys) is `Text`.

## Long strings

A word of `LongStrings` is `offset << 8 | length`. If `length` is 0, the next two
words are the offset and the length.

## String constants

With `P = numberOfPlacedConstants` and `W` words in the section:

| Words | Content |
| --- | --- |
| `0 … P − 1` | Placed Latin-1 text: `offset << 7 \| length`, length 2 to 127 |
| `P … W − P − 1` | [String words](#string-words) |
| `W − P … W − 1` | Hashes of the placed texts |

There are `W − P` string constants. The hashes have no constant number.

`aot_dump --string-constants` prints each constant with the image offset of its
word, its storage (`header`, `placed`, `coded` or `long`), its width, and the
image offset and length of its text.

```text
constant 1 word 0x1c714 placed latin1 0x1a8b9 6 "failed"
constant 2 word 0x1c718 header latin1 0x1321e 6 "caught"
```

## Coded texts

The bytes behind the string words hold `numberOfCodedTexts` texts in 41
[prefix codes](runtime-metadata/README.md#prefix-codes) followed by an index of
groups of eight. The previous byte selects the code of the next one.

| Code | Previous byte |
| ---: | --- |
| 0–25 | `a` … `z` |
| 26 | `A` … `Z` |
| 27 | `0` … `9` |
| 28–38 | NUL `.` `(` `)` `_` `$` space `"` `'` `[` `]` |
| 39 | Any other |
| 40 | Not a character: the length shared with the text in front |

The first text of a group is complete. Each later one starts with a word of
code 40 that says how many bytes to keep from its predecessor. A zero byte ends
a text, so a NUL character is stored as `c0 80`. The texts are UTF-8.

The loader stops at 65,536 bytes for one text and keeps 4,096 of them.

## Inlined strings

Section `InlinedStrings` is a `u32` count and coded texts of the same form.
They are the names of functions that exist only inlined.

## Property keys

Section `Identifiers` has one byte for each identifier.

| Bits | Field |
| --- | --- |
| 0–2 | Kind |
| 3–7 | Class of the name, or the number of a well-known symbol |

| Kind | Name | Printed as |
| ---: | --- | --- |
| 0 | `Text` | `name` |
| 1 | `EnginePrivateName` | `@@name` |
| 2 | `PrivateName` | `#name` |
| 3 | `WellKnownSymbol` | `Symbol.iterator` |
| 4 | `CreatedSymbol` | `Symbol(description)` |
| 5 | `ModulePrivateName` | `@name` |
| 6 | `RegisteredSymbol` | `Symbol.for("key")` |

Well-known symbols are numbered `asyncDispose`, `asyncIterator`, `dispose`,
`hasInstance`, `isConcatSpreadable`, `iterator`, `match`, `matchAll`, `replace`,
`search`, `species`, `split`, `toPrimitive`, `toStringTag`, `unscopables`.

At `round_up(endOfIdentifiers, 4)` follow rows `{u32 identifier, u32 text}` in
ascending order, one for each key that is not plain text. `text` is a `StringID`
plus one.

## Identifier hash table

Program table `identifiersByHash` finds an identifier by its hash. Generated
code probes it without bounds checks, so format 10 images with a malformed table
have their program tables rejected.

| Words | Content |
| --- | --- |
| 0 | `slots` |
| 1 | `buckets`, a power of two |
| 2 | `numberBits`, 1 to 31 |
| 3 | `others` |
| `slots` | 0, or `(high hash bits << numberBits) \| (identifier + 1)` |
| `(buckets + buckets % 2) / 2` | `u16` displacement for each bucket |
| `2 * others` | `{u32 hash, u32 identifier}` |

The words must add up to the size of the table.

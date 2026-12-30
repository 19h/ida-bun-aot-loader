[← BUNAOT01](README.md) · [Code regions](code.md) · [Names in IDA](../../analysis/names.md#regular-expressions)

# Regular expressions

Bun compiles regular expression literals into the image. The code is that of Yarr,
JavaScriptCore's regular expression engine. The reader is
[`regexps.cpp`](../../../src/regexps.cpp).

## Records

A row of section `RegExps` has 32 bytes.

| Offset | Type | Field |
| ---: | --- | --- |
| 0 | `u32` | `StringID` of the pattern |
| 4 | `u32` | `StringID` of `atom`, for a pattern that is plain text |
| 8 | `u32` | Code for 8-bit strings, from `regExpCodeOffset` |
| 12 | `u32` | Code for 16-bit strings, from `regExpCodeOffset` |
| 16 | `u32` | Number of groups |
| 20 | `u32` | Least length of a match |
| 24 | `u32` | Offset of the [details](#details) |
| 28 | `u16` | Flags, bit 0 to 7: `d g i m s u v y` |
| 30 | `u8` | Bits, see below |
| 31 | `u8` | Special pattern. 9 is one character class, 10 is a class with `+` |

| Bit | Meaning |
| ---: | --- |
| 0–1 | Form: 0 code, 1 plain text, 2 no code, 3 no metadata |
| 2 | From a literal |
| 3 | The source is the pattern |
| 4 | Has named groups |
| 5 | Has code for 8-bit strings only |
| 6 | Hands long searches over to another routine |
| 7 | Has a set of first characters |

If bit 5 is set, the 16-bit offset leads to a routine that returns failure. The loader calls it
`re_no_16bit_code`.

## Hashes

`RegExpHashes` has rows `{u32 hash, u32 record}` that lead from the hash of an expression
to its record. The hash is `31 * (hash of the pattern) + flags`, where the bits `d` and `g` are 0
(`runtime/AOTRegExpRecord.h`). The loader does not recompute it.

## Details

A record with named groups has this header, followed by the words.

| Offset | Field |
| ---: | --- |
| 0 | Number of duplicate names |
| 4 | Number of names, including group 0 |
| 8 | Number of named groups |
| 12 | Number of words |

Word `g` is the `StringID` plus one of the name of group `g`, or 0. The words behind the
names are for duplicate names and are not decoded.

A record for one character class has a set instead: 256 bits for Latin-1, the first wide
range, and the number of ranges. Ranges `{u32 begin, u32 end}` follow. Bit 31 of the
number means that the ranges are those that do not match.

## Code

The parts follow in this order.

| Part | Alignment | Called by |
| --- | --- | --- |
| Shared routines | 16 | Expression code |
| Code for 8-bit strings | None | The engine and matchers |
| Code for 16-bit strings | None | The engine and matchers |
| Matchers | None | JavaScript functions |
| Failure routine | 16 | Records without 16-bit code |

Expressions with equal code share it. The loader gives expression code this prototype:

```c
__int64 __fastcall f(const void *input, unsigned __int64 start, unsigned __int64 length, int *output, void *context);
```

A matcher is a variant for a literal at one place in the program. Eight bytes stand in
front of it: `{u32 longest, u32 record}`, where `longest` is 64 or none. The loader
finds matchers from the instructions that take their address.

## Shared routines

The loader classifies a routine by its instructions.

| Name in IDA | Purpose |
| --- | --- |
| `re_find_class_…` | Finds the next character that is in a class |
| `re_is_in_class_…` | Tests whether a character is in a class |
| `re_find_prefix_…` | Finds the next place where one of two texts can start |
| `re_find_pair_…` | Finds two characters at a given distance |
| `re_find_either_…` | Finds the next one of two characters |
| `re_read_character_…` | Reads a character that can be a surrogate pair |
| `re_is_same_letter_…` | Compares two characters without regard to case |
| `re_clear_groups_…` | Forgets what the groups have captured |
| `re_shared_…` | Not recognized |

## Shared data

Behind `executableSize` are the tables of the routines.

| Name in IDA | Content |
| --- | --- |
| `re_classes` | A byte for each 16-bit character: bit 0 is `\s`, bit 1 is `\w` |
| `re_canonical_…` | The character that stands for all of the same letter |
| `re_canonical_latin1_…` | The same for Latin-1 |
| `re_sets_…` | Bit sets that several classes share |
| `re_members_…` | The Latin-1 members of a class |
| `re_class_…` | Pages and ranges of a class for 16-bit characters |
| `re_prefixes_…` | What a match can start with |
| `re_data_…` | Not recognized |

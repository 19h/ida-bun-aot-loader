[← Runtime metadata](README.md) · [Side tables](side-tables.md) · [Comments in IDA](../../../analysis/comments.md)

# Source positions

`Positions` has the module, line and column of each unit and each
[site](side-tables.md#site-numbers). It is **decoded** by
[`source_positions.cpp`](../../../../src/source_positions.cpp). Lines and columns count
from 1. The position of a member call is that of the property name: in
`await Promise.resolve(name + "!")` it is the `r` of `resolve`.

## Section

| Part | Content |
| --- | --- |
| 21 [prefix codes](README.md#prefix-codes) | |
| `u32` for each 16 units | Offset of the first entry of the group |
| Entries | One for each unit, without gaps |

To reach a unit, the loader reads the entries of its group in order.

| Part of an entry | Content |
| --- | --- |
| Head | Plain varint. Bit 0: rows depend on inline frames. Bit 1: a count follows. Above: size in bytes |
| Count | Plain varint, number of sites |
| Run sizes | `u16` for each 128 sites except the last run |
| Own position | Relative to the unit in front, see below |
| Rows | One for each site from 1 on |

| Number | Own position |
| --- | --- |
| Line | Bit 0: another module follows. Above: signed change, from line 0 in another module |
| Module | Signed change, only if the bit is set |
| Column | Absolute |

The first unit of a group starts from zeros. The internal number of a module is one
more than its row in [`modules`](../program-tables/modules.md#modules).

## Rows

A row is a step from the last position in the same inline frame. At the start of a
run, each frame starts from the unit's own position.

| First byte | Meaning |
| --- | --- |
| 0 | The start of a construction expression comes first |
| Bit 0 set | Signed change of the column above the bit |
| Bit 0 clear | Bit 1: a module number follows. Above: signed change of the line. The column follows |

The code of the first byte depends on the frame and the kind of the previous row.

```text
code = frame * 3 + previous

frame    0 no inline frames, 1 same frame as the previous site, 2 another one
previous 0 none, 1 changed the line, 2 changed the column only
```

A construction start is up to three more zeros and a position. The loader reads and
drops it, and shows the position that follows.

## Obfuscated images

With the flag [`IsObfuscated`](../header.md#flags), the section has no lines and
columns. It is rows `{u32 firstSourceFunction, u32 module}` that give the module of a
range of functions.

## Quoted sources

Three program tables keep the text of expressions that messages quote, such as
`undefined is not a function (near '…')`.

| Table | Content |
| --- | --- |
| `quotedSourceGroups` | `{u32 module, u32 line, u32 column, u32 offsetOfRows}` for each 32 texts |
| `quotedSourceRows` | Varints |
| `quotedSourceText` | UTF-8 |

| Varint of a row | Meaning |
| --- | --- |
| Change | Bit 0 set: change of the column. Clear: change of the line, and a varint with the column follows |
| Start | Signed change of the start in `quotedSourceText` |
| Length | Bytes |

Positions ascend, so the text for a site is found by a binary search over the groups.
This is where the loader gets `JSON.parse(text)` behind a call.

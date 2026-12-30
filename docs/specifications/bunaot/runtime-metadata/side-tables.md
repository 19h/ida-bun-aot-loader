[← Runtime metadata](README.md) · [Source positions](positions.md) · [Comments in IDA](../../../analysis/comments.md)

# Side tables

Each unit has one side table. It describes the frame, exception handlers and call
sites. All of it is **decoded** by
[`side_table_reader.cpp`](../../../../src/side_table_reader.cpp).

The section starts with 38 [prefix codes](README.md#prefix-codes) and ends with eight
bytes of padding. The [`Functions` section](../functions.md#functions-section) has the
offset of each table. Offsets in the code count from the start of the unit, in
bytes on x86-64 and in instructions on ARM64.

## Stream

The parts follow in this order.

| Part | Present if | Content |
| --- | --- | --- |
| Flags | Always | One byte |
| [Frame changes](#frame-changes) | Always | Number of bytes, 0 for a unit without a frame |
| Frame maps | Flag 4 | Start and size in words of [`FrameMaps`](frames-and-coroutines.md#frame-maps) |
| [Constructed callees](#constructed-callees) | Flag 128 | |
| Head of the call sites | Flag 8 | `sites << 2 \| hasPrologueChecks << 1 \| hasInlineFrames` |
| Prologue checks | Bit 1 of the head | Count, then pairs of call and resume offset |
| Sites without code | Flag 8 | Number of sites that exist only for positions |
| Number of inline frames | Bit 0 of the head | |
| Alignment | Always | To a byte |
| [Handlers](#handlers) | Flag 2 | A part with its size in front |
| [Inline frames](#inline-frames) | Count is not 0 | Two parts with their sizes in front |
| [Call sites](#call-sites) | Sites is not 0 | |

| Flag | Meaning | Flag | Meaning |
| ---: | --- | ---: | --- |
| 1 | Has inline frames | 16 | Has positions |
| 2 | Has handlers | 32 | Spills arguments |
| 4 | Has frame maps | 64 | Not known, the loader rejects the table |
| 8 | Has call sites | 128 | Has constructed callees |

## Frame changes

The offsets at which the function makes and removes its frame, each as the distance
to the one in front. The number in front counts coded bytes, not changes. The
row of [`Frames`](frames-and-coroutines.md#frames) follows.

## Constructed callees

Pairs of a site distance and a `FunctionID`. They say which constructor a site runs.
The number in front counts bytes here as well.

## Handlers

The part has the number of rows and three numbers for each.

| Number | Meaning |
| --- | --- |
| Start | Site number, from the end of the previous row |
| Sites | Number of covered sites minus one |
| Target | Bits 0–1 the type. Above, the signed change of the target offset |

| Type | Name | Comment in IDA |
| ---: | --- | --- |
| 0 | `Catch` | `catch` |
| 1 | `Finally` | `finally` |
| 2 | `SynthesizedCatch` | `catch without a value` |
| 3 | `SynthesizedFinally` | `finally`, or `catch while closing an iterator` |

A row covers site numbers, not addresses. Only calls and faulting accesses can
throw, so these are sufficient. The loader converts them to instruction ranges.
Target offsets are bytes on both processors.

In a function that suspends, the type does not separate `catch` from `finally`. The
loader then looks at what the handler does with the exception and says
`catch or finally` if that is not clear.

## Inline frames

Frame 0 is the unit itself. The first part has a number for each further frame:
bit 0 tail call, bit 1 construct, and the parent above. A parent precedes its
children. The second part has the `FunctionID` of each frame.

## Call sites

Sites are in blocks of 64. A checkpoint of 12 bytes for each block except the first
stands in front of the blocks: `{u32 offset, u32 place, u32 inlineFrame}`. They allow
access to one block and let the loader verify that it understood the one before.

A block first has details for the sites that need them, then a distance for each
site. Sites without details are plain calls in the inline frame of the site in
front.

| Number of a detail | Meaning |
| --- | --- |
| Skipped | Sites since the last one with details |
| Details | Bits 0–3 kind, the inline frame above |
| Built-in | Only for kinds 5, 7, 8, 9 |

| Kind | Name | Kind | Name |
| ---: | --- | ---: | --- |
| 0 | `Plain` | 6 | `InsideCallee` |
| 1 | `Construct` | 7 | `InsideBuiltinCallee` |
| 2 | `TailCall` | 8 | `ConstructInsideBuiltin` |
| 3 | `TailConstruct` | 9 | `ConstructInsideBuiltinCallee` |
| 4 | `FirstRead` | 10 | `AwaitedCall` |
| 5 | `InsideBuiltin` | | |

For `FirstRead`, bit 0 of the frame number separates two meanings. If it is set, the
site is a plain call and the number gives the distance to the read of its callee.
Otherwise the inline frame is the number without that bit.

## Site numbers

[Positions](positions.md) and handler rows use one numbering for each unit.

| Site numbers | Content |
| --- | --- |
| 0 | The function itself |
| `1 … withoutCode − inlineFrames` | Sites without code |
| Up to `withoutCode` | The calls that were inlined, one for each inline frame |
| From `withoutCode + 1` | Call sites, in address order |

## Checks

The loader disassembles in front of each return address and expects a call, a known
fault or a poll. If more than one percent of all sites do not match, it
[drops the annotations](../../../reference/messages.md#runtime-metadata) that depend
on them.

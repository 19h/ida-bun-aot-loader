# bun-loader

An IDA loader for the ahead-of-time compiled images that `bun build --compile --aot` puts into executables ("BUNAOT01" images).

Such an image is not a blob of anonymous machine code. It holds x86-64 or ARM64 code *and* the tables that JavaScriptCore needs to run it without any source: function boundaries, call sites, object layouts, strings, modules, regular expressions. This loader reads those tables, so IDA starts from exact facts instead of heuristics.

The first half of this document explains the image. The second half explains what the loader does with it.

- [Quick start](#quick-start)
- [Background](#background)
- [Where the image lives](#where-the-image-lives)
- [Anatomy of an image](#anatomy-of-an-image)
- [The code region](#the-code-region)
- [Functions](#functions)
- [Strings](#strings)
- [Shared stubs](#shared-stubs)
- [Program tables and modules](#program-tables-and-modules)
- [Tables that describe running code](#tables-that-describe-running-code)
- [Reading the machine code](#reading-the-machine-code)
- [What the loader does](#what-the-loader-does)
- [Implementation notes](#implementation-notes)
- [What was verified, and what was not](#what-was-verified-and-what-was-not)
- [References](#references)

Numbers that are marked *(sample)* come from the one image this was developed against: format 6, x86-64, 231,981,056 bytes, from a large production CLI. They give a sense of scale and are not limits of the format.

## Quick start

Needs CMake 3.25, a C++23 compiler whose library has `std::expected` and `std::format`, and the IDA SDK. `IDASDK` can name the SDK itself or a checkout of its repository, which keeps the SDK in `src/`.

```sh
export IDASDK=/path/to/ida-sdk
make build      # build/bun_aot.so, .dylib or .dll
make install    # into $IDAHOMEDIR/loaders
make clean      # removes build/
```

| | `IDAHOMEDIR` is set | `IDAHOMEDIR` is not set |
|---|---|---|
| Linux, macOS | `$IDAHOMEDIR/loaders` | `$HOME/.idapro/loaders` |
| Windows | `%IDAHOMEDIR%\loaders` | `%APPDATA%\Hex-Rays\IDA Pro\loaders` |

The loader opens the image itself, not the executable around it. This cuts the image out of an executable:

```python
# extract.py <executable> <output>
import mmap, struct, sys

with open(sys.argv[1], "rb") as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as m:
    at = m.find(b"BUNAOT01")
    while at >= 0:
        size, code_offset, code_size = struct.unpack_from("<3Q", m, at + 32)
        version = struct.unpack_from("<I", m, at + 72)[0]
        # The engine has the magic as a constant too, so look at what follows it.
        if version < 256 and code_offset + code_size <= size <= len(m) - at:
            open(sys.argv[2], "wb").write(m[at:at + size])
            print(f"format {version}, {size} bytes at file offset {at:#x}")
            break
        at = m.find(b"BUNAOT01", at + 1)
```

Open the result in IDA and pick "Bun AOT image (JavaScriptCore)". The loader adds comments and cross-references for recognized literal uses during import. Open a fresh database to get them.

To inspect the metadata without IDA, run `build/aot_dump <image> [--items] [--notes] [--tables] [--exits] [--string-constants]` or `--help`. `--items` prints every code item, `--notes` every comment, name, reference, type and operand, `--tables` the program tables, `--exits` the function exits found by analysis, and `--string-constants` each literal's index, word offset, storage, encoding, byte range and escaped value. Offsets are relative to the image. Coded strings have no contiguous text range. Only the IDA loader analyzes instructions.

## Background

JavaScriptCore normally runs a function through several tiers: bytecode in the interpreter, then up to three JIT compilers that use what the earlier tiers observed. An AOT build has none of that at run time for the code it compiled:

```
JS/TS source
   |   front end in Bun: resolve, parse, check types, lower to IR
   v
IR of the whole program
   |   scan -> link -> plan -> walk -> emit       (JavaScriptCore/aot)
   v
machine code  +  tables for execution and reflection
   |
   v
BUNAOT01 image, embedded in the executable next to the engine
```

Some properties of that compiler explain what you see in a disassembler:

- **It sees the whole program.** Calling conventions, object layouts and the set of possible callees are planned globally. Many calls are direct, and many functions do not follow one common ABI.
- **It takes no profile and runs none of the program during the build.** A type annotation is only a speculation and never removes a check, so expect many type checks followed by a call to a generic path.
- **JavaScript does not go through B3 or Air**, the back ends of JavaScriptCore's FTL. It has its own register allocator and emitters, so code from this compiler does not look like FTL output. Only WebAssembly modules use the old back ends.
- **Common code is shared.** Property accesses, conversions, argument shuffles and calls into the runtime are factored into shared code. *(sample)* Functions make 4.9 million direct calls into 2.7 MB of it.

The engine itself (garbage collector, runtime operations, parser for `eval`) is ordinary C++ in the same executable. It is outside the image, and the image reaches it through one table of pointers.

## Where the image lives

*(sample)* In the ELF executable, the image is in section `.bun`, 0x4000 bytes from its start. Three segments map it:

```
file offset   address      size         protection
0x51dc000     0xa6d8000    0x3bb8000    r--    header of .bun, then metadata
0x8d94000     0xe290000    0xa010000    r-x    code
0x12da4000    0x182a0000   0x9a0000     r--    read-only data of the code, then other content of .bun
```

**The image is linked to a fixed address**, which its header names. String headers contain absolute pointers, so the address is not a hint. There is also a position-independent form (`options.imageForm`), and format 10 is always position-independent: its `address` and `imageForm` fields are unused and its string headers are only records with offsets.

**An image belongs to one engine build.** Before using it, the engine compares a 16-byte identity and a stamp made of the identity, the CPU features and the form. It then checks sizes, options, heap parameters and the shape of the tables. An image of another build is refused, not migrated. This is why the format can change freely, and why a reader like this one has to be careful about versions.

The engine also reserves the lowest 16 KB of the address space, if the image has fault sites. [Null checks](#fault-sites) depend on that.

## Anatomy of an image

```
0                    header              magic, sizes, 28 section ranges, code ranges
                     28 sections         metadata, each aligned to 16 bytes
codeOffset           code                page aligned
  + executableSize   read-only data      page aligned; bit sets, constants, FFI directory
size
```

All integers are little endian. `Number24` is an unsigned 24-bit integer in three bytes without alignment.

### Header

| Offset | Type | Field | |
|---|---|---|---|
| 0 | char[8] | `magic` | `BUNAOT01` |
| 8 | u64 | `stamp` | |
| 16 | u8[16] | `identity` | of the engine build |
| 32 | u64 | `size` | of the image |
| 40 | u64 | `codeOffset` | |
| 48 | u64 | `codeSize` | |
| 56 | u64 | `address` | that the image is linked to; unused (0) in format 10 |
| 64 | u64 | `executableSize` | executable part of the code region |
| 72 | u32 | `formatVersion` | 6, 7, 8, 9 and 10 are read |
| 76 | u32 | `sizeOfCodeOfStart` | code to read ahead at startup |
| 80 | u64 | `targetFeatures` | CPU features |
| 88 | u8[8] | rest of the options | `validates`, `omitsFunctionSource`, `architecture` (0 ARM64, 1 x86-64), `referenceWidth`, `admittedCode`, `imageForm` (unused in format 10), `verifiesFastPathAnswers`, reserved |
| 96 | f64 | `sizeClassProgression` | heap parameter |
| 104 | u32 | `markedBlockCageShift` | see [cell references](#values-and-cell-references) |
| 112 | {u32 offset, u32 size}[28] | `sections` | offsets from the image start |
| 336 | u32 | function count | |
| 340 | u32 | `maxRegExpOutputSize` | |
| 344 | u32[10] | code ranges | see [the code region](#the-code-region) |
| 384 | u32 | `flags` | see below |
| 388 | u32[n] | `entriesUsed` | a bit for each entry of the runtime table |
| then | u32[20] | `singleReturnSites` | |
| | u32 | `numberOfStubsFoundByKey` | |
| | u32[7] | number ranges | `lastShape`, `endOfClosureNumbers`, `endOfIdentifiers`, `endOfStringHeaders`, `numberOfStringWords`, `numberOfCodedTexts`, `numberOfPlacedConstants` |

`n` is the number of runtime entries of the engine divided by 32, rounded up, and **the image does not store it**. The last fields move with it, and strings cannot be read without them. Since they also determine the sizes of several sections, the loader tries every `n` and keeps the one that agrees with all of them (*(sample)* only n = 21 does).

Flags, from bit 0: `IsObfuscated`, `AdmitsUnknownJavaScript`, `LoadsModulesByName`, `AllowsLibrarySource`, `ShowsWaysBetweenModuleObjects`, `LoadsCodeOutsideImage`, `IsBuiltWithLibrary`, `ShowsEntriesOfRequireCache`, `RunsEntryPointsAgain`, `LetsGlobalObjectGo`, `SetsMainModulePath`, `HasReloadableModules`, `RefusesOriginalsBesideMocks`, `RecordsOrder`, `TakesNamesFromTables`.

### Sections

In image order. An empty section keeps its place in the list.

| # | Section | Bytes *(sample)* | Content |
|---|---|---:|---|
| 0 | Functions | 1,315,720 | side table and FunctionID of each compiled function |
| 1 | FunctionStarts | 715,796 | code offset of each compiled function |
| 2 | CodeGranules | 18,812 | first function of each 32 KB of code, to find a function by address |
| 3 | InnerEntries | 0 | further entries inside functions |
| 4 | Frames | 1,888 | the distinct frame descriptions, 8 bytes each |
| 5 | FrameMaps | 225,708 | stack maps, found by return address |
| 6 | ClosureWords | 1,506,600 | a 64-bit word per closure function; see [closure words](#closure-words) |
| 7 | Positions | 2,272 | source positions |
| 8 | FaultSites | 1,933,164 | instructions that may fault on purpose |
| 9 | SideTables | 6,688,797 | call sites, handlers, inline frames, per function |
| 10 | SharedCodeCopies | 4 | where the shared stubs are repeated |
| 11 | Strings | 842,940 | string words and prefix-coded texts |
| 12 | LongStrings | 236,604 | ranges that do not fit a string word |
| 13 | Text | 15,478,214 | characters, Latin-1 or UTF-16, without terminators |
| 14 | Identifiers | 151,996 | kind and class of each property name |
| 15 | StringConstants | 1,355,800 | literal ranges, string words and trailing hashes |
| 16 | NamesOfSites | 2,656,844 | property name of each site cache |
| 17 | StringHeaders | 4,034,952 | ready-made `WTF::StringImpl` objects (24 bytes), or 8-byte `ImageStringRecord`s when position independent or in format 10 |
| 18 | RegExps | 514,272 | 32 bytes per regular expression |
| 19 | RegExpHashes | 128,568 | to find a regular expression by pattern |
| 20 | RegExpDetails | 59,312 | named groups and the like |
| 21 | WebAssemblyDirectory | 0 | |
| 22 | ProgramTables | 24,389,456 | 102 tables in formats 7 and 10, 103 in formats 6, 8 and 9, about types, functions, operations and modules |
| 23 | StubAddresses | 36,288 | shared stubs that are looked up by key |
| 24 | StubReturnSites | 21,968 | return addresses in stubs, for the unwinder |
| 25 | MethodTable | 254,600 | row-displaced dispatch table: `table[origin(selector) - shape]` |
| 26 | SlotHandlers | 2,464 | code offsets of handlers for kinds of property slots |
| 27 | InlinedStrings | 12,932 | strings that code holds as immediates |

*(sample)* Metadata is 27% of the image and compiled functions are 65%.

## The code region

Offsets in the tables count from the start of the code, `address + codeOffset`. The header field at 344 has these ranges:

`functionsEnd`, `codeGranuleShift`, `sharedCodeSize`, `webAssemblyCodeOffset`, `webAssemblyCodeSize`, `ffiCodeOffset`, `ffiCodeSize`, `regExpCodeOffset`, `constantsOffset`, `constantsSize`

```
0                    shared stubs        sharedCodeSize bytes
functionStarts[0]    compiled functions  up to functionsEnd
ffiCodeOffset        FFI                 calls to native functions, and callbacks
regExpCodeOffset     regular expressions up to executableSize
------------------   end of the executable part
executableSize       tables of regular expressions
constantsOffset      constants           floating point, and one large bit set
                     FFI directory
```

`SharedCodeCopies` lists where the stubs start. There is one copy at 0 on x86-64 *(sample)*. More copies let direct calls reach a stub where their range is short, as on ARM64.

For the sample:

```
image address         0x0a6dc000
codeOffset            0x03bb4000
code start            0x0a6dc000 + 0x03bb4000 = 0x0e290000
first function        0x00292700
first function start  0x0e290000 + 0x00292700 = 0x0e522700
```

A build can be given a list of the functions that startup needs. These come first, and the engine reads the first `sizeOfCodeOfStart` bytes of the code ahead. *(sample)* The function at 0x0e522700 is the body of the main module.

### Trap bytes

The x86-64 compiler marks places that must not be reached with two different bytes:

| Byte | Instruction | Meaning |
|---|---|---|
| `F4` | `hlt` | padding behind a unit |
| `D6` | `udb`, undefined | "not reached", inside a unit |

A `D6` directly behind a call is a statement by the compiler that the callee does not return. *(sample)* 91% of the `D6` bytes inside units are behind a call. The reverse does not hold: some calls that never return are the last instruction of their unit, with padding, `ud2` or the next unit behind them.

ARM64 uses breakpoint and undefined instructions for the same two purposes.

## Functions

Three number spaces matter, and mixing them up is the easiest mistake to make here:

| Number | Counts | Used by |
|---|---|---|
| image index | compiled units, in address order | Functions, FunctionStarts |
| FunctionID | everything the program tables describe | names, kinds, modules |
| closure number | functions that can be a JavaScript function object | ClosureWords |

`ProgramTables.closureFunctions` has `{first, end}` and splits the FunctionIDs:

| FunctionID | Class | Units *(sample)* |
|---|---|---:|
| `< first` | body: the function as written | 264,013 |
| `first ... end - 1` | closure entry: what a function object calls; adapts arguments, then runs a body | 26,484 |
| `>= end` | derived: another unit made from a body, such as the rest of an async function behind an `await` | 35,806 |

The table `sourceFunctions` maps closure entries and derived units back to their body. One source function can thus have several units, and most closure entries have no unit of their own.

*(sample)* 326,303 units: median 104 bytes, mean 464, 99th percentile 5.7 KB, largest 769 KB.

### FunctionStarts

Groups of 32 functions share a base, and each function has a 16-bit distance from it. A group that spans more than 64 KB points to a plain list instead:

```python
def start_of(words16, words32, count, i):
    groups = (count + 2) // 2                    # the u16 steps come first
    group = words32[groups + i // 32]
    if group >> 31:
        return words32[groups + (group & 0x7fffffff) + i % 32]
    return group + words16[i]
```

A function ends where the next one starts, and the last one at `functionsEnd`. The entries are strictly ascending, so these are exact boundaries that include trailing padding.

### Functions section

It answers two questions: where the side table of a unit is, and which FunctionID it has. The IDs use a pattern that appears in many tables of the image, a bit set for each group of 32 with a rank into a list:

```
word 0                  number of listed places, or 0xffffffff if places are whole words
word 1                  number of listed IDs
word 2                  number of functions
places                  u16 or u32 per function
groups                  3 words per 32 functions: { bits, first listed ID, base of side tables }
listed places           u32 each
listed IDs              Number24 each
```

A **clear** bit marks a function whose ID is listed. A function with a set bit has the ID of the last listed one in front of it, plus the distance.

### Names and kinds

- `functionNameGroups` and `functionNames` have an optional StringID per *source* function. A build can leave names out: *(sample)* 7,982 of 326,303 units have one.
- Kinds are 16-bit fields: async, generator, constructor, getter or setter, arrow or method, runtime function and so on. Closure entries find theirs through `closureFactNumbers` and `closureFacts`, all other functions through `functionRecordNumbers` and `functionRecords`, with `unsharedFunctionRecords` as overflow.

### Closure words

A function object does not hold a code pointer. It holds a word that says all a caller needs:

| Bits | Field |
|---|---|
| 0-31 | code offset (in units of 4 bytes on ARM64) |
| 32-53 | closure number |
| 54-55 | borrowed arguments; bit 55 alone can also mean "returns a capture" |
| 56 | ends its tail calls |
| 57 | takes `new.target` |
| 58-61 | 15 minus the number of parameters |
| 62 | always 1 |
| 63 | not callable without `new` |

Example *(sample)*: `0x7900000102af1d8c` is closure 1 with its code at offset 0x2af1d8c and 1 parameter.

## Strings

Property names, module paths and function names use **StringID**, a dense number over three ranges. Code that loads a literal uses a separate [constant index](#literal-uses-in-code).

```
0 ... endOfIdentifiers - 1        property names; the ID is also the number of a string header
... + numberOfStringWords         a 32-bit string word in Strings
... + numberOfCodedTexts          a prefix-coded text
```

ID 0 is "no string". A string word has a 24-bit number and flags that say what the number means:

| Flags of the word | Meaning of the number |
|---|---|
| bit 27 clear | string header |
| 27, 31 and 29 | entry of StringConstants: `offset << 7 \| length`, into Text |
| 27 and 31 | coded text |
| 27 alone | word in LongStrings: `offset << 8 \| length`; if the length is 0, the next two words are offset and length |

Bit 24 means UTF-16.

**String headers** in a fixed-address image have the layout of `WTF::StringImpl` (reference count, length, pointer to the characters, hash and flags), so the engine uses them in place without creating anything. A position-independent image uses 8-byte records with a range or a LongStrings index and flags instead.

**Coded texts** are rarely needed at run time, function names for example. They are sorted and compressed twice:

1. Each group of 8 is front coded: a text stores how many characters it shares with the one in front of it.
2. The rest is written in prefix codes (Huffman codes of at most 15 bits) that depend on the previous character. There are 40 classes of previous characters: each lower-case letter, any capital, any digit, a few punctuation marks, everything else. One more code is for the shared lengths.

Since they are compressed, these texts cannot be found by searching the bytes of the image.

### Literal uses in code

The index `n` counts 32-bit words in `StringConstants`, starting at zero. Let `P` be `numberOfPlacedConstants`. The first `P` words pack a Latin-1 range as `offset << 7 | length` into `Text`. The last `P` words are the corresponding hashes. Everything in between is a string word decoded with the flags above. The literal count is therefore `sectionSize / 4 - P`.

With compressed references each constant has a four-byte cell, initially zero. A helper fills it on first use. These are the addresses for the layouts seen here.

| Target | Cell of constant n |
|---|---|
| x86-64 | `r13 + 0x60000 + 4*n` |
| ARM64 Linux | `x26 + 0x6c000 + 4*n` |
| ARM64 macOS | `x26 + 0x60000 + 4*n` |

On ARM64 the loader reads the base displacement from a shared indexed load. A single cell address could fit either layout. There are three forms to look for.

1. **A number passed to a helper.** In `tests/texts.ts`, the last case in `pick` loads constant 10. The register follows from the helper's indexed read. It varies between helpers.

   ```asm
   mov     eax, 0Ah                 ; StringConstant[10] "nothing was picked"
   call    load_string
   ; in load_string
   mov     r11d, [r13+rax*4+60000h]
   ```

   On ARM64 the argument can be `mov w0, #10` or a `movz` / `movk` pair. The helper adds the page displacement to `x26`, then loads `[x17, x0, lsl #2]`.

2. **A direct cell read.** In `tests/loop.ts`, `mov ecx, [r13+60014h]` loads constant 5, `"odd number "`. The following `lea rdx, [r14+rcx*8]` expands the reference. ARM64 adds a page displacement, loads a 32-bit cell and expands it relative to `x25`.
3. **A call on an empty cell.** The helper reads the index through the saved return address. On x86-64 it reads the immediate of a following `test eax, 5`. On ARM64 it reads a raw word and advances the return address by four bytes. The loader records the index in a comment and patches the word to a NOP in the IDA database so analysis can follow the continuation. IDA retains the original bytes. With `-Obun_aot:no-patches`, the loader keeps the original word and adds a code reference from the call to the continuation. Calls that take their index in a register need no patch.

## Shared stubs

A stub that the runtime looks up has a 64-bit key:

| Bits | Field |
|---|---|
| 0-31 | immediate |
| 32 | has an immediate |
| 33-38 | operand register + 1 |
| 39-41 | frame of the caller: has frame, frameless, stub frame, keeps no FPRs |
| 42-47 | count, usually of arguments |
| 48-54 | form |
| 55-63 | family + 1 |

There are 378 families in the engine of the sample. Families, forms and the operations that immediates name are C++ enumerators, and **the image only has their values**. The names come from the engine's sources; see [regenerating the tables](#regenerating-the-engine-tables).

StubAddresses lists only what is looked up by key. *(sample)* That is 2,268 keys at 2,261 addresses, but functions call about 130,000 different addresses in the shared code, and 90% of the calls go to one that is not listed. Most of the rest are small fragments such as this, one of a long row:

```asm
mov   r11d, 870h        ; byte offset in the runtime table: entry 270
jmp   common_tail       ; saves registers, calls it, checks for an exception
```

The image has neither names nor boundaries for them.

### Runtime table

The first word of the [instance](#the-instance) points to a table of pointers into the engine: runtime operations first, then a few thunks and class descriptions, then the raw versions of operations that have a stub in front. *(sample)* 651 entries. Code calls through byte offsets, so entry = offset / 8. The operation in the example is `operationAOTFillWatchedBuiltinValue`.

## Program tables and modules

The ProgramTables section starts with a magic (`0x44505943`), sizes and the closure range. At offset 68 follows a `{offset, count}` for each table. Format 6 and early format 7 have 103 entries, including `staticsLayout`. Later format 7 drops that entry and has 102. Formats 8 and 9 have 103 entries, including `identifiersOfEngineNames`, and format 10 drops that entry. Offsets are relative to the section start. A table can lie outside the section. For example, `shapeSetBits` begins in the constants behind the code.

| Tables | Group | Interesting ones |
|---|---|---|
| 0-26 | objects | `types`, `layouts`, `classes`, `propertyRuns`, `fieldTable`, `allocationRows` |
| 27-44 | functions | `functionNames`, `functionNameGroups`, `functionRecords`, `sourceFunctions`, `closureFacts`, `constructors` |
| 45-65 | operations | property sites, switch tables, templates |
| 66-102 | modules | `modules`, requests, exports |

Table 66, `modules`, has 40-byte rows. These fields matter most:

| Offset | Type | Field |
|---|---|---|
| 0 | u32 | StringID of the path or name |
| 12 | u16 | flags; bit 6 is `IsEntryPoint`, bit 14 `IsOfLibrary` |
| 14 | u8 | bits 0-2: `SourceText`, `CommonJs`, `Data`, `RuntimeSource`, `Runtime`, `External` |
| 15 | Number24 | FunctionID of the body; `0xffffff` none, `0xfffffe` started by compiled code |

The last row is a sentinel. The body is given as a closure entry, which often has no unit. Go through `sourceFunctions` to find the code.

*(sample)* 5,802 modules. 2,071 name a body, and 1,022 of those have a unit of their own.

## Tables that describe running code

The loader does not decode these. They are described because they explain code that looks wrong at first.

### Side tables

Each unit that needs one has a bit stream in SideTables, again in prefix codes, with a separate code for each kind of byte. It holds what an unwinder and a stack trace need: how the frame changes, exception handlers, call sites, the inline frames at a call site and which builtin was called. Every 64 call sites there is a checkpoint, so that a lookup does not decode everything.

### Fault sites

The compiler omits many null checks. It loads through the reference and lets the hardware find out: a load near address 0 raises an access fault, the engine's signal handler looks for the instruction in FaultSites and turns the fault into a JavaScript exception. The lowest 16 KB of the address space are reserved to make that reliable. `stub_ThrowAtFault` is where the handler continues, and nothing calls it directly.

**A load without a check in front does not show that the reference cannot be null.** *(sample)* There are 687,079 such sites.

The same mechanism can interrupt loops, which read from a page that the engine makes inaccessible.

### Frames and stack maps

A frame description is 8 bytes: a mask of saved registers, where they are, and the frame size in units of 16 bytes. FrameMaps tells the garbage collector which stack words hold references at a given return address.

## Reading the machine code

### Registers

| Role | x86-64 | ARM64 |
|---|---|---|
| instance | `r13` | JavaScriptCore's `jitDataRegister` |
| base of the cell cage | `r14` | `x25` |
| `this` | `rax` | `x8` |
| number of arguments | `r10` | `x9` |
| callee | `r8` | `x10` |
| arguments | `rdi`, `rsi`, `rdx`, `rcx` | the C argument registers |

That is the convention for calls through a function object. A direct call to a known function may use `rdi`, `rsi`, `rdx`, `rcx`, `r8`, `r9`, `rax` and `r10`, and pass unboxed doubles in `xmm` registers. `r12` is not preserved by calls between compiled functions. Stubs have their own conventions, up to returning a result in the flags. The loader does not describe these conventions to IDA.

### The instance

`r13` points into the middle of a large structure. The parts around zero:

| Offset | Field |
|---|---|
| -0x28 | `notUndefinedOrNullMask` |
| -0x18 | `builtinCells` |
| -0x08 | the empty string |
| 0x00 | `runtimeTable` |
| 0x08 | `shapeSets` |
| 0x10 | `vm` |
| 0x18 | stack limits; prologues compare `rsp` with the word at 0x28 |
| 0x40 | `slimClosureHeaders[2]` |
| 0x50 | `closureCells` |
| 0x58 | `singleCharacterStrings`, a table of 8-byte pointers |
| 0x60 | `numberTag` |
| 0x68 | `notCellMask` |
| 0x70 | `globalObject` |
| 0x78 | `cellCageBase` |
| 0x88 | `typeStrings[8]`, the results of `typeof` |

They follow from `AOTInstance.h` of the same engine build and match the code where they were compared. Hardened builds of Bun arrange the structure differently.

Module-level variables ("statics") are at large negative offsets, with a byte of card table for each 256 bytes of statics below them. A store to a static that holds a reference comes in two instructions:

```asm
mov   [r13-2DF4D0h], rax       ; the variable
mov   byte ptr [r13-2E1DF5h], 1  ; its card, for the garbage collector
```

### Values and cell references

Boxed values use JavaScriptCore's usual encoding:

| Value | Bits |
|---|---|
| cell (object, string, symbol, ...) | the pointer |
| `null`, `undefined` | 0x02, 0x0a |
| `false`, `true` | 0x06, 0x07 |
| empty | 0x00 |
| int32 | `0xfffe000000000000 \| value` |
| double | bits + 2^49 |

Fields and arguments with a proven type are not boxed. References to cells are mostly stored in **32 bits**: `(pointer - r14) >> 3`, where 3 is `markedBlockCageShift`. So `lea rsi, [r14+rcx*8]` turns a compressed reference into a pointer.

The low 32 bits of `r14` are 0, and the compiler uses that to load small constants: `lea eax, [r14+0Ah]` is `undefined`, in one byte less than a `mov`.

Unboxed fields need their own marks for `undefined`, `null` and "absent". Int32 fields use `INT32_MIN + 2`, `+ 3` and `+ 1`. Double fields use NaNs with payloads (`0x7ffa...`, `0x7ffb...`, `0x7ffc...`).

A test for "is this an object of type X" looks like this:

```asm
test  [r13+68h], rdi          ; notCellMask: is it a cell at all?
jne   short not_a_cell
cmp   byte ptr [rdi+5], 30h   ; JSCell::m_type
```

### A worked example

The start of the main module *(sample)*:

```asm
mov   rax, [r13+32A8h]        ; a table of builtin values, filled on demand
mov   ecx, 0F47h
mov   ebx, ecx
lea   r15, [rax+rbx*8]        ; entry 3911
mov   rax, [r15]
test  rax, rax
jnz   short have_it
mov   eax, 30012E8h
call  sub_E2935B6             ; -> operationAOTFillWatchedBuiltinValue
have_it:
mov   rcx, [r13+58h]          ; singleCharacterStrings
mov   rsi, [rcx+188h]         ; entry 0x31: "1"
mov   r10d, 12B72h            ; StringID
call  sub_E358B6D             ; stores property r10 of rax
```

StringID 0x12b72 is an identifier, so it is string header 0x12b72: `NoDefaultCurrentDirectoryInExePath`. The next lines store `"0"` (entry 0x30) under 0x1320d, `COREPACK_ENABLE_AUTO_PIN`. Together with the names, the object can only be `process.env`:

```js
process.env.NoDefaultCurrentDirectoryInExePath = "1";
process.env.COREPACK_ENABLE_AUTO_PIN = "0";
```

A little later, `mov r10d, 65757274h` is not an ID. It is the text `true`, compared as an immediate.

## What the loader does

| In the image | In IDA |
|---|---|
| header, sections, parts of the code | one segment each, with the right permissions, a repeatable role/range comment and a background color; image base set; program comment describing format, architecture, flags and options |
| compiled functions | functions with exact bounds, and a comment with index, FunctionID, source function, class, kind and `length`; catches and finallys get `FUNC_CATCH`/`FUNC_UNWIND`, non-body entries get `FUNC_LIB` |
| shared stubs with a key | functions named after the key; stubs of families that never return are marked so |
| regular expressions | functions with the pattern and flags as comment |
| strings with text in Text | string literals of 4 bytes and more; StringConstants, StringWords, StringHeaders, LongStrings and Identifiers are named and commented |
| recognized literal uses | an escaped preview and a persistent read reference to the exact text, including short strings, or to the constant word for coded or empty text; calls to constants, places, comparisons and jump tables also get references |
| program tables | names (`pt_modules`) and element counts; metadata tables (modules, modules requests, paths, layouts, allocation forms, object tables, runtime types) get per-row comments, names and references |
| modules that are entry points | entry points, named after the module when its name is known |
| header, string header, runtime table | types `AOTImageHeader`, `AOTStringHeader`, `AOTStringHeaderV9`, `AOTRuntimeTable`, `AOTInstance`, `AOTRecordedOptions`, `AOTImageFlag`, `AOTFieldTableEntry`, `AOTFieldRecordIndex`, `AOTTypedArrayType` |
| machine code in JavaScript functions | operand types/comments for `AOTInstance`, `AOTRuntimeTable` and `JSType` operands, and register variables named after the function, part, stub, thunk, RegExp, FFI or WebAssembly item |
| anchors in pseudocode | `StringConstant[n]` comments on matching expressions, plus `case` labels, `try` braces and property/data comments where the decompiler places them |

### Names

| Name | Meaning |
|---|---|
| `js_module_cli_js` | body of module `cli.js` |
| `js_findIndex`, `js_get_BlockList` | function, getter; setters start with `js_set_` |
| `js_forEach__f302121` | same, where several units share the name; the number is the FunctionID |
| `stub_CallBoxedBuiltin_ArrayPop_n1` | stub: family, form, count, then caller frame, register and immediate where the key has them |
| `stub_..._operationAOT...` | stub that calls this runtime operation |
| `re_1099`, `re_1099_16bit` | code of regular expression 1099 for Latin-1 and UTF-16 subjects |
| `str_<id>_<piece>`, `longstr_<n>`, `strconst_<n>`, `strhash_<n>` | string word pieces, long string ranges, StringConstants rows and their trailing hashes |
| `layoutset_<n>`, `mtdep_<n>`, `type_<n>`, `allocform_<n>`, `module_<n>` | layout sets, method table dependents, runtime type records, allocation forms, modules |
| `faultsites_header`, `fault_checkpoints`, `position_codes`, `side_tables_codes` | headers of the compressed metadata sections |
| `sub_...` | the image has no name; the comment still says what it is |

Characters that cannot be in an identifier become `_`. The comment has the original text.

To see the operations behind table offsets in the decompiler, give the variable for `r13` the type `AOTInstance *`. The type declares only the table, since the rest depends on the build.

### Cost

Original sample measurements before literal recovery, on a desktop machine:

| | Time | Memory of IDA | Database |
|---|---:|---:|---:|
| load, including start of IDA and saving | 21-24 s | 0.8 GB | 1.1 GB |
| complete auto-analysis after that | 34 min, at low priority | 2.5 GB | 2.2 GB |

The database is usable at once, because functions do not depend on the analysis. If you need only part of the program, stop the analysis and let IDA analyze functions as you open them.

The analysis finds the unlisted fragments through the calls to them: 356,344 functions become 484,100.

A separate load of Claude Code 2.1.358 for Linux x86-64 in IDA 9.6 took 24.7 s at `bfb2359` and 31.6 s with literal recovery. Peak resident memory rose from 778 to 881 MiB. Both measurements include startup and saving the database, and exclude autoanalysis.

### Limits

- Literal recovery follows direct control flow from each JavaScript function entry and tracks immediate arguments within a basic block. It can miss indirect branches, unrecognized helper variants and values computed at runtime. It handles both narrow and wide runtime reference tables; some ambiguous assignments remain only warnings. The summary counts unresolved candidates only where a pattern was recognized.
- To look up a property-name StringID, index `StringHeaders` by its ID. Fixed-address images use 24-byte headers. Position-independent images, including format 10, use 8-byte records. On format 10, a recognized comparison against the atom in `image.identifierSlots[id]` gets a comment naming the text and a reference to its record.
- Side tables, stack maps and fault sites are parsed for their headers, bounds and element tables; the compressed per-site streams are not expanded into IDA data items. Runtime types and object tables are summarized row by row, not as full structs with every field typed.
- WebAssembly code only gets a segment.
- Rebasing the database adjusts string-header pointers and metadata references; absolute addresses in tables that the loader did not type are unchanged.
- Stub and built-in names depend on the engine build. Format 7 leaves unlisted stubs unnamed. Format 10 tries the format 8 stub fingerprints and built-in list, and applies names only when the image passes the fit checks.

## Implementation notes

```
src/aot_image.hpp, .cpp    parser; knows nothing of IDA
src/aot_tables.inc         names of enumerators, generated
src/aot_stubs.inc, aot_abi.inc
                           stub tables, instance layouts and constants, generated
src/aot_stub_names.inc, aot_builtins.inc, aot_operations.inc
                           code fingerprints, built-in names, operation names, generated
src/loader.cpp             maps the image and hands it to database.cpp
src/database.cpp           creates segments, functions, entry points and IDA data
src/analysis.cpp           orchestrates tables, stub recognition and code analysis
src/references.cpp         classifies operands and finds literal/table uses
src/annotations.cpp        builds comments, names and references for IDA
src/section_notes.cpp      decodes and annotates header, strings and metadata tables
src/shared_code.cpp, types.cpp, functions.cpp, modules.cpp, objects.cpp
src/fault_sites.cpp, side_table_reader.cpp, source_positions.cpp
                           parsers of the compressed runtime metadata
src/literals.cpp           original literal pass (kept for reference; not built)
tools/aot_dump.cpp         prints what the parser finds
tools/gen_tables.py        generates aot_tables.inc and ABI tables
```

**The input is not trusted.** Every read goes through a bounds check that throws, and nothing is allocated on the word of a count that was not compared with the size of its section. An error in the header fails the load. An error in one table becomes a warning, and the rest of the image still loads.

**Format versions.** The loader accepts formats 6 through 10. Format 7 has two layouts. The 103-entry program directory goes with a 32-byte `LayoutData`, and the 102-entry directory goes with a 28-byte record. Format 9 uses reordered StringHeaders and can store position-independent records. Format 10 is always position-independent and stores StringHeaders as 8-byte `ImageStringRecord` rows. The runtime materializes atoms for text identifiers and resolves symbols and private names by their key kind. The loader validates `identifiersByHash` and recognizes inline identifier comparisons through `image.identifierSlots`.

**Names of enumerators can be wrong even if the version is right**, because enumerators move whenever somebody adds a stub family. The loader therefore tests a set of names against the image: each stub key must have a family, form, count and frame that exist, and no bit of `entriesUsed` may be set behind the last known entry. If no set fits, stubs and the runtime table stay without names and the output window says so. All else still works.

**Three things about IDA** that are not obvious from the SDK:

1. `add_func_ex` refuses an explicit end if there is no instruction at the start yet, so the loader creates the first one.
2. Stubs are created from the last to the first. A stub can run into the next one, which would otherwise become part of it. Doing the same for all functions is correct too, but makes loading four times slower.
3. The end of a stub is left to IDA. The next *listed* stub is not where it ends. Treating it so puts unlisted fragments inside `stub_HandleException`, which never returns. IDA then assumes the same of the fragments and cuts their callers short.

**IDA versions.** The loader calls `add_segm_ex` and `add_func_ex`, which SDK 9.4 deprecates. Their replacements do not exist in IDA 9.3. With the old functions, one binary serves 9.3 and 9.6.

### Regenerating the engine tables

If the output window says that the stubs are of an unknown engine, get the sources of `Source/JavaScriptCore/aot` from oven-sh/WebKit at the commit the executable was built from, and run:

```sh
tools/gen_tables.py --stubs src/aot_stubs.inc --operations src/aot_operations.inc \
    6=<checkout>/Source/JavaScriptCore/aot 7=<checkout>/... 8=<checkout>/... 10=<checkout>/... > src/aot_tables.inc
tools/gen_abi.py 6=<checkout>/Source/JavaScriptCore 7=<checkout>/... 8=<checkout>/... 8=<second 8 checkout>/... 10=<checkout>/... > src/aot_abi.inc
make build
```

The generator header comments have the exact commits used for each file in this repository.

The generator reads the enumerators from the `.def` files and headers. Its header comment has the commits of the tables in this repository. The names in `aot_tables.inc` are from oven-sh/WebKit, which is under the BSD-2-Clause license.

### Supporting a new format version

1. Compare `image/AOTImageFormat.h`, `image/AOTImageText.h`, `image/AOTPrefixCode.h`, `object/AOTProgramTables.h`, `object/AOTFunctionData.h`, `object/AOTLayoutData.h`, `runtime/AOTModuleData.h`, `runtime/AOTRegExpRecord.h`, `runtime/AOTInstanceLayout.h`, `runtime/AOTInstance.h` and `stubs/AOTStubKey.h` with the last supported version.
2. Check the tables in `aot_image.cpp` (`read_header`, `read_tables`, `string_header`, `texts`) and the version-aware offsets in `instance.cpp`, `objects.cpp` and `operation_data.cpp`. Add a `KnownField` column in `instance.cpp` if instance fields moved.
3. Generate names with `tools/gen_tables.py`, layouts and constants with `tools/gen_abi.py` (including `--stubs`), and stub/built-in tables if the version has builds for them. Raise `last_supported_version`, add the version to `README.md`, and look at `aot_dump --items` before you open IDA. A wrong layout shows quickly: starts that do not ascend, or strings that are not text.

## What was verified, and what was not

Checked with the sample:

- Function starts, FunctionIDs, source functions and names are identical to those of an independent implementation in Python, for all 326,303 units.
- After loading, all 356,344 functions exist in IDA with the bounds from the image, in IDA 9.3 and 9.6.
- After a complete analysis in 9.6 they all still exist. Two ends moved by 2 bytes, past a call that never returns.
- IDA then considers 7,967 JavaScript functions to never return. A separate control-flow walk that starts from the `D6` bytes confirms 7,964 of them. The other 3 may be wrong.
- All 2,268 stub keys fit the names for format 6, and the last used runtime entry is the last known one.
- 867 randomly damaged images were parsed with AddressSanitizer and UndefinedBehaviorSanitizer, without a finding.

### Additional images

[gua1 reported the literal access patterns and parser results in issue #1](https://github.com/19h/ida-bun-aot-loader/issues/1). Their checks used `aot_dump` at `bfb2359` and a separate reader for function boundaries. The following results come from repeating the extraction, parser checks and IDA imports on Linux. All eight images parsed without warnings. A separate Python reader agreed on every JavaScript function start and end.

| Image | Format | Addressing | JS functions parsed | Distinct constants referenced / total | References |
|---|---:|---|---:|---:|---:|
| `texts.ts`, Linux x86-64 and ARM64, each | 8 | fixed | 5 | 14 / 14 | 14 |
| `loop.ts`, Linux x86-64 and ARM64, each | 8 | fixed | 16 | 7 / 7 | 14 |
| `texts.ts`, Linux x86-64 and ARM64, each | 10 | position-independent | 5 | 14 / 14 | 14 |
| `loop.ts`, Linux x86-64 and ARM64, each | 10 | position-independent | 16 | 7 / 7 | 14 |
| Claude Code 2.1.358, Linux x86-64 | 6 | fixed | 326,311 | 149,070 / 208,415 | 411,006 |
| same, Linux ARM64 | 6 | fixed | 325,540 | 156,137 / 208,415 | 423,064 |
| same, macOS ARM64 | 6 | position-independent | 327,278 | 157,871 / 211,263 | 426,748 |
| same, Windows x86-64 | 6 | position-independent | 326,579 | 148,843 / 208,023 | 411,214 |

The format 8 examples were compiled with Bun 1.5.0 on Linux, using QEMU for ARM64. In IDA 9.6 the tests check function bounds, literal values, reference targets and ARM64 inline indices before and after autoanalysis, on reanalysis and after reopening. IDA 9.3 also retained all 14 references after analysis of x86-64 `texts.ts` and ARM64 `loop.ts`. For the four large images the reference counts are observations at load time. They give no independent measure of how many uses the pass missed.

Bun preview `e82bb3811` compiled the format 10 examples. On both architectures IDA 9.6 labeled the comparisons against `"marmalade"`, `"gooseberry"` and `"elderflower"` in `loop.ts` and linked each to its StringHeaders record. The comments and references survived autoanalysis and reopening. These three identifier comparisons are counted separately from the string constants in the table. The preview also reported unmatched stub and built-in names. [Bun preview build](https://github.com/oven-sh/bun/pull/51583)

On the macOS ARM64 image, IDA 9.6 failed to create one JavaScript function and 21 shared stubs. The same 22 entries failed at `bfb2359`. They contain `FJCVTZS`, which the ARM processor module did not decode in this test. The literal pass can follow execution past that instruction. All other recorded entries in the four large images were present at import, with matching ends wherever the image specifies one.

The integration suite also converts the format 8 `texts.ts` image to formats 7 and 10. Format 7 coverage uses converted fixtures and the two upstream directory definitions. An engine-built format 7 image, WebAssembly images, and native IDA imports on Windows and macOS remain unverified.

### Running the tests

`ctest --test-dir build --output-on-failure` runs the in-memory parser tests after `make build`. To include the examples and the converted format 7/10 tests, supply IDA with IDAPython, Python 3 and Bun 1.5.0. The tests use a temporary loader directory and database.

```sh
cmake -S . -B build -DBUNAOT_TEST_IDAT=/path/to/idat -DBUNAOT_TEST_BUN=/path/to/bun
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

For ARM64 under QEMU, pass the command as a CMake list, for example `-DBUNAOT_TEST_BUN='qemu-aarch64;-L;/usr/aarch64-linux-gnu;/path/to/arm64/bun'`.

## References

- [oven-sh/WebKit, `Source/JavaScriptCore/aot`](https://github.com/oven-sh/WebKit/tree/6b9bb889bd65b790a1c2b4ca0bad8f9f58797d92/Source/JavaScriptCore/aot), at the commit of the sample's engine. Its `README.md` describes the compiler.
- [Early format 7 layout](https://github.com/oven-sh/WebKit/tree/57ca0aca91b8eff5bda32284ac723d3b6c154d7e/Source/JavaScriptCore/aot), [later format 7 layout](https://github.com/oven-sh/WebKit/tree/10a8e1c69ff0cb8ff12985b76a13a181c47772bd/Source/JavaScriptCore/aot) and [format 10 layout](https://github.com/oven-sh/WebKit/tree/0820451bc8418dc4e1c6c3e0abd991621484276a/Source/JavaScriptCore/aot).
- [Format 8 string encoding](https://github.com/oven-sh/WebKit/blob/30fda2041ad716a800f28052693172d0655822e1/Source/JavaScriptCore/aot/image/AOTImageText.h) and [instance layout](https://github.com/oven-sh/WebKit/blob/30fda2041ad716a800f28052693172d0655822e1/Source/JavaScriptCore/aot/runtime/AOTInstanceLayout.h).
- `image/AOTImageFormat.h`: header, sections, function tables
- `image/AOTImageText.h`, `image/AOTPrefixCode.h`: strings
- `object/AOTProgramTables.h`, `object/AOTFunctionData.h`, `runtime/AOTModuleData.h`: program tables
- `object/AOTClosureWord.h`, `stubs/AOTStubKey.h`: the two packed words
- `stubs/AOTConvention.h`, `stubs/AOTStubRegisters.h`, `runtime/AOTInstance.h`: conventions of compiled code

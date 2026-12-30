[← Documentation home](../../README.md) · [Engine tables](engine-tables.md) · [BUNAOT01](../specifications/bunaot/README.md)

# New format version

A new version means that the layout of the image changed. New names alone do not change it, and need only new
[engine tables](engine-tables.md).

## Compare the sources

Get `Source/JavaScriptCore/aot` of oven-sh/WebKit at the commit of the new engine. Compare these files with the last supported
version:

| File | Look for |
| --- | --- |
| `image/AOTImageFormat.h` | `formatVersion`, header fields, sections |
| `image/AOTImageText.h`, `image/AOTPrefixCode.h` | String records, codes |
| `object/AOTProgramTables.h` | Order and types of the tables |
| `object/AOTFunctionData.h`, `AOTLayoutData.h`, `AOTClosureWord.h` | Record sizes, bits |
| `runtime/AOTOperationData.h` | Literals and requests |
| `runtime/AOTInstanceLayout.h`, `AOTInstance.h` | Parts, members |
| `stubs/AOTStubKey.h`, `AOTConvention.h` | Bits of a key, registers |

## Places in the loader

These depend on the version today.

| File | What |
| --- | --- |
| `aot_image.cpp` | Supported range, header address, string headers, identifiers, format 7 variants |
| `aot_image.hpp` | `string_records`, `reordered_string_headers`, `layout_record_size` |
| `operation_data.cpp` | Bits of literals |
| `instance.hpp`, `instance.cpp` | Column of `members_of_instance` |
| `engine_instance.cpp`, `types.cpp`, `builtins.cpp`, `stub_recognition.cpp` | Which tables a version borrows |
| `stub_prototypes.cpp` | Conventions before format 7 |
| `function_walk.hpp`, `reference_comments.cpp`, `numbers.cpp` | Identifier comparisons |
| `database.cpp` | Rebasing |

`grep -n 'format_version\|string_records\|reordered_string' src/*.cpp src/*.hpp` lists them.

## Steps

1. Generate the tables with the new version in addition to the others.
2. Adapt the parser, then raise `last_supported_version` in `aot_image.cpp`.
3. Run `aot_dump --items --tables` on an image. A wrong layout is easy to see: starts that do not ascend, texts that are not text,
   tables outside of their section.
4. Run it with `--notes` and read the comments of one function whose source you have.
5. Load the image in IDA.
6. Add fixtures. [`tests/formats.py`](../../tests/formats.py) converts the image of format 8 to other versions, for
   cases where no engine build is available.
7. Update the [version matrix](../specifications/bunaot/README.md), the pages of the changed parts,
   [Sources](../specifications/bunaot/sources.md) and [Verification](../verification.md).

Do not weaken a bounds check to make an image load. If a check fails, the layout is wrong.

"""Check the same compiled example as formats 7 and 10, converted from the format 8 image of Bun 1.5.0."""
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

import fixtures

SECTIONS = 28
STRINGS, TEXT, IDENTIFIERS, STRING_CONSTANTS, STRING_HEADERS = 11, 13, 14, 15, 17
PROGRAM_TABLES, STUB_ADDRESSES = 22, 23
ENTRIES_USED = 388
SIZE_BEHIND_ENTRIES_USED = (20 + 1 + 7) * 4
COUNT_WORDS = 8
OLD_STRING_HEADER = 24
NEW_STRING_RECORD = 8
PROGRAM_TABLE_RANGES = 68
FORMAT8_PROGRAM_TABLES = 103
IDENTIFIERS_OF_ENGINE_NAMES = 54


def section(data, index):
    return struct.unpack_from('<II', data, 112 + index * 8)


def counts(data):
    sh_size = section(data, STRING_HEADERS)[1]
    id_size = section(data, IDENTIFIERS)[1]
    strings_size = section(data, STRINGS)[1]
    constants_size = section(data, STRING_CONSTANTS)[1]
    stubs_size = section(data, STUB_ADDRESSES)[1]
    for words in range(1, 129):
        end = ENTRIES_USED + words * 4 + SIZE_BEHIND_ENTRIES_USED
        if end > len(data):
            break
        word = [struct.unpack_from('<I', data, end - (COUNT_WORDS - i) * 4)[0] for i in range(COUNT_WORDS)]
        if (word[4] * OLD_STRING_HEADER == sh_size and word[3] <= word[4] and word[3] <= id_size
                and word[5] * 4 <= strings_size and word[7] * 8 <= constants_size
                and word[0] * 16 <= stubs_size):
            return end, word
    raise AssertionError('cannot find the counts of the image')


def remove_engine_names_table(data):
    offset, size = section(data, PROGRAM_TABLES)
    assert struct.unpack_from('<I', data, offset)[0] == 0x44505943
    ranges = [struct.unpack_from('<II', data, offset + PROGRAM_TABLE_RANGES + index * 8)
              for index in range(FORMAT8_PROGRAM_TABLES)]
    ranges = ranges[:IDENTIFIERS_OF_ENGINE_NAMES] + ranges[IDENTIFIERS_OF_ENGINE_NAMES + 1:]
    for index, range_ in enumerate(ranges):
        struct.pack_into('<II', data, offset + PROGRAM_TABLE_RANGES + index * 8, *range_)
    struct.pack_into('<II', data, offset + PROGRAM_TABLE_RANGES + len(ranges) * 8, 0, 0)


def as_format7(image):
    data = bytearray(image)
    struct.pack_into('<I', data, 72, 7)
    remove_engine_names_table(data)
    return data


def as_format10(image):
    data = bytearray(image)
    address = struct.unpack_from('<Q', data, 56)[0]
    struct.pack_into('<I', data, 72, 10)
    struct.pack_into('<Q', data, 56, 0)  # unused in format 10
    remove_engine_names_table(data)

    text_offset = section(data, TEXT)[0]
    sh_offset, sh_size = section(data, STRING_HEADERS)
    _, word = counts(data)
    end_headers = word[4]
    assert sh_size == end_headers * OLD_STRING_HEADER
    old_headers = bytes(data[sh_offset:sh_offset + sh_size])
    new_size = end_headers * NEW_STRING_RECORD
    data[sh_offset:sh_offset + new_size] = bytes(new_size)
    for identifier in range(end_headers):
        length = struct.unpack_from('<I', old_headers, identifier * 24 + 4)[0]
        if not length:
            continue
        characters = struct.unpack_from('<Q', old_headers, identifier * 24 + 8)[0]
        flags = struct.unpack_from('<I', old_headers, identifier * 24 + 16)[0]
        relative = characters - (address + text_offset)
        assert 0 < length <= 255 and 0 <= relative < 1 << 24
        is_16bit = not (flags & 4)  # WTF StringImpl::flagIs8Bit
        hash_ = (flags >> 8) & 0xffffff  # StringImpl::s_flagCount
        record_flags = hash_ | (1 << 28) | ((1 << 24) if is_16bit else 0)
        struct.pack_into('<II', data, sh_offset + identifier * NEW_STRING_RECORD,
                         (relative << 8) | length, record_flags)
    struct.pack_into('<II', data, 112 + STRING_HEADERS * 8, sh_offset, new_size)
    return data


def check_summary(dump, path, version):
    output = subprocess.check_output([dump, path], encoding='utf-8')
    lines = output.splitlines()
    assert f'format {version}' in lines, lines[:5]
    assert 'program_tables 102' in lines, lines
    assert not any(line.startswith('warning ') for line in lines), [line for line in lines if line.startswith('warning ')]
    notes = subprocess.check_output([dump, path, '--notes'], encoding='utf-8')
    line = 'StringHeader 0x1 Symbol.iterator [well-known symbol]'
    if version == 10:
        line += ' [atom]'  # format 10 derives the atom flag from the identifier number
    assert line in notes, [text for text in notes.splitlines() if text.startswith('comment @1c6')][:5]


def check_bad_hash_table(dump, image, directory, name, change):
    data = bytearray(image)
    offset, _ = section(data, PROGRAM_TABLES)
    table_offset, _ = struct.unpack_from('<II', data, offset + PROGRAM_TABLE_RANGES + 52 * 8)
    change(data, offset + table_offset)
    path = directory / (name + '.bin')
    path.write_bytes(data)
    result = subprocess.run([dump, path], capture_output=True, text=True)
    output = result.stdout + result.stderr
    assert 'the table identifiersByHash is not well formed' in output, (name, output)


def main():
    dump, loader, idat, *bun = sys.argv[1:]
    source = Path(__file__).with_name('texts.ts').resolve()
    values = fixtures.expected_values('texts', source)
    with tempfile.TemporaryDirectory() as tmp:
        directory = Path(tmp)
        executable = directory / 'texts'
        subprocess.run([*bun, 'build', '--compile', '--aot', '--outfile', executable, source], check=True)
        original = fixtures.extract(executable)
        for version, convert in [(7, as_format7), (10, as_format10)]:
            image = convert(original)
            path = directory / f'texts_f{version}.bin'
            path.write_bytes(image)
            check_summary(dump, path, version)
            report = fixtures.inspect_image(dump, path, values)
            (directory / f'format{version}').mkdir()
            fixtures.run_ida(directory / f'format{version}', loader, idat, path, report)
            if version == 10:
                # The identifier hash table has a new well-formedness check in format 10.
                check_bad_hash_table(dump, image, directory, 'bad_buckets',
                    lambda data, at: struct.pack_into('<I', data, at + 4, 3))
                check_bad_hash_table(dump, image, directory, 'bad_number_bits',
                    lambda data, at: struct.pack_into('<I', data, at + 8, 0))


if __name__ == '__main__':
    main()

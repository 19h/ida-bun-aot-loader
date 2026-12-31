"""Rebuild gua1's examples and check the loader in a temporary IDA directory."""
import json
import mmap
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile


def extract(executable):
    with executable.open('rb') as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as data:
        pos = data.find(b'BUNAOT01')
        while pos >= 0:
            size, code, length = struct.unpack_from('<3Q', data, pos + 32)
            if code + length <= size <= len(data) - pos and data[pos + 72:pos + 76] == b'\x08\0\0\0':
                return data[pos:pos + size]
            pos = data.find(b'BUNAOT01', pos + 1)
    raise ValueError('expected Bun 1.5.0 format 8')


def expected_values(name, source):
    if name == 'direct':
        return ['bad quince', 'ripe medlar']
    if name == 'loop':
        return ['plum compote', ', ', 'quince jelly', 'unlabelled jar', 'even number ', 'odd number ', ' of ']
    return [
        'second marmalade', 'first marmalade', 'third marmalade', 'unknown animal: ',
        'walrus', 'hello ', 'tall and thin heron', 'large and slow walrus', 'the heron was picked',
        'the walrus was picked', 'nothing was picked', 'a snowman ☃ and a comet ☄',
        re.search(r'return "(This sentence.*?)"', source.read_text()).group(1), 'could not describe it',
    ]


def inspect_image(dump, path, values):
    data = path.read_bytes()
    output = subprocess.check_output([dump, path, '--string-constants', '--items'], encoding='utf-8')
    warnings = [line for line in output.splitlines() if line.startswith('warning ')]
    # The wide-reference classification can resolve the one ambiguous comparison in loop.ts, so allow no warning too.
    assert len(warnings) <= (1 if len(values) == 7 else 0), warnings
    constants = []
    functions = []
    for line in output.splitlines():
        if line.startswith('item function '):
            functions.append([int(x, 16) for x in line.split()[3:5]])
        if line.startswith('constant '):
            _, index, _, offset, storage, encoding, address, length, quoted = line.split(' ', 8)
            assert int(index) == len(constants)
            assert int(offset, 16) == struct.unpack_from('<I', data, 112 + 15 * 8)[0] + 4 * int(index)
            start = int(address, 16)
            value = data[start:start + int(length)].decode('utf-16le' if encoding == 'utf16' else 'latin1')
            assert value == json.loads(quoted) == values[int(index)]
            constants.append([start, quoted])
    assert len(constants) == len(values)
    functions_expected, uses = {14: (5, 14), 7: (16, 14), 2: (2, 2)}[len(values)]
    assert len(functions) == functions_expected
    items = [line.split(' ', 6) for line in output.splitlines() if line.startswith(('item stub ', 'item thunk '))]
    stubs = [[int(item[3], 16), item[5]] for item in items if item[5] != '-']
    return dict(constants=constants, functions=functions, stubs=stubs, uses=uses, arm=data[90] == 0)


def inspect_direct_calls(dump, path, report):
    """What the analysis knows about the calls in direct.ts."""
    lines = subprocess.check_output([dump, path, '--items', '--notes'], encoding='utf-8').splitlines()
    items = [line.split(' ', 6) for line in lines if line.startswith('item ')]
    stub, = [item[3] for item in items if item[5] == 'stub_CallDirectFunction_WithHostFrame']
    prototype, = [line for line in lines if line.startswith(f'prototype {stub} ')]
    places = (['X4', 'X3', 'X1', 'X2', 'X0', 'X9'] if report['arm'] else ['r8', 'rcx', 'rsi', 'rdx', 'rdi', 'r10'])
    parameters = ['JSValue callee', 'JSValue thisValue', 'const JSValue *arguments', 'unsigned int argumentCount',
                  'JSGlobalObject *globalObject', 'AOTDirectFunctionOffset functionOffset']
    expected = ', '.join(f'{parameter}@<{place}>' for parameter, place in zip(parameters, places))
    assert prototype.endswith(f'({expected})'), prototype
    # Compiled code keeps the global object there during the call.
    assert 'r12' not in prototype, prototype
    assert not [line for line in lines if line.startswith(f'undeclared {stub} ')]
    natives = {line.split()[0] for line in lines if line.startswith('  native_')}
    assert natives == {'native_console_log', 'native_console_error'}, natives
    arrays = [line.split()[1:] for line in lines if line.startswith('stack_array ')]
    assert [(int(function, 16), count) for function, _, count in arrays] == [(report['functions'][0][0], '3')], arrays
    # On ARM64 the code puts the number together itself.
    assert report['arm'] or any('JSInt_minus_200 = 0xfffe0000ffffff38' in line for line in lines)


def check_lookalikes(directory, path, loader, idat, report):
    # A disposable copy of loop.ts. Feed a real helper valid, clobbered,
    # out-of-range and ambiguous arguments. Never execute the modified image.
    data = bytearray(path.read_bytes())
    code = struct.unpack_from('<Q', data, 40)[0]
    start, end = report['functions'][0]
    body = bytearray()
    if report['arm']:
        def words(*ops):
            return struct.pack(f'<{len(ops)}I', *ops)

        # Find LDR W16,[X17,X12,LSL #2] in the shared code.
        helper = data.index(words(0xb86c7a30, 0x34000070), code, code + start) - 4

        def call():
            return words(0x94000000 | (((helper - code - start - len(body)) // 4) & 0x3ffffff))

        body += words(0xd28000ac, 0xf2a0000c, 0xaa0003e1)  # MOVZ/MOVK X12, #5 and an unrelated move
        body += words(0x1e7e0000)  # FJCVTZS W0,D0 leaves X12 alone
        body += call()
        body += words(0x528000ac, 0x2a0103ec)  # overwrite W12 from W1
        body += call()
        body += words(0x528000ec)  # first hash
        body += call()
        body += words(0x54000040, 0x528000ac)  # branch to BL, bypassing MOV
        body += call()
        body += words(0x9141b340, 0xb9401400, 0xd65f03c0)  # missing expansion
    else:
        helper = data.index(bytes.fromhex('45 8b 9c 95 00 00 06 00 45 85 db'), code, code + start)

        def call():
            return struct.pack('<Bi', 0xe8, helper - code - start - len(body) - 5)

        body += bytes.fromhex('ba 05 00 00 00 48 89 f9')  # MOV EDX,5 ; MOV RCX,RDI
        body += call()
        body += bytes.fromhex('ba 05 00 00 00 b2 01')  # clobber DL
        body += call()
        body += bytes.fromhex('ba 07 00 00 00')  # first hash
        body += call()
        body += bytes.fromhex('74 05 ba 05 00 00 00')  # jump over MOV
        body += call()
        body += bytes.fromhex('a9 05 00 00 00 41 8b 8d 14 00 06 00 c3')  # unrelated TEST and load
    assert len(body) < end - start
    data[code + start:code + end] = body + b'\xcc' * (end - start - len(body))
    directory.mkdir()
    image = directory / 'lookalikes.bin'
    image.write_bytes(data)
    run_ida(directory, loader, idat, image, dict(report, probe=True, functions=[[start, end]]))


def run_ida(directory, loader, idat, image, report, plugin=None):
    for kind, module in ('loaders', loader), ('plugins', plugin):
        if module:
            (directory / kind).mkdir()
            shutil.copy(module, directory / kind)
    env = os.environ.copy()
    # Use this build without installing it. Retain the user's IDA configuration.
    env['IDAUSR'] = os.pathsep.join([str(directory), env.get('IDAUSR', str(Path.home() / '.idapro'))])
    env['BUNAOT_REPORT'] = str(directory / 'report.json')
    Path(env['BUNAOT_REPORT']).write_text(json.dumps(report))
    script = Path(__file__).with_name('verify_ida.py').resolve()
    db = directory / 'test.i64'
    for stage, args in [('load', [f'-o{db}', image]), ('reopen', [db])]:
        log = directory / (stage + '.log')
        result = subprocess.run([idat, '-A', f'-L{log}', f'-S"{script}"', *args], env=env, cwd=directory)
        messages = log.read_text(errors='replace')
        if result.returncode or 'LITERAL CHECK PASSED' not in messages:
            raise RuntimeError(messages[-5000:])
        if report.get('probe'):
            break


if __name__ == '__main__':
    name, dump, loader, plugin, idat, *bun = sys.argv[1:]
    source = Path(__file__).with_name(name + '.ts').resolve()
    with tempfile.TemporaryDirectory() as tmp:
        directory = Path(tmp)
        executable = directory / (name + ('.exe' if os.name == 'nt' else ''))
        subprocess.run([*bun, 'build', '--compile', '--aot', '--outfile', executable, source], check=True)
        path = directory / 'image.bin'
        path.write_bytes(extract(executable))
        report = inspect_image(dump, path, expected_values(name, source))
        if name == 'direct':
            inspect_direct_calls(dump, path, report)
            report['pseudocode'] = True
        run_ida(directory, loader, idat, path, report, plugin)
        if name == 'loop':
            check_lookalikes(directory / 'probe', path, loader, idat, report)

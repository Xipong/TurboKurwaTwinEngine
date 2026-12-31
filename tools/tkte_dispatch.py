"""Check the emitted boot map and dispatch ABI against the original ELF32.

This is an independent reader of eerecomp's output, not a second generator.
Adapters admit the particular executable and own filesystem and cache policy.
"""
import hashlib
import re
import struct

UNIT = re.compile(r'unit_([0-9A-F]{4})\.cpp')
_RAM = 32 << 20
_SCRATCH = 16 << 10


def describe(image):
    if len(image) < 52 or image[:6] != b'\x7fELF\x01\x01':
        raise ValueError('expected little-endian ELF32')
    entry, phoff = struct.unpack_from('<II', image, 24)
    stride, count = struct.unpack_from('<HH', image, 42)
    if stride < 32 or phoff + count * stride > len(image):
        raise ValueError('invalid program header table')
    executable, placements = [], []
    for i in range(count):
        kind, offset, va, _, size, mem, flags, _ = struct.unpack_from('<8I', image, phoff + i * stride)
        if kind != 1:
            continue
        # Placement::map uses physical addresses, not the mirrored EE load/store offset.
        scratch = 0x70000000 <= va < 0x70000000 + _SCRATCH
        at = va
        if scratch:
            at -= 0x70000000
        elif 0x80000000 <= va < 0xc0000000:
            at &= 0x1fffffff
        elif va >> 28 in (2, 3):
            at &= 0x0fffffff
        if not scratch and not size and at >= _RAM:
            continue
        if size > mem or offset + size > len(image) or at + mem > (_SCRATCH if scratch else _RAM):
            raise ValueError('invalid PT_LOAD extent')
        placements.append([offset, size, at, mem, scratch])
        if size and flags & 1 and va < _RAM:
            executable.append([va, va + size])
    if entry % 4 or not any(lo <= entry and entry + 4 <= hi for lo, hi in executable):
        raise ValueError('entry is not a file-backed executable word')
    return {'sha256': hashlib.sha256(image).hexdigest(), 'size': len(image), 'entry': entry,
            'executable': executable, 'placements': placements}


def _check_layout(table, image):
    marker = 'ps2::ee::ImageLayout ps2::ee::compiled_image() {'
    if table.count(marker) != 1:
        raise ValueError('missing compiled EE image')
    expected = ['static constexpr Placement segments[] = {']
    for offset, size, at, mem, scratch in image['placements']:
        fields = [f'0x{x:08X}u' for x in (offset, size, at, mem)]
        expected.append('{' + ', '.join([*fields, 'true' if scratch else 'false']) + '},')
    expected.extend(['};', 'return {0x%08Xu, %dull, segments};' % (image['entry'], image['size']), '}'])
    if table.split(marker)[1].split() != ' '.join(expected).split():
        raise ValueError('compiled EE entry, source size or ordered PT_LOAD map differs from ELF')


def check_dispatch(names, read, image):
    """Check actual emitted members before publication. Read only the boot unit body."""
    units = sorted(m[1] for name in names if (m := UNIT.fullmatch(name)))
    if not units or 'units.hpp' not in names or 'table.cpp' not in names:
        raise ValueError('missing generated EE sources')
    table = read('table.cpp').decode('ascii')
    header = read('units.hpp').decode('ascii')
    _check_layout(table, image)
    body = re.search(r'const ps2::UnitInfo kUnits\[\] = \{\n(.*?)\n\};', table, re.S)
    if not body:
        raise ValueError('missing EE dispatch table')
    rows = []
    for index, line in enumerate(body[1].splitlines()):
        if line.strip() == '{},':
            continue
        row = re.fullmatch(r'\s*\{0x([0-9A-F]{8})u, (\d+)u, &unit_([0-9A-F]{4}), entries_\3\},', line)
        if not row:
            raise ValueError('invalid EE dispatch row')
        rows.append((index, int(row[1], 16), int(row[2]), row[3]))
    if ([r[3] for r in rows] != units or re.findall(r'void unit_([0-9A-F]{4})\(', header) != units or
            re.findall(r'extern const std::uint16_t entries_([0-9A-F]{4})\[\];', header) != units):
        raise ValueError('generated EE dispatch inventory mismatch')
    size = rows[0][2]
    if size < 4 or size & (size - 1):
        raise ValueError('invalid EE dispatch unit size')
    ranges = image['executable']
    origin = min(lo for lo, _ in ranges) & -size
    for index, base, width, unit in rows:
        if (width != size or base != origin + int(unit, 16) * size or base != rows[0][1] + index * size or
                not any(base < hi and base + size > lo for lo, hi in ranges)):
            raise ValueError(f'EE unit {unit} outside executable mapping or misplaced')
    entry = image['entry']
    boot = f'{(entry - origin) // size:04X}'
    if boot not in units:
        raise ValueError('missing boot unit')
    source = read(f'unit_{boot}.cpp').decode('ascii')
    array = re.search(rf'const std::uint16_t entries_{boot}\[{size // 4}\] = \{{([^}}]*)\}};', source)
    ids = array[1].split(',') if array else []
    slot = (entry % size) // 4
    dispatch = ids[slot].strip() if slot < len(ids) else ''
    label = f'L_{entry:08X}'
    if (not re.fullmatch(r'[1-9][0-9]*', dispatch) or int(dispatch) > 65535 or
            re.findall(rf'^\s*case {dispatch}u: goto (L_[0-9A-F]{{8}});', source, re.M) != [label] or
            source.count('\n' + label + ':\n') != 1):
        raise ValueError('missing EE entry dispatch')
    return {'entry': entry, 'unit_size': size, 'units': len(units)}

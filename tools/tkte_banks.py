"""Lossless native image banks. Offsets refer to file bytes, not guest addresses.

Bank IDs follow the adapter's mapping order, starting at one. Both the extent
list and each bank's payload follow file order. No paths come from the image.
"""
import struct

_PREFIX = struct.Struct('<8sII')
_EXTENT = struct.Struct('<III')  # bank ID, offset, length
_LIMIT = 64 << 20
_MEMORY_LIMIT = _LIMIT + _PREFIX.size


def _layout(memory, banks, magic, size):
    if len(magic) != 8 or not 0 < size <= _LIMIT:
        raise ValueError('invalid program image magic or size')
    if not memory or memory in banks or any(not name or not spans for name, spans in banks.items()):
        raise ValueError('invalid program bank declaration')
    entries = sorted((offset, length, i) for i, spans in enumerate(banks.values(), 1)
                     for offset, length in spans)
    header = bytearray(_PREFIX.pack(magic, size, len(entries)))
    cursor = total = 0
    for offset, length, i in entries:
        if offset < cursor or length <= 0 or offset + length > size:
            raise ValueError('overlapping or invalid program bank')
        header.extend(_EXTENT.pack(i, offset, length))
        cursor = offset + length
        total += length
    if len(header) + size - total > _MEMORY_LIMIT:
        raise ValueError('program memory component too large')
    return header, entries, size - total


def split(elf: bytes, memory: str, banks: dict, magic: bytes) -> dict[str, bytes]:
    header, entries, _ = _layout(memory, banks, magic, len(elf))
    paths = (memory, *banks)
    parts = {memory: header}
    cursor = 0
    for offset, length, i in entries:
        parts[memory].extend(elf[cursor:offset])
        cursor = offset + length
        parts.setdefault(paths[i], bytearray()).extend(elf[offset:cursor])
    parts[memory].extend(elf[cursor:])
    return {path: bytes(data) for path, data in parts.items()}


def restore(read, memory: str, banks: dict, magic: bytes, size: int | None, *, allow_flat=False) -> bytes:
    """Verify a known partition before reading any extra bank. The caller authenticates content.

    None is for unpartitioned images only. With a fixed schema, allow_flat
    additionally admits unpartitioned fixtures of a *different* logical size.
    """
    data = read(memory, _MEMORY_LIMIT)
    if len(data) < _PREFIX.size:
        raise ValueError('truncated program image')
    _, actual, _ = _PREFIX.unpack_from(data)
    if size is None:
        if banks:
            raise ValueError('partitioned program requires expected size')
    elif actual != size:
        if not allow_flat:
            raise ValueError('wrong program image size')
        banks = {}
    header, entries, payload = _layout(memory, banks, magic, actual)
    if len(data) != len(header) + payload or not data.startswith(header):
        raise ValueError('program image layout or size mismatch')
    image = bytearray(actual)
    cursor, at = 0, len(header)
    for offset, length, _ in entries:
        end = at + offset - cursor
        image[cursor:offset] = data[at:end]
        at, cursor = end, offset + length
    image[cursor:] = data[at:]
    for path, spans in banks.items():
        bound = sum(n for _, n in spans)
        bank = read(path, bound)
        if len(bank) != bound:
            raise ValueError(f'wrong program bank size: {path}')
        at = 0
        for offset, length in sorted(spans):
            image[offset:offset+length] = bank[at:at+length]
            at += length
    return bytes(image)

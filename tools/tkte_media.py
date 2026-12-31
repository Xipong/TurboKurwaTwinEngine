"""Bounded ISO 9660 and byte-range operations for offline media import."""
from hashlib import sha256

SECTOR = 2048


class ShortRead(ValueError):
    """The source ended before the requested range was complete."""


def copy_range(read, offset, size, *, chunk_size, hashes=(), write=None):
    """Visit exactly [offset, offset + size) using positional reads.

    Positive short reads advance by the actual byte count. A missing sink is
    useful for authenticating gaps without materializing them on disk.
    """
    if offset < 0 or size < 0 or chunk_size <= 0:
        raise ValueError('invalid copy range or chunk size')
    hashes = tuple(h for h in hashes if h is not None)
    while size:
        count = min(size, chunk_size)
        data = read(offset, count)
        if not data:
            raise ShortRead(f'short read at byte {offset}')
        if len(data) > count:
            raise ValueError('read exceeded requested range')
        if write is not None and write(data) != len(data):
            raise OSError('short write during media copy')
        for digest in hashes:
            digest.update(data)
        offset += len(data)
        size -= len(data)


def sha256_range(read, offset, size, *, chunk_size, hashes=(), write=None):
    """Return the member SHA-256 while also feeding any enclosing digests."""
    member = sha256()
    copy_range(read, offset, size, chunk_size=chunk_size, hashes=(member, *hashes), write=write)
    return member.hexdigest()


def stream_reader(stream):
    """Adapt a seekable binary file to a positional reader."""
    def read(offset, count):
        if stream.tell() != offset:
            stream.seek(offset)
        return stream.read(count)
    return read


def _both(data, offset, width):
    le = int.from_bytes(data[offset:offset+width], 'little')
    be = int.from_bytes(data[offset+width:offset+2*width], 'big')
    if le != be:
        raise ValueError('ISO9660 both-endian fields disagree')
    return le


def _exact(read, offset, count):
    data = read(offset, count)
    if len(data) != count:
        raise ShortRead('Truncated image')
    return data


class IsoVolume:
    """A 2048-byte-block primary volume. Directory offsets are absolute bytes.

    The positional reader need only back the ranges actually read, e.g. a
    boot extent of a split image. Validate references against the logical
    volume, not the length of that backing file.
    """
    def __init__(self, read, *, base_sector=0, root_limit=16 << 20, logical_bytes=None):
        if base_sector < 0:
            raise ValueError('invalid ISO9660 base sector')
        self.read = read
        self.base = base_sector * SECTOR
        pvd = _exact(read, self.base + 16 * SECTOR, SECTOR)
        if pvd[:7] != b'\x01CD001\x01':
            raise ValueError('missing ISO9660 PVD')
        self.size = _both(pvd, 80, 4) * SECTOR
        if logical_bytes is not None and self.base + self.size > logical_bytes:
            raise ValueError('ISO9660 layer outside image')
        if (self.size < 18 * SECTOR or _both(pvd, 120, 2) != 1 or
                _both(pvd, 124, 2) != 1 or _both(pvd, 128, 2) != SECTOR):
            raise ValueError('unsupported ISO9660 volume geometry or multi-volume disc')
        name, offset, size, directory = self._record(pvd[156:190], descriptor=True)
        if name != b'\0' or not directory:
            raise ValueError('invalid ISO9660 primary root record')
        if base_sector and not size:
            # Like optical.inl::index_layer, recover an omitted secondary root
            # size only from its own directory entry. Never search padding.
            sector = _exact(read, offset, SECTOR)
            dot, location, size, is_dir = self._record(sector[:sector[0]])
            if dot != b'\0' or not is_dir or location != offset:
                raise ValueError('invalid ISO9660 root self reference')
        if not 34 <= size <= root_limit:
            raise ValueError('Unexpected root size')
        self.root = offset, size

    def next_layer(self, logical_bytes, *, root_limit=16 << 20):
        """Use the optical reader's probe window and first matching descriptor."""
        first = (self.base + self.size) // SECTOR
        for sector in range(first, min(first + 64, logical_bytes // SECTOR)):
            if _exact(self.read, sector * SECTOR, 6) == b'\x01CD001':
                return IsoVolume(self.read, base_sector=sector - 16, root_limit=root_limit,
                                 logical_bytes=logical_bytes)
        raise ValueError('missing second ISO9660 PVD')

    def _record(self, row, *, descriptor=False):
        if len(row) < 34 or row[0] != len(row) or not row[32]:
            raise ValueError('invalid ISO9660 directory record length')
        end = 33 + row[32]
        if end + (end % 2) > len(row) or (end % 2 and row[end]):
            raise ValueError('invalid ISO9660 name length/padding')
        if row[25] & 128:
            raise ValueError('unsupported ISO9660 multi-extent record')
        if row[26] or row[27]:
            raise ValueError('unsupported ISO9660 interleaved record')
        if row[1] or row[25] not in (0, 2) or _both(row, 28, 2) != 1:
            raise ValueError('unsupported ISO9660 record flags, attributes or volume')
        offset = _both(row, 2, 4) * SECTOR
        size = _both(row, 10, 4)
        if offset < 18 * SECTOR or offset >= self.size or size > self.size - offset:
            raise ValueError('invalid or out-of-bounds ISO9660 extent')
        if not descriptor and row[25] == 2 and size < 34:
            raise ValueError('invalid ISO9660 directory size')
        # System-use bytes after the identifier are not directory entries.
        return bytes(row[33:end]), self.base + offset, size, row[25] == 2

    def directory(self, offset, size):
        """Yield raw identifiers and checked extents, one sector at a time."""
        if (offset % SECTOR or offset < self.base + 18 * SECTOR or
                not 34 <= size <= self.base + self.size - offset):
            raise ValueError('invalid ISO9660 directory extent')
        for block in range(offset, offset + size, SECTOR):
            chunk = _exact(self.read, block, min(SECTOR, offset + size - block))
            at = 0
            while at < len(chunk):
                width = chunk[at]
                if not width:
                    if any(chunk[at:]):
                        raise ValueError('nonzero ISO9660 directory padding')
                    break
                if at + width > len(chunk):
                    raise ValueError('ISO9660 directory record crosses sector or directory bounds')
                yield self._record(chunk[at:at+width])
                at += width

    def root_files(self):
        """Index unambiguous ASCII root names, folding case and file version 1."""
        files = {}
        for raw, offset, size, directory in self.directory(*self.root):
            if raw in (b'\0', b'\1'):
                continue
            name = raw.decode('ascii').upper()
            if not directory:
                if not name.endswith(';1'):
                    raise ValueError('unsupported ISO9660 file name/version')
                name = name[:-2]
            if not name or ';' in name or name in files:
                raise ValueError('invalid or duplicate ISO9660 member')
            files[name] = offset, size, directory
        return files

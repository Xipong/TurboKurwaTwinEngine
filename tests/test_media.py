"""Synthetic primary volumes, split backing files and bounded range copies."""
from hashlib import sha256
from io import BytesIO
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from tkte_media import IsoVolume, ShortRead, copy_range, sha256_range, stream_reader

S = 2048


def dual(value, width):
    return value.to_bytes(width, 'little') + value.to_bytes(width, 'big')


def record(name, sector=24, size=6, directory=False):
    row = bytearray((34 + len(name)) & ~1)
    row[0] = len(row)
    row[2:10] = dual(sector, 4)
    row[10:18] = dual(size, 4)
    row[25] = 2 if directory else 0
    row[28:32] = dual(1, 2)
    row[32] = len(name)
    row[33:33+len(name)] = name
    return row


def volume(entries, *, blocks=32, root_size=S):
    image = bytearray(blocks * S)
    pvd = memoryview(image)[16*S:17*S]
    pvd[:7] = b'\x01CD001\x01'
    pvd[80:88] = dual(blocks, 4)
    pvd[120:128] = dual(1, 2) * 2
    pvd[128:132] = dual(S, 2)
    pvd[156:190] = record(b'\0', 20, root_size, True)
    image[20*S:20*S+len(entries)] = entries
    return image


def mount(data, **options):
    return IsoVolume(stream_reader(BytesIO(data)), **options)


class DirectoryTest(unittest.TestCase):
    def test_padding_is_not_a_record_but_next_sector_is(self):
        entry = record(b'SECOND;1')
        hidden = b'\0' + entry[1:]
        with self.assertRaisesRegex(ValueError, 'padding'):
            mount(volume(hidden)).root_files()
        rows = record(b'FIRST;1').ljust(S, b'\0') + entry
        self.assertEqual(mount(volume(rows, root_size=2*S)).root_files(),
                         {'FIRST': (24*S, 6, False), 'SECOND': (24*S, 6, False)})

    def test_system_use_area_is_not_a_second_name(self):
        row = record(b'FIRST;1') + record(b'OTHER;1')
        row[0] = len(row)
        self.assertEqual(mount(volume(row)).root_files(), {'FIRST': (24*S, 6, False)})

    def test_record_must_fit_one_sector_and_declared_directory(self):
        row = record(b'ONE;1')
        with self.assertRaisesRegex(ValueError, 'bounds'):
            mount(volume(row, root_size=len(row)-1)).root_files()
        # 51 records of 40 bytes leave only eight bytes in sector zero.
        rows = record(b'12345;1') * 52
        self.assertEqual(len(rows), 52*40)
        iso = mount(volume(rows, root_size=2*S))
        with self.assertRaisesRegex(ValueError, 'crosses sector'):
            list(iso.directory(*iso.root))

    def test_bounded_and_unambiguous_members(self):
        for at, value in ((0, 3), (9, 1), (25, 128), (26, 1), (32, 99), (32, 0), (39, 1)):
            with self.subTest(at=at, value=value), self.assertRaises(ValueError):
                row = record(b'DATA;1')
                row[at] = value
                mount(volume(row)).root_files()
        for rows in (record(b'DATA;1', 31, S+1), record(b'DATA;1') + record(b'data;1'),
                     record(b'DATA;2'), record(b'EMPTY', 24, 0, True)):
            with self.subTest(rows=rows), self.assertRaises(ValueError):
                mount(volume(rows)).root_files()
        # A zero-byte file is still a full directory record, not sector padding.
        empty = mount(volume(record(b'EMPTY;1', 24, 0)))
        self.assertEqual(empty.root_files(), {'EMPTY': (24*S, 0, False)})

    def test_root_limit_and_short_backing_file(self):
        image = volume(record(b'REMOTE;1', 31))
        with self.assertRaisesRegex(ValueError, 'root size'):
            mount(image, root_limit=S-1)
        # A boot-only backing file still contains references to later parts.
        self.assertEqual(mount(image[:21*S]).root_files()['REMOTE'], (31*S, 6, False))
        with self.assertRaises(ShortRead):
            mount(image[:21*S-1]).root_files()

    def test_second_volume_uses_layer_relative_sectors(self):
        first = volume(record(b'DATA;1', 26))
        data = first + volume(record(b'DATA;1', 27))
        layer = mount(data)
        self.assertEqual(layer.root_files()['DATA'], (26*S, 6, False))
        other = layer.next_layer(len(data))
        self.assertEqual(other.base, len(first))
        self.assertEqual(other.root_files()['DATA'], (len(first) + 27*S, 6, False))
        with self.assertRaisesRegex(ValueError, 'outside image'):
            layer.next_layer(len(data)-1)
        with self.assertRaisesRegex(ValueError, 'missing second'):
            mount(first).next_layer(len(first))

    def test_missing_secondary_root_size_requires_valid_self_reference(self):
        first = volume(record(b'FIRST;1'))
        dot = record(b'\0', 20, S, True)
        last = record(b'LAST;1')
        data = first + volume(dot + last, root_size=0)
        other = mount(data).next_layer(len(data))
        self.assertEqual(other.root_files(), {'LAST': (len(first) + 24*S, 6, False)})
        for invalid in (record(b'\0', 21, S, True), b'\0' + dot[1:], last):
            data = first + volume(invalid + last, root_size=0)
            with self.assertRaises(ValueError):
                mount(data).next_layer(len(data))

    def test_layer_probe_is_bounded_like_optical_mount(self):
        first = volume(record(b'FIRST;1'))
        for distance in (63, 64):
            data = first + bytes((distance-16)*S) + volume(record(b'LAST;1'))
            if distance == 63:
                self.assertEqual(mount(data).next_layer(len(data)).base, len(first) + 47*S)
            else:
                with self.assertRaisesRegex(ValueError, 'missing second'):
                    mount(data).next_layer(len(data))


class RangeTest(unittest.TestCase):
    def test_partial_reads_preserve_member_archive_and_logical_hashes(self):
        data = b'gapPAYLOADtail'
        start = (1 << 32) - 2
        calls = []

        def read(at, count):
            self.assertEqual(at, start + sum(calls))
            self.assertLessEqual(count, 4)
            chunk = data[at-start:at-start+min(count, 2)]
            calls.append(len(chunk))
            return chunk

        out = BytesIO()
        hashes = (sha256(), sha256(b'prefix'))
        copy_range(read, start, 3, chunk_size=4, hashes=hashes)
        member = sha256_range(read, start+3, 7, chunk_size=4, hashes=hashes, write=out.write)
        copy_range(read, start+10, 4, chunk_size=4, hashes=hashes)
        self.assertEqual(out.getvalue(), b'PAYLOAD')
        self.assertEqual(member, sha256(b'PAYLOAD').hexdigest())
        self.assertEqual(hashes[0].digest(), sha256(data).digest())
        self.assertEqual(hashes[1].digest(), sha256(b'prefix' + data).digest())

    def test_no_truncation_or_overrun(self):
        with self.assertRaises(ShortRead):
            copy_range(stream_reader(BytesIO(b'abc')), 0, 4, chunk_size=4)
        with self.assertRaises(ValueError):
            copy_range(lambda at, n: bytes(n+1), 0, 1, chunk_size=4)
        with self.assertRaises(OSError):
            copy_range(lambda at, n: bytes(n), 0, 2, chunk_size=4, write=lambda data: 1)

    def test_empty_and_invalid_ranges_do_not_touch_io(self):
        empty = sha256_range(self.fail, 10, 0, chunk_size=1, write=self.fail)
        self.assertEqual(empty, sha256().hexdigest())
        for at, size, chunk in ((-1, 1, 1), (0, -1, 1), (0, 1, 0)):
            with self.assertRaises(ValueError):
                copy_range(self.fail, at, size, chunk_size=chunk)


if __name__ == '__main__':
    unittest.main()

"""Independent wire example shared with program_banks.cpp."""
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from tkte_banks import restore, split


MAGIC = b'TESTBANK'
BANKS = {'a': ((7, 2), (1, 2)), 'b': ((3, 1),)}
IMAGE = b'0123456789'
HEADER = struct.pack('<8s11I', MAGIC, 10, 3, 1, 1, 2, 2, 3, 1, 1, 7, 2)
PARTS = {'memory': HEADER + b'04569', 'a': b'1278', 'b': b'3'}


class ProgramBanks(unittest.TestCase):
    def test_wire_and_bounded_reads(self):
        self.assertEqual(split(IMAGE, 'memory', BANKS, MAGIC), PARTS)
        reads = []

        def read(name, limit):
            reads.append((name, limit))
            return PARTS[name]

        self.assertEqual(restore(read, 'memory', BANKS, MAGIC, 10), IMAGE)
        self.assertEqual(reads, [('memory', (64 << 20) + 16), ('a', 4), ('b', 1)])

    def test_flat(self):
        flat = struct.pack('<8sII', MAGIC, 10, 0) + IMAGE
        self.assertEqual(split(IMAGE, 'memory', {}, MAGIC), {'memory': flat})
        self.assertEqual(restore(lambda *_: flat, 'memory', {}, MAGIC, None), IMAGE)
        with self.assertRaises(ValueError):
            restore(lambda *_: flat, 'memory', BANKS, MAGIC, 10)
        with self.assertRaises(ValueError):
            restore(lambda *_: PARTS['memory'], 'memory', BANKS, MAGIC, None)

    def test_bad_declarations(self):
        for banks in ({'memory': ((1, 1),)}, {'x': ()}, {'x': ((-1, 1),)},
                      {'x': ((0, 0),)}, {'x': ((9, 2),)}, {'x': ((0, 3),), 'y': ((2, 1),)}):
            with self.subTest(banks=banks), self.assertRaises(ValueError):
                split(IMAGE, 'memory', banks, MAGIC)
        with self.assertRaises(ValueError):
            split(b'', 'memory', {}, MAGIC)
        with self.assertRaises(ValueError):
            split(IMAGE, 'memory', {}, MAGIC + b'!')

    def test_corruption(self):
        memory = PARTS['memory']
        for bad in (b'', memory[:-1], memory + b'!', memory[:16] + bytes(12) + memory[28:],
                    memory[:8] + struct.pack('<I', (64 << 20) + 1) + memory[12:]):
            with self.assertRaises(ValueError):
                restore(lambda name, limit: {'memory': bad}[name], 'memory', BANKS, MAGIC, 10)
        for bad in (b'127', b'12789'):
            with self.assertRaises(ValueError):
                restore(lambda name, limit: dict(PARTS, a=bad)[name], 'memory', BANKS, MAGIC, 10)


if __name__ == '__main__':
    unittest.main()

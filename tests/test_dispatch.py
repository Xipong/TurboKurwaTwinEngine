"""Exercise the real translator, then change just one field of a validation copy."""
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from tkte_dispatch import check_dispatch, describe


compiler = sys.argv.pop(1) if __name__ == '__main__' and len(sys.argv) > 1 else None


@unittest.skipUnless(compiler, 'run boot_dispatch via CTest with the built translator')
class Boot(unittest.TestCase):
    def test_map_and_reachable_entry(self):
        data = bytearray(264)
        data[:7] = b'\x7fELF\1\1\1'
        struct.pack_into('<HHIIIIIHHHHHH', data, 16, 2, 8, 1, 0x100000, 52, 0, 0, 52, 32, 3, 40, 0, 0)
        struct.pack_into('<8I', data, 52, 1, 256, 0x100000, 0, 8, 4096, 5, 4)
        struct.pack_into('<8I', data, 84, 1, 240, 0x70000010, 0, 4, 4, 6, 4)
        struct.pack_into('<8I', data, 116, 1, 244, 0x80200000, 0, 4, 8, 6, 4)
        struct.pack_into('<2I', data, 256, 0x03e00008, 0)
        with tempfile.TemporaryDirectory() as tmp:
            elf, out = Path(tmp) / 'boot.elf', Path(tmp) / 'gen'
            elf.write_bytes(data)
            subprocess.run([compiler, elf, '--out', out], check=True)
            files = {f.name: f.read_bytes() for f in out.iterdir()}
        image = describe(data)
        self.assertEqual(check_dispatch(files, files.__getitem__, image)['entry'], 0x100000)
        for path, old, new in (
                ('table.cpp', b'return {0x00100000u', b'return {0x00100004u'),
                ('table.cpp', b'0x00001000u, false', b'0x00000008u, false'),
                ('table.cpp', b'264ull', b'260ull'),
                ('table.cpp', b', true}', b', false}'),
                ('table.cpp', b'0x00200000u', b'0x00200004u'),
                ('units.hpp', b'entries_0000', b'entries_0001'),
                ('unit_0000.cpp', b'goto L_00100000;', b'goto L_00100004;')):
            with self.subTest(field=old):
                changed = {**files, path: files[path].replace(old, new, 1)}
                self.assertNotEqual(changed[path], files[path])
                with self.assertRaises(ValueError):
                    check_dispatch(changed, changed.__getitem__, image)
        struct.pack_into('<I', data, 24, 0x100008)
        with self.assertRaisesRegex(ValueError, 'file-backed'):
            describe(data)


if __name__ == '__main__':
    unittest.main()

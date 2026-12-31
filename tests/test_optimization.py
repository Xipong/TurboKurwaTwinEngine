"""Exercise the shared player build inputs without an SDK or a game checkout."""
import argparse
import hashlib
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from tkte_optimization import Optimization, add_arguments


class PlayerOptimization(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory())).resolve()
        self.stage = self.root / 'pgo-inputs'
        self.profile = self.root / 'input.profdata'
        self.cli = argparse.ArgumentParser(exit_on_error=False)
        add_arguments(self.cli)

    def parse(self, *args):
        return Optimization.from_arguments(self.cli.parse_args(list(map(str, args))))

    def test_training_and_reset(self):
        generation = self.root / 'training data'
        training = self.parse('--pgo-generate', generation)
        self.assertIsNone(training.stage_profile(self.stage))
        self.assertTrue(generation.is_dir())
        self.assertFalse(self.stage.exists())
        self.assertEqual(training.cmake_options(path_string=Path.as_posix), [
            '-DAT1_LTO=off', '-DAT1_PGO_GENERATE=' + generation.as_posix(),
            '-DAT1_PGO_USE=', '-DAT1_PGO_SHA256='])
        ordinary = self.parse()
        self.assertEqual(ordinary.cmake_options(), [
            '-DAT1_LTO=off', '-DAT1_PGO_GENERATE=', '-DAT1_PGO_USE=', '-DAT1_PGO_SHA256='])
        self.assertEqual(ordinary.windows_archive_options(self.root / 'clang++.exe'), [])

    def test_snapshot_repair_and_input_drift(self):
        self.profile.write_bytes(b'first')
        use = self.parse('--lto', 'thin', '--pgo-use', self.profile)
        with self.assertRaisesRegex(ValueError, 'staged profile'):
            use.cmake_options()
        snapshot = use.stage_profile(self.stage)
        digest = hashlib.sha256(b'first').hexdigest()
        self.assertEqual(snapshot, self.stage / (digest + '.profdata'))
        self.assertEqual(use.cmake_options(snapshot, Path.as_posix), [
            '-DAT1_LTO=thin', '-DAT1_PGO_GENERATE=', '-DAT1_PGO_USE=' + snapshot.as_posix(),
            '-DAT1_PGO_SHA256=' + digest])
        snapshot.write_bytes(b'tampered')
        with self.assertRaisesRegex(ValueError, 'snapshot changed'):
            use.verify(snapshot)
        self.assertEqual(use.stage_profile(self.stage).read_bytes(), b'first')
        self.profile.write_bytes(b'second')
        with self.assertRaisesRegex(ValueError, 'profile changed'):
            use.verify(snapshot)
        second = self.parse('--pgo-use', self.profile).stage_profile(self.stage)
        self.assertNotEqual(snapshot, second)
        self.assertEqual((snapshot.read_bytes(), second.read_bytes()), (b'first', b'second'))

    def test_staging_failure_leaves_no_partial_file(self):
        self.profile.write_bytes(b'profile')
        use = self.parse('--pgo-use', self.profile)
        with patch('tkte_optimization.shutil.copyfileobj', lambda src, dst: dst.write(b'partial')):
            with self.assertRaisesRegex(ValueError, 'changed while staging'):
                use.stage_profile(self.stage)
        self.assertEqual(list(self.stage.iterdir()), [])

    def test_invalid_input(self):
        self.profile.touch()
        with self.assertRaises(argparse.ArgumentError):
            self.parse('--pgo-use', self.profile, '--pgo-generate', self.stage)
        with self.assertRaisesRegex(ValueError, 'nonempty'):
            self.parse('--pgo-use', self.profile)
        with self.assertRaisesRegex(ValueError, 'directory'):
            self.parse('--pgo-generate', self.profile)

    def test_thin_requires_archive_tools_next_to_compiler(self):
        thin = self.parse('--lto', 'thin')
        compiler = self.root / 'clang++.exe'
        (self.root / 'llvm-ar.exe').touch()
        with self.assertRaisesRegex(FileNotFoundError, 'llvm-ranlib'):
            thin.windows_archive_options(compiler)
        (self.root / 'llvm-ranlib.exe').touch()
        self.assertEqual(thin.windows_archive_options(compiler, lambda path: 'SDK/' + path.name), [
            '-DCMAKE_AR=SDK/llvm-ar.exe', '-DCMAKE_RANLIB=SDK/llvm-ranlib.exe'])


if __name__ == '__main__':
    unittest.main()

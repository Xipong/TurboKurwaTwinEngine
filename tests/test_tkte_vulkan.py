"""Exercise the shared archive handoff with synthetic Cargo output, no GPU or SDK."""
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile
import threading
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
import tkte_vulkan as vk


class ArchiveTest(unittest.TestCase):
    def setUp(self):
        root = tempfile.TemporaryDirectory()
        self.addCleanup(root.cleanup)
        self.cache = Path(root.name).resolve() / 'cache'
        self.crate = self.cache.parent / 'crate'
        self.crate.mkdir()
        for name in ('Cargo.toml', 'Cargo.lock', 'build.rs'):
            (self.crate / name).write_bytes(b'input')
        self.options = dict(target=vk.WINDOWS_TARGET, source='revision', env={})
        self.output = self.cache / 'cargo' / vk.WINDOWS_TARGET / 'release/libat1_vulkan.a'
        self.data = b'archive'
        cargo = patch.object(subprocess, 'run', side_effect=self.compile)
        self.run = cargo.start()
        self.addCleanup(cargo.stop)

    def compile(self, command, **kwargs):
        self.assertTrue(kwargs['check'])
        self.output.parent.mkdir(exist_ok=True, parents=True)
        self.output.write_bytes(self.data)
        message = {'reason': 'compiler-artifact', 'manifest_path': command[command.index('--manifest-path') + 1],
                   'filenames': [str(self.output)]}
        return subprocess.CompletedProcess(command, 0, stdout=json.dumps(message).encode())

    def build(self, **kwargs):
        return vk.build(self.crate, self.cache, **(self.options | kwargs))

    def test_static_command_and_child_environment(self):
        linker = self.cache.parent / 'SDK tools/bin/clang++.exe'
        include = linker.parent.parent / 'include'
        include.mkdir(parents=True)
        for header in ('stdint.h', 'crtdefs.h'):
            (include / header).touch()
        env = {'RUSTFLAGS': '-C opt-level=3', 'BINDGEN_EXTRA_CLANG_ARGS': '-DUSER'}
        dlltool = self.cache.parent / 'host tools/dlltool'
        self.build(linker=linker, dlltool=dlltool, jobs=3, offline=True, env=env)
        command = self.run.call_args.args[0]
        self.assertEqual(command[:5], ['cargo', 'rustc', '--lib', '--crate-type', 'staticlib'])
        for option in ('--locked', '--offline', '--release'):
            self.assertIn(option, command)
        self.assertNotIn('--features', command)
        self.assertEqual(command[command.index('--jobs') + 1], '3')
        self.assertEqual(command[command.index('--target') + 1], vk.WINDOWS_TARGET)
        child = self.run.call_args.kwargs['env']
        self.assertEqual(shlex.split(child['BINDGEN_EXTRA_CLANG_ARGS']),
                         ['-DUSER', '--target=' + vk.WINDOWS_TARGET, '-ffreestanding', '-isystem', include.as_posix()])
        self.assertEqual(child['CARGO_ENCODED_RUSTFLAGS'].split('\x1f'),
                         ['-C', 'opt-level=3', '-C', 'dlltool=' + str(dlltool)])
        self.assertEqual(env['BINDGEN_EXTRA_CLANG_ARGS'], '-DUSER')
        if sys.platform != 'win32':
            self.assertNotIn('CARGO_TARGET_X86_64_PC_WINDOWS_GNU_LINKER', child)
            with self.assertRaises(ValueError):
                self.build(linker=linker, fixture=lambda *_: None)

    def test_fixture_uses_staged_manifest_and_host_linker(self):
        staged = self.cache / 'staged'
        linker = self.cache.parent / 'bin/clang++'

        def stage(crate, names):
            staged.mkdir()
            for name in names:
                (staged / name).write_bytes((crate / name).read_bytes())
            return staged

        def fixture(archive, inputs, digest):
            self.assertEqual(inputs, vk.source_binding(staged))
            self.assertEqual(archive.read_bytes(), self.data)
            return archive

        self.assertEqual(self.build(linker=linker, stage=stage, fixture=fixture), self.output)
        command = self.run.call_args.args[0]
        self.assertEqual(command[1:4], ['build', '--features', 'shader-fixtures'])
        self.assertEqual(Path(command[command.index('--manifest-path') + 1]), staged / 'Cargo.toml')
        child = self.run.call_args.kwargs['env']
        self.assertEqual(child['CARGO_TARGET_X86_64_PC_WINDOWS_GNU_LINKER'], str(linker))
        self.assertFalse((self.cache / 'artifacts').exists())

    def test_validate_external_copy_and_reject_binding_drift(self):
        archive = self.build(receipt_suffix='.custom.json')
        receipt = archive.with_name(archive.name + '.custom.json')
        self.assertTrue(receipt.is_file())
        self.output.write_bytes(b'changed later')
        options = dict(cache=self.cache.parent / 'consumer', source='revision',
                       target=vk.WINDOWS_TARGET, receipt_suffix='.custom.json')
        accepted = vk.validate_archive(archive, self.crate, **options)
        self.assertNotEqual(archive, accepted)
        self.assertEqual(accepted.read_bytes(), self.data)
        for change in ({'target': 'aarch64-pc-windows-gnu'}, {'source': 'other'}):
            with self.assertRaises(ValueError):
                vk.validate_archive(archive, self.crate, **(options | change))
        (self.crate / 'build.rs').write_bytes(b'changed')
        with self.assertRaises(ValueError):
            vk.validate_archive(archive, self.crate, **options)
        other = self.build(receipt_suffix='.custom.json')
        self.assertNotEqual(other, archive)  # same bytes, different source receipt
        (self.crate / 'build.rs').write_bytes(b'input')
        archive.write_bytes(b'corrupt')
        self.assertEqual(accepted.read_bytes(), self.data)
        with self.assertRaises(ValueError):
            vk.validate_archive(archive, self.crate, **options)
        with self.assertRaises(ValueError):
            self.build(receipt_suffix='.custom.json')
        self.assertEqual(archive.read_bytes(), b'corrupt')

    def test_no_publication_on_source_drift_or_stale_output(self):
        staged = self.cache.parent / 'stage'
        staged.mkdir()
        with self.assertRaisesRegex(ValueError, 'staging'):
            self.build(stage=lambda *_: staged)
        self.run.assert_not_called()

        def changed(*args, **kwargs):
            done = self.compile(*args, **kwargs)
            (self.crate / 'build.rs').write_bytes(b'changed')
            return done

        self.run.side_effect = changed
        with self.assertRaisesRegex(ValueError, 'compilation'):
            self.build()
        self.run.side_effect = None
        self.run.return_value = subprocess.CompletedProcess([], 0, stdout=b'{"reason":"build-finished"}\n')
        with self.assertRaisesRegex(ValueError, 'archive'):
            self.build()
        self.assertFalse((self.cache / 'artifacts').exists())

    def test_reject_unsafe_arguments_before_cargo(self):
        for change in ({'target': '../outside'}, {'target': '--help'}, {'jobs': 0},
                       {'target': None, 'linker': 'clang'}, {'receipt_suffix': '/../bad'},
                       {'env': {'BINDGEN_EXTRA_CLANG_ARGS': '--target=wrong'}}):
            with self.subTest(change=change), self.assertRaises(ValueError):
                self.build(**change)
        (self.crate / 'Cargo.lock').unlink()
        with self.assertRaisesRegex(ValueError, 'Cargo.lock'):
            self.build()
        self.run.assert_not_called()

    def test_interrupted_publication_never_advertises_an_archive(self):
        def partial(source, destination):
            destination.write_bytes(b'partial')

        with patch.object(vk.shutil, 'copyfile', side_effect=partial):
            with self.assertRaisesRegex(ValueError, 'publication'):
                self.build()
        self.assertEqual(list((self.cache / 'artifacts').iterdir()), [])
        archive = self.build()
        self.assertEqual(archive, self.build())
        archive.with_suffix('.a.json').write_text('{}')
        with self.assertRaisesRegex(ValueError, 'receipt'):
            self.build()

    def test_lock_extends_through_staging_and_snapshot(self):
        copying, started, staged = threading.Event(), threading.Event(), threading.Event()
        copy = vk.shutil.copyfile

        def pause(source, destination):
            if not copying.is_set():
                copying.set()
                self.assertTrue(started.wait(5))
                self.assertFalse(staged.wait(0.15))
            return copy(source, destination)

        def stage(crate, names):
            staged.set()
            self.data = b'second'
            return crate

        def rebuild():
            started.set()
            return self.build(stage=stage)

        with ThreadPoolExecutor(2) as pool, patch.object(vk.shutil, 'copyfile', side_effect=pause):
            first = pool.submit(self.build)
            self.assertTrue(copying.wait(5))
            second = pool.submit(rebuild)
            self.assertEqual(first.result(timeout=5).read_bytes(), b'archive')
            self.assertEqual(second.result(timeout=5).read_bytes(), b'second')


if __name__ == '__main__':
    unittest.main()

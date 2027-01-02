"""Build the pinned Vulkan crate and hand off immutable, source-bound archives.

Adapters choose SDK paths and staging. Their optional stage and fixture callbacks
run under the same cache lock as Cargo and publication, never after it returns.
"""
import argparse
from contextlib import contextmanager
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import stat
import subprocess
import tempfile
import time

WINDOWS_TARGET = 'x86_64-pc-windows-gnu'


def _plain(path):
    try:
        info = path.lstat()
    except FileNotFoundError:
        return
    if stat.S_ISLNK(info.st_mode) or getattr(info, 'st_file_attributes', 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT:
        raise ValueError(f'linked Vulkan input or cache entry: {path}')


def _digest(path):
    _plain(path)
    if not path.is_file():
        raise ValueError(f'missing or irregular Vulkan file: {path}')
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def source_binding(crate):
    """Crate-relative hashes, excluding local Cargo products."""
    files = {}
    pending = [crate]
    while pending:
        directory = pending.pop()
        _plain(directory)
        for path in sorted(directory.iterdir()):
            if path == crate / 'target':
                continue
            _plain(path)
            if path.is_dir():
                pending.append(path)
            else:
                files[path.relative_to(crate).as_posix()] = _digest(path)
    return files


def _inputs(crate):
    inputs = source_binding(crate)
    for name in ('Cargo.lock', 'Cargo.toml'):
        if name not in inputs:
            raise ValueError(f'Vulkan renderer requires its checked-in {name}')
    return inputs


@contextmanager
def cache_lock(cache):
    _plain(cache)
    cache.mkdir(parents=True, exist_ok=True)
    # Keep the existing lock name for workspaces shared with older checkouts.
    lock_path = cache / '.at1-build.lock'
    _plain(lock_path)
    with lock_path.open('a+b') as lock:
        if os.name == 'nt':
            import msvcrt
            lock.seek(0)
            while True:
                try:
                    msvcrt.locking(lock.fileno(), msvcrt.LK_NBLCK, 1)
                    break
                except OSError as error:
                    if error.errno not in (13, 36):
                        raise
                    time.sleep(0.1)
        else:
            import fcntl
            fcntl.flock(lock, fcntl.LOCK_EX)
        yield


def mingw_runtime(rust):
    return rust / 'lib/rustlib' / WINDOWS_TARGET / 'lib/self-contained'


def _target_env(env, target, linker, dlltool, fixture):
    if linker:
        if not target:
            raise ValueError('a Vulkan cross-linker requires an explicit Rust target')
        # LLVM multicall tools dispatch by argv[0]; do not resolve symlinks.
        linker = Path(os.path.abspath(linker))
        if os.name != 'nt' and linker.suffix.lower() == '.exe':
            if fixture:
                raise ValueError('a Windows fixture DLL requires a host cross-linker, not Windows clang.exe')
        else:
            env['CARGO_TARGET_' + target.upper().replace('-', '_') + '_LINKER'] = str(linker)
    if target != WINDOWS_TARGET:
        return
    # Static cross-builds need the SDK headers, but a dlltool for the host OS.
    if not dlltool and linker and (os.name == 'nt' or linker.suffix.lower() != '.exe'):
        adjacent = linker.with_name('llvm-dlltool' + linker.suffix)
        if adjacent.is_file():
            dlltool = adjacent
    if not dlltool:
        dlltool = (shutil.which('x86_64-w64-mingw32-dlltool', path=env.get('PATH'))
                   or shutil.which('llvm-dlltool', path=env.get('PATH')))
    if dlltool:
        flags = env.get('CARGO_ENCODED_RUSTFLAGS') or '\x1f'.join(shlex.split(env.get('RUSTFLAGS', '')))
        env['CARGO_ENCODED_RUSTFLAGS'] = (flags + '\x1f' if flags else '') + '-C\x1fdlltool=' + os.path.abspath(dlltool)

    # On a native build bindgen can omit the target and use MSVC's signed enums.
    # Its per-target environment variables take precedence over the generic one.
    key = 'BINDGEN_EXTRA_CLANG_ARGS'
    keys = [key + '_' + target, key + '_' + target.replace('-', '_'), key]
    args = shlex.split(next((env[k] for k in keys if k in env), ''))
    targets = [args[i + 1] if i + 1 < len(args) else '' for i, arg in enumerate(args)
               if arg in ('-target', '--target')]
    targets.extend(arg.partition('=')[2] for arg in args if arg.startswith(('--target=', '-target=')))
    if any(value != target for value in targets):
        raise ValueError('bindgen and Rust targets differ')
    if not targets:
        args.append('--target=' + target)
    if '-ffreestanding' not in args:
        args.append('-ffreestanding')
    if linker:
        for prefix in ('x86_64-w64-mingw32', 'generic-w64-mingw32', ''):
            include = linker.parent.parent / prefix / 'include'
            if (include / 'stdint.h').is_file() and (prefix or (include / 'crtdefs.h').is_file()):
                args += ['-isystem', include.as_posix()]
                break
    for name in keys[:-1]:
        env.pop(name, None)
    env[key] = shlex.join(args)


def archive_name(target):
    if target is not None and not re.fullmatch(r'[a-zA-Z0-9_]+(?:-[a-zA-Z0-9_]+)+', target):
        raise ValueError('expected a Rust target triple')
    return 'at1_vulkan.lib' if 'msvc' in (target or '') else 'libat1_vulkan.a'


def _check_paths(crate, cache, receipt_suffix):
    if not re.fullmatch(r'(?:\.[a-z0-9_-]+)*\.json', receipt_suffix):
        raise ValueError('invalid Vulkan receipt suffix')
    if cache.resolve().is_relative_to(crate.resolve()):
        raise ValueError('Vulkan cache must be outside the crate')


def _record(archive, inputs, target, source):
    digest = _digest(archive)
    if not archive.stat().st_size:
        raise ValueError(f'empty Vulkan archive: {archive}')
    return {'profile': 'shared-native', 'source': source, 'target': target, 'sha256': digest,
            'sources_sha256': hashlib.sha256(json.dumps(inputs, sort_keys=True).encode()).hexdigest()}


def _check_receipt(archive, suffix, record):
    receipt = archive.with_name(archive.name + suffix)
    _plain(receipt)
    # Compare exactly what the publisher wrote. Never parse an unbounded or
    # ambiguous external JSON document (e.g. duplicate target fields).
    expected = json.dumps(record, sort_keys=True).encode()
    if receipt.is_file():
        with receipt.open('rb') as stream:
            if stream.read(len(expected) + 1) == expected:
                return
    raise ValueError(f'Vulkan archive receipt mismatch: {archive}')


def _publish(cache, archive, suffix, record):
    # Include the receipt in the address: identical archives from different pins
    # must never overwrite one another's source or target binding.
    payload = json.dumps(record, sort_keys=True).encode()
    artifacts = cache / 'artifacts'
    _plain(artifacts)
    artifacts.mkdir(exist_ok=True)
    destination = artifacts / hashlib.sha256(payload + suffix.encode()).hexdigest()
    _plain(destination)
    result = destination / archive.name
    if destination.exists():
        _check_receipt(result, suffix, record)
        if _digest(result) != record['sha256'] or result.stat().st_nlink != 1:
            raise ValueError(f'damaged immutable Vulkan archive: {result}')
    else:
        with tempfile.TemporaryDirectory(dir=artifacts) as temporary:
            stage = Path(temporary) / 'snapshot'
            stage.mkdir()
            copy = stage / archive.name
            shutil.copyfile(archive, copy)
            if _digest(copy) != record['sha256']:
                raise ValueError('Vulkan archive changed during publication')
            (stage / (archive.name + suffix)).write_bytes(payload)
            stage.rename(destination)
    return result


def validate_archive(archive, crate, *, cache, target, source=None, receipt_suffix='.json'):
    """Validate an external handoff; link the verified local copy, not the mutable input."""
    _check_paths(crate, cache, receipt_suffix)
    if archive.name != archive_name(target):
        raise ValueError('unexpected Vulkan archive name')
    with cache_lock(cache):
        record = _record(archive, _inputs(crate), target, source)
        _check_receipt(archive, receipt_suffix, record)
        return _publish(cache, archive, receipt_suffix, record)


def build(crate, cache, *, target=None, jobs=None, offline=False, env=None, cargo=None,
          linker=None, dlltool=None, source=None, receipt_suffix='.json', stage=None, fixture=None):
    """Build a static archive, or pass Cargo's fixture output to the SDK publisher."""
    name = archive_name(target)
    if jobs is not None and (type(jobs) is not int or jobs < 1):
        raise ValueError('Vulkan build jobs must be a positive integer')
    child = dict(os.environ if env is None else env)
    _target_env(child, target, linker, dlltool, fixture is not None)
    crate, cache = Path(crate).absolute(), Path(cache).absolute()
    _check_paths(crate, cache, receipt_suffix)
    with cache_lock(cache):
        inputs = _inputs(crate)
        staged = stage(crate, tuple(inputs)) if stage else crate
        if stage and (source_binding(staged) != inputs or source_binding(crate) != inputs):
            raise ValueError('Vulkan sources changed during staging')
        manifest = staged / 'Cargo.toml'
        output = cache / 'cargo'
        library = output / (target or '') / 'release' / name
        for path in (output, output / (target or ''), library.parent, library):
            _plain(path)
        operation = (['build', '--features', 'shader-fixtures'] if fixture else
                     ['rustc', '--lib', '--crate-type', 'staticlib'])
        command = [str(cargo or child.get('CARGO', 'cargo')), *operation, '--manifest-path', str(manifest),
                   '--locked', '--release', '--target-dir', str(output), '--message-format=json-render-diagnostics']
        if offline:
            command.append('--offline')
        if target:
            command += ['--target', target]
        if jobs:
            command += ['--jobs', str(jobs)]
        result = subprocess.run(command, env=child, check=True, stdout=subprocess.PIPE)
        if source_binding(crate) != inputs or (stage and source_binding(staged) != inputs):
            raise ValueError('Vulkan sources changed during compilation')
        # A stale file from another profile in the same release directory is
        # not evidence of success. Cargo reports artifacts even on cache hits.
        expected = manifest.resolve()
        products = set()
        for line in result.stdout.splitlines():
            item = json.loads(line)
            if item.get('reason') == 'compiler-artifact' and Path(item['manifest_path']).resolve() == expected:
                products.update(Path(path).resolve() for path in item['filenames'])
        if library.resolve() not in products:
            raise ValueError(f'Cargo did not report the expected Vulkan archive: {library}')
        record = _record(library, inputs, target, source)
        if fixture:
            return fixture(library, inputs, record['sha256'])
        return _publish(cache, library, receipt_suffix, record)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--target-dir', type=Path, required=True)
    parser.add_argument('--jobs', type=int)
    parser.add_argument('--offline', action='store_true')
    args = parser.parse_args()
    print(build(Path(__file__).resolve().parents[1] / 'engine/vulkan', args.target_dir,
                jobs=args.jobs, offline=args.offline))

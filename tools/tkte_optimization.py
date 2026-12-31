"""Player ThinLTO/PGO inputs for cmake/optimization.cmake.

Compile from a content-addressed snapshot. Adapters own workspace identity,
receipts and publication, and must verify the inputs again before publishing.
"""
import argparse
from dataclasses import dataclass
import hashlib
from pathlib import Path
import shutil
import tempfile


def _digest(path: Path) -> str:
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def add_arguments(parser: argparse.ArgumentParser) -> None:
    parser.add_argument('--lto', choices=('off', 'thin'), default='off',
                        help='link-time optimization for player/native/game code (default: off)')
    pgo = parser.add_mutually_exclusive_group()
    pgo.add_argument('--pgo-generate', type=Path, metavar='DIRECTORY',
                     help='instrument the ordinary player; write LLVM profiles to this persistent directory')
    pgo.add_argument('--pgo-use', type=Path, metavar='FILE.profdata',
                     help='optimize with merged LLVM instrumentation data; bind the exact profile bytes')


@dataclass(frozen=True)
class Optimization:
    lto: str = 'off'
    generate: Path | None = None
    profile: Path | None = None
    profile_sha256: str | None = None

    @classmethod
    def from_arguments(cls, args: argparse.Namespace) -> 'Optimization':
        lto, generate, profile = args.lto, args.pgo_generate, args.pgo_use
        if lto not in ('off', 'thin'):
            raise ValueError('LTO must be off or thin')
        if generate is not None and profile is not None:
            raise ValueError('PGO generation and use are mutually exclusive')
        if generate is not None:
            generate = Path(generate).resolve()
            if generate.exists() and not generate.is_dir():
                raise ValueError('PGO output must be a directory')
        if profile is not None:
            profile = Path(profile).resolve(strict=True)
            if not profile.is_file() or profile.stat().st_size == 0:
                raise ValueError('PGO use requires a nonempty merged LLVM profile file')
        return cls(lto, generate, profile, _digest(profile) if profile else None)

    def verify(self, snapshot: Path | None = None) -> None:
        if self.profile is not None:
            if _digest(self.profile) != self.profile_sha256:
                raise ValueError('PGO profile changed during the build')
            if snapshot is not None and _digest(snapshot) != self.profile_sha256:
                raise ValueError('PGO compile snapshot changed during the build')

    def stage_profile(self, directory: Path) -> Path | None:
        if self.generate is not None:
            self.generate.mkdir(parents=True, exist_ok=True)
        if self.profile is None:
            return None
        self.verify()
        directory.mkdir(parents=True, exist_ok=True)
        target = directory / (self.profile_sha256 + '.profdata')
        if target.is_file() and not target.is_symlink() and _digest(target) == self.profile_sha256:
            return target
        # Never expose a partial compiler input. Close before replacement on Windows.
        stream = tempfile.NamedTemporaryFile(prefix='.pgo-', dir=directory, delete=False)
        temporary = Path(stream.name)
        try:
            with stream, self.profile.open('rb') as original:
                shutil.copyfileobj(original, stream)
            if _digest(temporary) != self.profile_sha256:
                raise ValueError('PGO profile changed while staging compiler input')
            temporary.replace(target)
        finally:
            temporary.unlink(missing_ok=True)
        return target

    def cmake_options(self, snapshot: Path | None = None, path_string=str) -> list[str]:
        if self.profile is not None and snapshot is None:
            raise ValueError('PGO use requires its staged profile')
        # Reset the retained graph when switching back to an ordinary build.
        return [
            '-DAT1_LTO=' + self.lto,
            '-DAT1_PGO_GENERATE=' + (path_string(self.generate) if self.generate else ''),
            '-DAT1_PGO_USE=' + (path_string(snapshot) if snapshot else ''),
            '-DAT1_PGO_SHA256=' + (self.profile_sha256 or ''),
        ]

    def windows_archive_options(self, compiler: Path, path_string=str) -> list[str]:
        """Use bitcode-aware archive tools from the selected llvm-mingw SDK."""
        if self.lto != 'thin':
            return []
        options = []
        for name, tool in (('AR', 'llvm-ar.exe'), ('RANLIB', 'llvm-ranlib.exe')):
            path = compiler.parent / tool
            if not path.is_file():
                raise FileNotFoundError('ThinLTO requires the matching LLVM archive tool: ' + str(path))
            options.append(f'-DCMAKE_{name}={path_string(path)}')
        return options

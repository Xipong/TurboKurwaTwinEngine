"""Exact APT archive closure for the software-Vulkan CI job.

APT resolves against the freshly authenticated indexes. Cache keys and
verification use the selected archive filenames, sizes and SHA256 hashes,
never the mirror URL or an unverified cached manifest.
"""
import hashlib
import json
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys


def resolve(manifest, archive_dir, packages):
    archive_dir.mkdir(parents=True, exist_ok=True)
    # Force the strong hash: apt-get --print-uris otherwise uses MD5 for
    # compatibility. A missing SHA256 is a hard error, not a weaker key.
    command = [
        "sudo", "apt-get", "--print-uris", "-y", "--no-install-recommends",
        "-o", "Acquire::ForceHash=sha256",
        "-o", f"Dir::Cache::archives={archive_dir}", "install", *packages,
    ]
    output = subprocess.check_output(command, text=True)
    selected = {}
    for line in output.splitlines():
        if not line.startswith("'"):
            continue
        fields = shlex.split(line)
        if len(fields) != 4:
            raise RuntimeError("Unexpected APT resolver archive record")
        _, name, size, digest = fields
        if not re.fullmatch(r"[A-Za-z0-9+_.%:~-]+", name) or not name.endswith(".deb"):
            raise RuntimeError("Unexpected APT archive filename")
        match = re.fullmatch(r"SHA256:([a-fA-F0-9]{64})", digest)
        if not match or not size.isdecimal() or int(size) <= 0 or name in selected:
            raise RuntimeError("APT archive lacks a unique strong hash and size")
        selected[name] = [int(size), match.group(1).lower()]
    manifest.write_text(json.dumps(selected, sort_keys=True, separators=(",", ":")) + "\n")
    print(f"Resolved {len(selected)} archives with SHA256")


def verify(manifest, archive_dir, complete):
    selected = json.loads(manifest.read_text())
    archives = {p.name: p for p in archive_dir.glob("*.deb")}
    if set(archives) - set(selected):
        raise RuntimeError("Unexpected cached APT archive")
    if complete and set(archives) != set(selected):
        raise RuntimeError("APT archive closure is incomplete")
    for name, path in archives.items():
        size, expected = selected[name]
        if path.is_symlink() or not path.is_file() or path.stat().st_size != size:
            raise RuntimeError(f"Invalid APT archive: {name}")
        with path.open("rb") as stream:
            digest = hashlib.file_digest(stream, "sha256").hexdigest()
        if digest != expected:
            raise RuntimeError(f"APT archive SHA256 mismatch: {name}")
    print(f"Verified {len(archives)} of {len(selected)} exact APT archives")


if __name__ == "__main__":
    mode, manifest, directory, *packages = sys.argv[1:]
    if mode == "resolve":
        resolve(Path(manifest), Path(directory), packages)
    elif mode in ("partial", "complete"):
        verify(Path(manifest), Path(directory), mode == "complete")
    elif mode == "stage":
        verify(Path(manifest), Path(directory), True)
        target = Path(packages[0])
        target.mkdir(parents=True, exist_ok=True)
        for name in json.loads(Path(manifest).read_text()):
            shutil.copyfile(Path(directory) / name, target / name)
    else:
        raise SystemExit("Unknown APT archive operation")

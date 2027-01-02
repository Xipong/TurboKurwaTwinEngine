#!/usr/bin/env python3
"""Verify the TurboKurwaTwinEngine checkout and the boundary with a consumer's adapter."""
import argparse
import ast
from collections import Counter, defaultdict
from pathlib import Path, PurePosixPath
import re
import subprocess
import sys


ORIGIN = "https://github.com/Xipong/TurboKurwaTwinEngine"
BUILD_DIRS = {"engine", "runtime", "recomp", "host", "cmake"}
STAGE = BUILD_DIRS | {"tests", "tools", "licenses", "LICENSE", "PROVENANCE.md", "CMakeLists.txt"}
HEADERS = {".h", ".hpp", ".hh", ".hxx", ".inc", ".inl", ".tpp"}
SOURCE = HEADERS | {".cpp", ".c", ".cc", ".cxx", ".rs", ".glsl", ".vert", ".frag", ".comp", ".geom"}
SCRIPTS = {".sh", ".py", ".cmake", ".ps1", ".bat", ".cmd", ".yml", ".yaml", ".bash"}
INCLUDES = ("engine/include/", "engine/vulkan/include/", "runtime/include/",
            "runtime/src/", "runtime/src/iop/", "runtime/src/ipu/", "runtime/src/render/",
            "runtime/src/render/gpu/", "host/", "recomp/")


def git(root, *args):
    return subprocess.check_output(["git", "-C", root, *args]).decode("utf-8").rstrip("\n")


def pin(root, link, historical=False):
    path = PurePosixPath(link)
    if path.is_absolute() or ".." in path.parts or path.as_posix() != link or "\\" in link:
        raise ValueError(f"{link}: invalid gitlink path")
    entry = git(root, "ls-tree", "-z", "HEAD", "--", link)
    if not entry and historical:
        return None
    match = re.fullmatch(r"160000 commit ([a-f0-9]{40})\t" + re.escape(link) + r"\0", entry)
    if not match:
        raise ValueError(f"{link}: HEAD must record one TurboKurwaTwinEngine gitlink (mode 160000)")
    sha = match[1]
    if git(root, "ls-files", "-s", "-z", "--", link) != f"160000 {sha} 0\t{link}\0":
        raise ValueError(f"{link}: index differs from the committed gitlink {sha}")
    if git(root, "status", "--porcelain", "--", ".gitmodules"):
        raise ValueError(".gitmodules: uncommitted changes")
    entries = git(root, "config", "--blob", "HEAD:.gitmodules", "--get-regexp",
                  r"^submodule\..*\.(path|url)$").splitlines()
    paths = [line.removesuffix(".path " + link) for line in entries if line.endswith(".path " + link)]
    if len(paths) != 1 or [s for s in entries if s.startswith(paths[0] + ".url ")] != [
            f"{paths[0]}.url {ORIGIN}.git"]:
        raise ValueError(f".gitmodules: {link} must point to {ORIGIN}.git")
    return sha


def verify_checkout(core, sha):
    if not (core / ".git").exists() or core.resolve() != core or (
            Path(git(core, "rev-parse", "--show-toplevel")).resolve() != core):
        raise ValueError(f"{core}: initialize the pinned checkout here")
    if git(core, "rev-parse", "HEAD") != sha:
        raise ValueError(f"{core}: expected TurboKurwaTwinEngine {sha}")
    if git(core, "config", "--get", "remote.origin.url").removesuffix(".git") != ORIGIN:
        raise ValueError(f"{core}: expected origin {ORIGIN}")
    dirty = git(core, "status", "--porcelain", "--untracked-files=all", "--ignored")
    if dirty:
        raise ValueError(f"{core}: changed files in Core\n{dirty[:800]}")
    for item in git(core, "ls-files", "-v", "-z").split("\0"):
        if item and not item.startswith("H "):
            raise ValueError(f"{core}: hidden or unresolved index entry {item}")


def verify_stage(core, files, stage):
    """Compare the actual build directory, including additions, to the clean pin."""
    expected = {p for p in files if p.split("/", 1)[0] in STAGE}
    actual = set()
    if not stage.is_dir() or stage.is_symlink():
        raise ValueError(f"{stage}: missing or redirected Core stage")
    for item in stage.rglob("*"):
        name = item.relative_to(stage).as_posix()
        if item.is_symlink():
            raise ValueError(f"{name}: symlink in Core stage")
        if item.is_dir():
            continue
        if name not in expected or not item.is_file() or item.read_bytes() != (core / name).read_bytes():
            raise ValueError(f"{name}: added or modified file in Core stage")
        actual.add(name)
    if expected - actual:
        raise ValueError(f"{min(expected - actual)}: missing from Core stage")


def verify_cache(cache, expected):
    settings = cache.read_text(encoding="utf-8").splitlines()
    roots = [s.partition("=")[2] for s in settings if s.startswith("PS2_RUNTIME_ROOT:")]
    if len(roots) != 1 or Path(roots[0]).resolve() != expected.resolve():
        raise ValueError(f"{cache}: PS2_RUNTIME_ROOT must be {expected}")


# Compare implementation tokens, not line numbers, spacing or comments. Index
# disjoint windows in Core, then look for them at any offset in a consumer.
TOKEN = re.compile(rb'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"|\w+|[^\s\w]', re.S)


def tokens(data):
    words, lines = [], []
    line = 1
    previous = 0
    for item in TOKEN.finditer(data):
        if item[0].startswith((b"//", b"/*")):
            continue
        line += data.count(b"\n", previous, item.start())
        previous = item.start()
        words.append(item[0])
        lines.append(line)
    return tuple(words), lines


def bodies(words):
    # Compare complete executable blocks, not declarations, tiny wrappers or
    # arbitrary overlapping fragments. The enclosing function name may change.
    stack = []
    for i, word in enumerate(words):
        if word == b"{":
            stack.append(i)
        elif word == b"}" and stack:
            start = stack.pop()
            if start and words[start - 1] in (b")", b"const", b"noexcept", b"override") and i - start > 64:
                body = words[start + 1:i]
                if body.count(b";") >= 4:
                    yield start, body


GPU_OWNERS = {
    b"at1VkSubmit": "submission_queue.hpp",
    b"at1VkSubmitWithAdmission": "submission_queue.hpp",
    b"at1VkDeviceCreateRenderPipeline": "raster_compiler.hpp",
    b"at1VkDeviceTryCreateRenderPipeline": "raster_compiler.hpp",
    b"at1VkDeviceCreatePipelineLayout": "raster_compiler.hpp",
    b"SurfaceShader": "surface_programs.hpp (SurfaceProgramCache)",
    b"at1VkDeviceCreateTexture": "scene_images.hpp or resource_pool.hpp",
    b"at1VkDeviceCreateBuffer": "scene_buffers.hpp",
    b"at1VkBufferFlush": "scene_buffers.hpp or native_recording_upload.hpp",
    b"at1VkBufferInvalidate": "native_readback.hpp",
}


def builds_renderer(text):
    # The adapter can choose a workspace, *inspect* a manifest or build an
    # unrelated crate. Diagnose Cargo build arguments plus the engine target.
    if "Cargo.toml" not in text and "libat1_vulkan" not in text:
        return False
    try:
        tree = ast.parse(text)
    except SyntaxError:
        return False  # Python version and syntax diagnostics belong to the consumer.
    literals = {node.value for node in ast.walk(tree)
                if isinstance(node, ast.Constant) and isinstance(node.value, str)}
    return (bool(literals & {"rustc", "build"}) and "--manifest-path" in literals and
            any("engine/vulkan" in value.replace("\\", "/") or "libat1_vulkan" in value
                for value in literals))


def ownership_hint(words):
    # Mechanism signals, not prohibitions: guest scheduling and material
    # recognition can legitimately need queues and caches of their own.
    identifiers = set(words)
    if identifiers & {b"thread", b"jthread"} and b"condition_variable" in identifiers:
        return "worker ownership against range_reader.hpp and replacement_worker.hpp"
    if (identifiers & {b"evict", b"evictable", b"victim", b"oldest_"} and
            identifiers & {b"splice", b"use_count", b"unordered_map", b"weak_ptr"}):
        return "cache ownership against replacement_residency.hpp and replay_cache.hpp"
    if b"use_count" in identifiers and identifiers & {b"reusable", b"last_submit", b"acquire_image"}:
        return "pool ownership against resource_pool.hpp"


def engine_operation(words, lines):
    # Inspect production code, not standalone driver probes. Track typed DDS
    # readers within their block so an unrelated file.read_base is legal.
    readers = {}
    measured = {}
    depth = 0
    for i, word in enumerate(words):
        if word == b"{":
            depth += 1
        elif word == b"}":
            depth = max(0, depth - 1)
            if readers:
                readers = {key: level for key, level in readers.items() if level <= depth}
            if measured:
                measured = {key: pair for key, pair in measured.items() if pair[0] <= depth}
        elif word == b"tellg" and i >= 4 and words[i-3] == b"=" and words[i-1] == b".":
            # Track the exact byte count from a stream opened at EOF. Seeking
            # to a record or reading a fixed header is still adapter policy.
            if b"ate" in words[max(0, i-64):i]:
                measured[words[i-2]] = (depth, words[i-4])
        elif word == b"read" and i >= 2 and words[i-1] == b"." and words[i-2] in measured:
            _, size = measured[words[i-2]]
            for j in range(i+1, min(i+64, len(words))):
                if words[j] == b";":
                    break
                if words[j:j+3] == (b",", size, b")"):
                    return f"{lines[i]}: whole-file reads belong in Core ps2/file_bytes.hpp"
        elif word == b"dds" and words[i+1:i+4] == (b":", b":", b"File"):
            j = i + 4
            while j < len(words) and words[j] in (b"&", b"const"):
                j += 1
            if j < len(words):
                readers[words[j]] = depth + (words[j-1] == b"&")
        elif word in (b"read_base", b"visit_base") and i >= 2 and words[i-1] == b"." and words[i-2] in readers:
            return f"{lines[i]}: DDS payload reads belong in Core render/gpu/replacement_intake.hpp"
        elif word.startswith((b"drflac_open", b"drflac_read_pcm_frames", b"drflac_seek_to_pcm_frame")) and words[i+1:i+2] == (b"(",):
            return f"{lines[i]}: FLAC decoding belongs in Core ps2/native_lossless_music.hpp; pass the cue and source window"
        elif word == b"at1VkOnSubmissionComplete":
            return f"{lines[i]}: submission readback belongs in Core ps2/indirect_readback.hpp"
        elif word == b"SDL_GameControllerOpen":
            return f"{lines[i]}: controller discovery belongs in Core host/window/controller_ports.hpp"
        elif word in GPU_OWNERS:
            return f"{lines[i]}: {word.decode()} belongs in Core render/gpu/{GPU_OWNERS[word]}"
        elif word.startswith((b"vkCmd", b"vkQueue", b"vkCreate", b"vkDestroy")) and words[i+1:i+2] == (b"(",):
            return f"{lines[i]}: {word.decode()} belongs in Core engine/vulkan; use the NativeScene API"


class Implementations:
    def __init__(self, core, sources):
        self.whole = {}
        self.bodies = {}
        self.windows = defaultdict(list)
        self.sizes = {}
        for name in sources:
            data, lines = tokens((core / name).read_bytes())
            for start, body in bodies(data):
                self.bodies.setdefault(body, f"{name}:{lines[start]}")
            if len(data) >= 16:
                self.whole[data] = name
            blocks = {data[i:i+10] for i in range(0, len(data)-9, 10)}
            if len(blocks) >= 12:
                self.sizes[name] = len(blocks)
                for block in blocks:
                    self.windows[block].append(name)

    def match(self, sequence):
        if sequence in self.whole:
            return self.whole[sequence]
        # Count each distinct block once. Repeating boilerplate cannot turn an
        # unrelated adapter into a copy. Short common snippets are insufficient.
        found = {block for i in range(len(sequence)-9)
                 if (block := sequence[i:i+10]) in self.windows}
        counts = Counter(name for block in found for name in self.windows[block])
        return next((name for name, n in counts.items() if n >= 0.9 * self.sizes[name]), None)


def include_keys(path):
    for prefix in INCLUDES:
        if path.startswith(prefix):
            yield path[len(prefix):]


PATCH = re.compile(r'^(?:--- |\+\+\+ |diff --git |rename (?:from|to) )"?([^\t\n"]+)', re.M)
MUTATION = re.compile(
    r"\bgit\b.*\b(?:apply|am)\b|\bpatch\s+-|\bsed\s+-\w*i|"
    r"\bfile\s*\(\s*(?:WRITE|APPEND|REMOVE)\b|\.write_(?:text|bytes)\s*\(", re.I)


def patch_target(text, link, owned):
    for match in PATCH.finditer(text.replace("\\", "/")):
        for raw in match[1].split():
            name = re.sub(r"^(?:\./)?[ab]/", "", raw.strip('"')).removeprefix("./")
            if name.startswith(link + "/") or name in owned:
                return name
    target = re.compile(r"\bPS2_RUNTIME_ROOT\b|(?<![\w.-])" + re.escape(link) + r"(?=/|['\"\s]|$)")
    for line in text.replace("\\", "/").splitlines():
        if line.lstrip().startswith("#") or not (mutation := MUTATION.search(line)):
            continue
        # A report can mention the pin in its data. Inspect the write target.
        subject = line[:mutation.start()] if mutation[0].startswith(".write_") else line
        if target.search(subject):
            return line.strip()[:160]


SET_PATH = re.compile(r'^\s*set\s*\(\s*(\w+)\s+(?:"([^"]+)"|([^\s)]+))([^)]*)\)', re.I | re.M)


def check_cmake(text, path, core):
    # A consumer can choose the pin's location as a cache default. It cannot
    # override a supplied stage, or redirect the default to a local fork.
    variables = dict.fromkeys(("CMAKE_CURRENT_SOURCE_DIR", "CMAKE_CURRENT_LIST_DIR"), str(path.parent))
    for item in SET_PATH.finditer(text):
        key, quoted, literal, tail = item.groups()
        value = re.sub(r"\$\{(\w+)\}", lambda m: variables.get(m[1], m[0]), quoted or literal)
        variables[key] = value
        if key != "PS2_RUNTIME_ROOT":
            continue
        if ("$" in value or (path.parent / value).resolve() != core
                or re.search(r"\bFORCE\b", tail) or not re.search(r"\bCACHE\s+PATH\b", tail)):
            return item[0].strip()


def objects(root):
    entries = git(root, "ls-files", "-s", "-z")
    for row in entries.split("\0"):
        if row:
            meta, name = row.split("\t", 1)
            yield name, meta.split()[1]


def audit(root, link, adapter, files):
    owned = {p for p in files if p.split("/", 1)[0] in BUILD_DIRS and "/fixtures/" not in p}
    sources = {p for p in owned if PurePosixPath(p).suffix in SOURCE | {".cmake"}}
    originals = Implementations(root / link, sorted(sources))
    blobs = {files[p]: p for p in sources}
    mirrors = {p.casefold(): p for p in sources if not p.endswith(".cmake")}
    includes = {key.casefold(): p for p in sources if PurePosixPath(p).suffix in HEADERS
                for key in include_keys(p)}
    problems = []
    prefix = adapter.strip("/") + "/"
    paths = dict(objects(root))
    for name in git(root, "ls-files", "-z", "--others", "--exclude-standard").split("\0"):
        paths[name] = None
    for name, blob in paths.items():
        if not name or name == link or name.startswith(link + "/"):
            continue
        if blob in blobs:
            problems.append(f"{name}: copies Core {blobs[blob]}")
            continue
        path = root / name
        if path.is_symlink():
            if path.resolve().is_relative_to(root / link):
                problems.append(f"{name}: links into {link}")
            continue
        if not path.is_file():
            continue
        ext = path.suffix.lower()
        cmake = path.name == "CMakeLists.txt" or ext == ".cmake"
        if ext in SOURCE or cmake:
            rel = name.removeprefix(prefix)
            shadow = mirrors.get(rel.casefold())
            for key in include_keys(rel):
                shadow = shadow or includes.get(key.casefold())
            # Public headers can also be hidden via an added include root.
            public = re.search(r"(?:^|/)((?:ps2|at1)/.+)$", name.casefold())
            if public:
                shadow = shadow or includes.get(public[1])
            if shadow:
                problems.append(f"{name}: shadows Core {shadow}")
                continue
            if name.startswith(prefix) and rel.casefold().startswith(("recomp/", "engine/vulkan/")):
                problems.append(f"{name}: engine-owned directory; move implementation to Core {rel}")
                continue
            words, lines = tokens(path.read_bytes())
            if duplicate := originals.match(words):
                problems.append(f"{name}: copies Core {duplicate}")
            elif not cmake:
                for start, body in bodies(words):
                    if location := originals.bodies.get(body):
                        problems.append(f"{name}:{lines[start]}: copies Core body {location}; call the shared implementation")
                        break
                if not {"tests", "tools"}.intersection(path.relative_to(root).parts):
                    if violation := engine_operation(words, lines):
                        problems.append(f"{name}:{violation}")
                    elif hint := ownership_hint(words):
                        print(f"warning: {name}: review {hint}", file=sys.stderr)
        if cmake or ext in SCRIPTS | {".patch", ".diff"}:
            text = path.read_text(encoding="utf-8", errors="replace")
            if ext == ".py" and "tests" not in path.relative_to(root).parts and builds_renderer(text):
                problems.append(f"{name}: use Core tools/tkte_vulkan.py to build the Vulkan archive")
            if target := patch_target(text, link, owned):
                problems.append(f"{name}: local Core patch targeting {target}")
            if cmake and (override := check_cmake(text, path, root / link)):
                problems.append(f"{name}: replaces Core via {override}")
    if problems:
        raise ValueError("\n".join(problems))


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--root", type=Path, default=Path.cwd())
    cli.add_argument("--gitlink", required=True)
    cli.add_argument("--pin-only", action="store_true", help="print the revision before checkout")
    cli.add_argument("--historical", action="store_true", help="archival comparison predating the gitlink")
    cli.add_argument("--adapter-root", help="scan the consumer, with this local runtime include root")
    cli.add_argument("--stage", type=Path, help="verify the separately materialized Core build inputs")
    cli.add_argument("--cache", type=Path, action="append", default=[], help="verify CMakeCache.txt")
    args = cli.parse_args()
    root = args.root.resolve()
    sha = pin(root, args.gitlink, args.historical and args.pin_only)
    if args.pin_only:
        print(sha or "")
        return
    core = root / args.gitlink
    verify_checkout(core, sha)
    files = dict(objects(core))
    if args.adapter_root:
        audit(root, args.gitlink, args.adapter_root, files)
    if args.stage:
        verify_stage(core, files, args.stage)
    for cache in args.cache:
        verify_cache(cache, args.stage or core)
    print(f"TurboKurwaTwinEngine {sha} verified at {args.gitlink}")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        sys.exit(f"TurboKurwaTwinEngine boundary: {error}\nFix shared behavior in TurboKurwaTwinEngine, then update the consumer pin.")

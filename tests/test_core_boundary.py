"""Exercise the consumer CLI against small, local Git histories and staged files."""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


CHECK = Path(__file__).resolve().parents[1] / 'tools/check_core.py'
URL = 'https://github.com/Xipong/TurboKurwaTwinEngine.git'
HEADER = 'runtime/include/ps2/video.hpp'
SOURCE = 'engine/material_pipeline.cpp'
CODE = ''.join(f'int layer_{i}(int pixel) {{ return (pixel + {i}) * {i + 1}; }}\n'
               for i in range(48))
PATCH = '--- a/{0}\n+++ b/{0}\n@@ -1 +1 @@\n-previous\n+replacement\n'
FILES = {
    'CMakeLists.txt': 'project(TurboKurwaTwinEngine)\n',
    'cmake/PS2NativeRuntime.cmake': '# Runtime targets\n',
    HEADER: '#pragma once\nvoid publish_frame();\n',
    SOURCE: CODE,
    'engine/vulkan.cmake': 'add_library(at1_vulkan STATIC IMPORTED)\n',
    'engine/vulkan/Cargo.lock': 'version = 4\n',
    'recomp/main.cpp': 'int main() { return 0; }\n',
    'host/crash.hpp': '#pragma once\nvoid report_crash();\n',
    'tests/example.cpp': 'void test_core() {}\n',
    'tools/tkte_banks.py': '# imported by bank_import\n',
    'LICENSE': 'Fixture license\n',
    'licenses/NOTICE': 'Fixture notice\n',
    'PROVENANCE.md': 'Fixture provenance\n',
}


def write(root, path, text):
    dest = root / path
    dest.parent.mkdir(parents=True, exist_ok=True)
    dest.write_bytes(text.encode('utf-8'))


def git(repo, *args):
    return subprocess.check_output(
        ['git', '-C', repo, '-c', 'user.name=Test', '-c', 'user.email=test@example.invalid',
         '-c', 'commit.gpgsign=false', *args], text=True).strip()


class CoreBoundaryTest(unittest.TestCase):
    def checkout(self, link='core', adapter='source'):
        root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.game = root / 'game'
        self.core = self.game / link
        self.stage = root / 'stage'
        self.args = ['--gitlink', link, '--adapter-root', adapter]
        for repo in (self.game, self.core):
            repo.mkdir(parents=True)
            git(repo, 'init', '-q')
            git(repo, 'config', 'core.autocrlf', 'false')
        git(self.core, 'remote', 'add', 'origin', URL)
        for path, content in FILES.items():
            write(self.core, path, content)
            write(self.stage, path, content)
        write(self.core, 'README.md', 'Not part of the build stage\n')
        git(self.core, 'add', '.')
        git(self.core, 'commit', '-qm', 'Engine')
        pin = git(self.core, 'rev-parse', 'HEAD')
        git(self.game, 'update-index', '--add', '--cacheinfo', f'160000,{pin},{link}')
        self.commit_file('.gitmodules', f'[submodule "PS2NativeRuntime"]\n\tpath = {link}\n\turl = {URL}\n')

    def commit_file(self, path, data):
        write(self.game, path, data)
        git(self.game, 'add', '--', path)
        git(self.game, 'commit', '-qm', 'Consumer')

    def check(self, *args, valid=False, reason=None):
        result = subprocess.run([sys.executable, '-I', '-B', CHECK, *self.args, *args],
                                cwd=self.game, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, text=True)
        self.assertNotIn('Traceback', result.stdout)
        self.assertEqual(result.returncode == 0, valid, result.stdout)
        if not valid:
            self.assertTrue(result.stdout.strip(), 'Expected a diagnostic')
        if reason:
            self.assertIn(reason, result.stdout)

    def test_adapter_and_stage(self):
        self.checkout()
        self.commit_file('video.hpp', 'void game_video();\n')
        self.commit_file('source/host/main.cpp', 'int main() { return run_game(); }\n')
        self.commit_file('source/runtime/src/iop/cpu_policy.hpp', 'struct CpuPolicy {};\n')
        self.check('--stage', self.stage, valid=True)
        tool = 'tools/tkte_banks.py'
        (self.stage / tool).unlink()
        self.check('--stage', self.stage, reason=tool + ': missing from Core stage')
        write(self.stage, tool, FILES[tool])
        write(self.stage, SOURCE, CODE + '// changed\n')
        self.check('--stage', self.stage, reason=SOURCE)
        (self.stage / SOURCE).unlink()
        self.check('--stage', self.stage, reason='missing from Core stage')
        write(self.stage, SOURCE, CODE)
        write(self.stage, 'engine/override.cpp', 'void extra();\n')
        self.check('--stage', self.stage, reason='engine/override.cpp')

    def test_nested_adapter_and_unrelated_patch(self):
        self.checkout('upstream/runtime/core', 'upstream/runtime')
        self.commit_file('upstream/runtime/engine/vulkan.cmake', 'set(ARCHIVE game)\n')
        self.commit_file('upstream/runtime/runtime/include/ps2/crash.hpp', 'void game_crash();\n')
        self.commit_file('tools/game.patch', PATCH.format('upstream/runtime/runtime/src/system.cpp'))
        self.check(valid=True)
        self.commit_file('tools/core.patch', PATCH.format('upstream/runtime/core/' + HEADER))
        self.check()

    def test_missing_gitlink(self):
        self.checkout()
        git(self.game, 'rm', '-q', '--cached', 'core')
        git(self.game, 'commit', '-qm', 'Remove pin')
        self.check(reason='gitlink')
        self.check('--pin-only', reason='gitlink')
        self.check('--pin-only', '--historical', valid=True)

    def test_index_must_match_parent(self):
        self.checkout()
        git(self.core, 'commit', '--allow-empty', '-qm', 'Unrecorded pin')
        git(self.game, 'add', '--', 'core')
        self.check('--pin-only', reason='index differs')

    def test_missing_checkout_cannot_resolve_to_parent(self):
        self.checkout()
        self.core.rename(self.stage.parent / 'other')
        self.core.mkdir()
        self.check(reason='initialize')

    def test_wrong_revision(self):
        self.checkout()
        git(self.core, 'commit', '--allow-empty', '-qm', 'Different revision')
        self.check(reason='expected TurboKurwaTwinEngine')

    def test_redirected_submodule(self):
        self.checkout()
        self.commit_file('.gitmodules', '[submodule "PS2NativeRuntime"]\npath = core\nurl = ../other\n')
        self.check(reason='.gitmodules')

    def test_dirty_core(self):
        self.checkout()
        write(self.core, HEADER, 'void changed();\n')
        self.check(reason='changed files')
        git(self.core, 'update-index', '--skip-worktree', HEADER)
        self.check(reason='index entry')

    def test_shadow(self):
        self.checkout()
        self.commit_file('source/' + HEADER, 'void local_video();\n')
        self.check(reason='shadows Core')

    def test_exact_copy_outside_mirror(self):
        self.checkout()
        self.commit_file('engine_adapters/custom.cpp', CODE)
        self.check(reason='copies Core')

    def test_renamed_copy(self):
        self.checkout()
        self.commit_file('source/scene/local.cpp', CODE.replace('layer_0', 'modified'))
        self.check(reason='copies Core')

    def test_one_extracted_function_among_unrelated_sources(self):
        self.checkout('upstream/runtime/core', 'upstream/runtime')
        # A renamed helper in a new, untracked file is invisible to whole-file matching.
        body = ''.join(f'    pixel = (pixel + {i}) * {i + 1};\n' for i in range(10))
        original = 'int resolve(int pixel) {\n' + body + '    return pixel;\n}\n'
        write(self.core, SOURCE, CODE + original)
        git(self.core, 'commit', '-qam', 'Add helper')
        git(self.game, 'commit', '-qam', 'Update engine')
        dest = 'native/scene/local.cpp'
        write(self.game, dest, 'int local();\n' + original.replace('resolve', 'sample').replace('    ', ' /* moved */ '))
        self.check(reason=dest + ':2: copies Core body ' + SOURCE + ':49')
        write(self.game, dest, 'int sample(int pixel) { return resolve(pixel); }\n')
        self.check(valid=True)

    def test_engine_operations_in_new_adapter_code(self):
        self.checkout()
        write(self.game, 'tools/clock.c', 'int main() { vkCreateInstance(info); }\n')
        write(self.game, 'source/render.cpp', '// vkQueueSubmit(queue);\nconst char *s = "vkCmdDraw(";\n'
              'void scene() { at1VkSurfacePresent(view); }\n')
        write(self.game, 'source/read.cpp', 'void inspect(dds::File &file) { check(file.layout()); }\n')
        self.check(valid=True)
        write(self.game, 'source/other.cpp', 'void draw() {\n  vkCmdDraw /* raw */ (buffer, 1, 1, 0, 0);\n}\n')
        self.check(reason='source/other.cpp:2: vkCmdDraw belongs in Core engine/vulkan')
        write(self.game, 'source/other.cpp', 'void load(at1::dds::File &file) { file.read_base(words); }\n')
        self.check(reason='replacement_intake.hpp')
        write(self.game, 'source/other.cpp', 'void match() { dds::File data(path,n); data.visit_base(check); }\n')
        self.check(reason='replacement_intake.hpp')
        write(self.game, 'source/other.cpp', 'void inspect(dds::File &file) { check(file.layout()); }\n'
              'void load(Archive &file) { file.read_base(words); }\n')
        write(self.game, 'source/recomp/emit.cpp', 'void emit_code() {}\n')
        self.check(reason='source/recomp/emit.cpp: engine-owned directory')
        (self.game / 'source/recomp/emit.cpp').unlink()
        self.check(valid=True)

    def test_whole_file_read_not_header_probe(self):
        self.checkout()
        src = ('void load() { std::ifstream in(path, std::ios::binary | std::ios::ate);\n'
               '    auto length = in.tellg(); in.seekg(0);\n')
        write(self.game, 'source/load.cpp', src + '    in.read(header, 16); }\n')
        self.check(valid=True)
        write(self.game, 'source/load.cpp', src + '    in.read(payload.data(), length); }\n')
        self.check(reason='source/load.cpp:3: whole-file reads belong in Core ps2/file_bytes.hpp')

    def test_submission_and_pipeline_owners(self):
        self.checkout()
        for name, owner in [('at1VkSubmit', 'submission_queue.hpp'),
                            ('at1VkSubmitWithAdmission', 'submission_queue.hpp'),
                            ('at1VkDeviceCreateRenderPipeline', 'raster_compiler.hpp'),
                            ('at1VkDeviceTryCreateRenderPipeline', 'raster_compiler.hpp'),
                            ('at1VkDeviceCreatePipelineLayout', 'raster_compiler.hpp')]:
            with self.subTest(name=name):
                write(self.game, 'render.cpp', f'void record() {{\n ::{name} /* inline */ (args);\n}}\n')
                self.check(reason=f'render.cpp:2: {name} belongs in Core render/gpu/{owner}')
        write(self.game, 'render.cpp', 'void show() { at1VkSurfacePresent(view); queue.submit(batch); }\n')
        write(self.game, 'tests/device.cpp', 'void probe() { at1VkSubmit(dev, 1, &cmd); }\n')
        self.check(valid=True)

    def test_shared_renderer_build(self):
        self.checkout()
        for path in ('build.py', 'tools/renderer.py'):
            write(self.game, path, "cmd = [cargo, 'rustc', '--manifest-path', core / 'engine/vulkan/Cargo.toml']\n")
            self.check(reason=path + ': use Core tools/tkte_vulkan.py')
            write(self.game, path, "# cargo rustc --manifest-path engine/vulkan/Cargo.toml\n"
                  "cmd = ['cargo', 'rustc', '--manifest-path', 'other/Cargo.toml']\n")
        write(self.game, 'tests/link.py', "cmd = ['cargo', 'build', 'engine/vulkan/Cargo.toml']\n")
        self.check(valid=True)

    def test_owner_hint_is_advisory(self):
        self.checkout()
        write(self.game, 'source/jobs.cpp', 'class Jobs { std::thread worker; std::condition_variable ready; };\n')
        self.check(valid=True, reason='source/jobs.cpp: review worker ownership')

    def test_device_allocations_and_mapped_data_are_not_adapter_work(self):
        self.checkout()
        for name, owner in [('at1VkDeviceCreateTexture', 'scene_images.hpp'),
                            ('at1VkDeviceCreateBuffer', 'scene_buffers.hpp'),
                            ('at1VkBufferFlush', 'scene_buffers.hpp'),
                            ('at1VkBufferInvalidate', 'native_readback.hpp'),
                            ('at1VkOnSubmissionComplete', 'ps2/indirect_readback.hpp'),
                            ('SDL_GameControllerOpen', 'window/controller_ports.hpp')]:
            write(self.game, 'native/render.cpp', f'void init() {{ ::{name}(args); }}\n')
            self.check(reason=owner)
        write(self.game, 'native/render.cpp', 'SurfaceShader blit, overlay;\n')
        self.check(reason='SurfaceProgramCache')
        write(self.game, 'native/render.cpp', 'auto alloc = &at1VkDeviceCreateTexture;\n')
        self.check(reason='scene_images.hpp')
        write(self.game, 'native/render.cpp', 'SurfaceProgramCache cache; void show() { at1VkTextureGetWidth(image); }\n')
        write(self.game, 'tests/fixture.cpp', 'void mock() { at1VkDeviceCreateBuffer(device, &desc); }\n')
        self.check(valid=True)

    def test_codec_owner(self):
        self.checkout()
        path = 'source/audio.cpp'
        write(self.game, path, 'void start() {\n  drflac_open_file(filename, nullptr);\n}\n')
        self.check(reason=path + ':2: FLAC decoding belongs in Core')
        write(self.game, path, 'void mix() { drflac_read_pcm_frames_s16(f, count, samples); }\n')
        self.check(reason='native_lossless_music.hpp')
        write(self.game, path, '// drflac_open_file(name)\nvoid cue() { music.open(cue_id); }\n')
        self.check(valid=True)

    def test_core_relative_patch(self):
        self.checkout()
        self.commit_file('engine_adapters/material.patch', PATCH.format(SOURCE))
        self.check(reason='local Core patch')

    def test_cmake_root_and_actual_build_cache(self):
        self.checkout()
        self.commit_file('source/CMakeLists.txt',
                         'set(BASE "${CMAKE_CURRENT_SOURCE_DIR}/.." CACHE PATH "Adapter")\n'
                         'set(PS2_RUNTIME_ROOT "${BASE}/core" CACHE PATH "Engine")\n')
        cache = self.stage.parent / 'CMakeCache.txt'
        cache.write_text(f'PS2_RUNTIME_ROOT:PATH={self.stage.as_posix()}\n')
        self.check('--stage', self.stage, '--cache', cache, valid=True)
        self.check('--cache', cache, reason='PS2_RUNTIME_ROOT')
        self.commit_file('source/CMakeLists.txt', 'set(PS2_RUNTIME_ROOT "${OTHER}" CACHE PATH "Local")\n')
        self.check(reason='replaces Core')

    def test_patch_command_targets_core(self):
        self.checkout()
        self.commit_file('report.py', 'report.write_text(os.environ["PS2_RUNTIME_ROOT"])\n')
        self.commit_file('tools/update.sh', 'git -C score/ apply game.patch\n')
        self.check(valid=True)
        self.commit_file('tools/update.sh', 'git -C core apply overrides.patch\n')
        self.check(reason='local Core patch')


def run_parallel():
    # Every test creates private game, Core and stage directories. Use
    # subprocesses to keep unittest's runner state and output independent.
    def case_names(suite):
        for item in suite:
            if isinstance(item, unittest.TestSuite):
                yield from case_names(item)
            else:
                yield item.id().removeprefix('__main__.')

    names = list(case_names(unittest.defaultTestLoader.loadTestsFromModule(sys.modules[__name__])))
    if not names:
        raise RuntimeError('No Core boundary tests discovered')
    workers = min(4, len(names))
    shards = [names[i::workers] for i in range(workers)]

    def run(shard):
        return subprocess.run(
            [sys.executable, '-I', '-B', Path(__file__).resolve(), '-v',
             *shard],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)

    with ThreadPoolExecutor(max_workers=workers) as pool:
        results = list(pool.map(run, shards))
    for result in results:
        print(result.stdout, end='')
    return int(any(result.returncode != 0 for result in results))


if __name__ == '__main__':
    if sys.argv[1:] == ['--parallel']:
        sys.exit(run_parallel())
    unittest.main()

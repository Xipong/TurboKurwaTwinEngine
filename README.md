# TwinPulse

TwinPulse is a C++20 and Rust engine for running recompiled PlayStation 2 code
on a PC. It translates Emotion Engine code to C++, emulates the I/O processor
and other devices, and renders scenes with Vulkan. Game projects provide their
own adapters and assets.

## Build the translator and run the tests

The translator and tests build from this checkout alone. No game files,
generated guest code or additional repositories are required.
Both adapters include `cmake/runtime_tests.cmake` and call
`ps2_add_runtime_tests()` to exercise the EE, IOP, SIF, CDVD, FILEIO,
VIF, VU and save fixtures against their actual runtime. Run translator
checks from an adapter with `python -B tests/ee_generated_fixture.py
codegen_fallthrough --recompiler <eerecomp>`. Run with `--help` for the
other programs.

    cmake -S . -B build -DCMAKE_CXX_COMPILER=clang++
    cmake --build build --parallel
    ctest --test-dir build --output-on-failure

## Build the Vulkan renderer

For NativeScene provide Rust 1.93, libclang, glslangValidator and SPIR-V tools.
Cargo dependencies must be available locally for offline builds.

    cargo fetch --locked --manifest-path engine/vulkan/Cargo.toml
    cargo rustc --offline --locked --release --lib --crate-type staticlib \
        --manifest-path engine/vulkan/Cargo.toml --target-dir target
    cmake -S . -B build -DCMAKE_CXX_COMPILER=clang++ \
        -DAT1_VULKAN_LIBRARY="$PWD/target/release/libat1_vulkan.a"
    cmake --build build --parallel

## Integration

When a game exposes a defect, use the [ownership and regression guide](AGENTS.md)
to trace it across the adapter boundary.

### Check a consumer

Pin `Xipong/TwinPulse/.github/actions/checkout-runtime` by full commit SHA
in the consumer workflow. This selects the checker independently of the
engine commit recorded by the game's gitlink. After checking out the game,
pass `gitlink` to fetch and verify Core. Set `adapter-root` in at least one
job on every PR to audit the game's sources. Only an explicit historical
comparison checkout may predate the gitlink.

To reproduce the audit locally, run the checker from the same action revision
against an initialized game checkout. Use Python 3.11+ and Git.

    python -I -B tools/check_core.py --root /path/to/game --gitlink core --adapter-root source
    python -I -B tests/test_core_boundary.py -v

The checker verifies the gitlink, index, module URL, checkout revision and
clean files. For builds that extract a source tree, pass `--stage DIR` before
and after compilation. Add `--cache PATH/TO/CMakeCache.txt` for each consumer
configuration to verify its selected runtime root.

The audit checks mirrored source paths, header include names, exact copies
and local patches targeting Core. It also compares tokens without comments or
spacing. A match covering at least 90% of a Core file's distinct ten-token
blocks (minimum twelve blocks) flags a likely edited copy. The diagnostic
names both files. Game-specific implementations, unrelated patches and files
that merely share a basename are allowed. Review changes in behavior and build
scripts separately. Static checks cannot detect every rewrite or temporary
mutation.

### Integrate the runtime

Pin a commit of `https://github.com/Xipong/TwinPulse.git` in the consumer
project. The CMake entry point retains its original name for compatibility.
Include `cmake/PS2NativeRuntime.cmake` once in the consumer project. Use
ps2_add_translator(eerecomp) for guest code generation. For the renderer include
engine/vulkan.cmake and use ps2_add_native_scene(target STATIC) or OBJECT.
ps2_attach_runtime(target) adds the shared device sources to a consumer target.
Provide the adapter's own include directories on that target. The inlined guest
memory map, dispatch and hardware callbacks must see the consumer's definitions
and compiler flags. Link PS2::Headers for code that uses just the public headers.
Private device code uses PS2_RUNTIME_INTERNALS and the corresponding adapter
headers. Consumers pin the same source commit and may link the same Vulkan archive.

* `host/runner/` handles launch options, log files, threading and headless
  execution. `host/window/` runs SDL events, controller polling, presentation
  and shutdown. Adapters bind their player entry, controls, menus and scenes.
* `ps2/machine.hpp` and `runtime/src/ee/` coordinate startup, input sampling,
  execution and checkpoints. Adapters select direct or deferred RAM, route
  devices and encode guest-specific state sections. The shared F8 path takes
  a rollback snapshot before changing the running machine.
* `runtime/src/disc/` reads installed files, optical images and volume ranges.
  Adapters select the medium and provide the title's boot layout.
* `runtime/src/ee/` owns EE scheduling, interrupt service, timers, register
  access, RAM, VU execution and checked ELF loading.
  `runtime/src/dmac.cpp` owns the DMA channels and bus transfers. The adapter supplies the
  memory map, device endpoints, game calls and guest state sections.
* `runtime/src/iop/` owns the IOP scheduler and hardware, SIO2 protocol,
  memory card filesystem, SPU2 mixer, DMA and transfer logic. Both SPU cores
  play directly from their planar RAM banks. A new ADMA stream starts at the
  next 256-frame boundary. MADR advances as each piece enters RAM and the
  IOP queues completion on acceptance of the last piece. The checkpoint stores
  the physical banks once, with the playback cursors and pending transfers.
  Local bindings supply card paths, native audio sources and game state.
  SIF, CDVD and file service adapters bind shared operations to their disc
  source and RPC endpoints. Their queues preserve the order of guest events.
* `ps2/vif_unit.hpp` owns FIFO assembly, control commands, status registers
  and interrupt stalls. Each adapter routes completed commands to the
  execution and graphics paths available to that guest.
* Each scene author supplies a MaterialProfile and selects eligible textures.
  The renderer owns the shared Vulkan code, shader registry, mip generation
  and resource management. Effects, UI, material recognition and assets stay
  with the author. Existing at1-prefixed ABI and archive names are retained.
* `cmake/desktop.cmake` binds the same SDL sources to the desktop player
  and virtual controller fixture. The host owns display mode discovery,
  window transitions, keyboard and mouse sampling and input configuration.
* `host/window/run.inl` coordinates startup, vblank, render and window threads,
  final readback and shutdown. The adapter supplies the display callbacks
  and indicates which thread owns the last picture. Both renderers use
  `surface_frame.hpp` to acquire a drawable before sampling the visual clock
  and to keep retired pictures out of source acknowledgements.
* `runtime/src/render/ring_wait.inl` handles work publication, wake tickets and
  backpressure for ordered scene commands and byte packets. Payload ownership
  and the source-clock markers belong to the ring implementation.
* `host/window/pacing.cpp` uses SDL counters for the EE deadline. The adapter
  supplies its audio hooks and source publication callback. The controller
  button state and SDL virtual pad helpers live under `host/`.
* `host/window/diagnostics.cpp` measures publication and pacing separately,
  tracks render work and idle time, and reports presentation deadlines.
  The adapter supplies the selected cap, optional interpreted-call counter
  and frame log buffering policy. The first observation sets a baseline.
  `host/profile_win.cpp` shares stack sampling and symbol lookup across hosts.
* `host/native_snapshot.hpp` creates a final snapshot exclusively. Numbered
  frame dumps may replace an earlier capture. Both use the same in-place
  RGB packing after validating the extent against the readback.
  Headless and windowed runs consume ordered picture markers. Enabling
  diagnostics or requesting a dump keeps rendering on its queue owner.
  A failed file write is reported at shutdown after draining the queue.
* F9 uses `runtime/src/quick_report.hpp` for the recent EE frame rate, the
  time since the last frame and the SDL output recorded in the startup log.
  Adapters describe their own state and choose the report directory.
* `runtime/src/replay_queue.hpp` serializes recording jobs and closes their
  file. The journal captures CPU terms at the source frame, preserves the
  order of outstanding device writes and rejects frames and flushes after close.
* `host/window/audio.cpp` owns SDL playback, callback delivery, hotplug,
  PCM capture and pacing telemetry. `--list-audio-devices` lists playback
  outputs. A named output must match exactly once before and after open.
  A malformed name disables retries. An absent or ambiguous device is
  retried without redirecting sound to another output. The host supplies
  focus policy, menu labels and persistence.
* `PS2_AUDIO_OWNER_TRACE=1` records bounded owner events in nanoseconds.
  `PS2_AUDIO_CLOCK=1` reports SPU2 output, sink deliveries, queue padding
  and discarded frames separately. Neither measures speaker latency.
* The EE binds a source timestamp in `host/presentation.hpp` before enqueueing.
  `host/visual_clock.hpp` samples that timeline once per output. The shared
  `ps2/visual_timeline.hpp` history keeps immutable coefficients and reserves
  phases 0 and 1 for exact endpoints. Adapters define continuity, scene
  ownership, token width and the default presentation rate.
* `ps2/source_material_program.hpp` compiles shared GS registers into the
  raster program. The caller supplies the target width and material selection.
* The readback pool reuses idle mappings by size. The graphics owner controls
  allocation, submission, CPU access and retirement for its device.
* Source-level integration allows inline access to hot memory and CPU paths.
  There is no requirement that two game executables share a save format or a
  dynamically loaded plugin ABI.

See PROVENANCE.md for source attribution and redistribution notices.

## Device policies

The consumer supplies iop/cpu_policy.hpp with ps2::iop::CpuPolicy. The interpreter
reads the blocks flag and calls step(cpu, pc) on the single-instruction path.
This permits instruction probes without imposing debugger state on the player.
The IPU has an optional PS2_IPU_OBSERVER_HEADER compile definition for the decoder
translation unit. It provides ps2::ipu_observer::start(frame_counter), DecodeScope
with record_starvation(), and finish(stream). Without it no tracing code is built.
Callbacks observe an operation and must not drive the hardware clock.

The shared host audio stretcher is `host/stretch.cpp`. The adapter supplies the
SDL key mapping, frame rate defaults and scene callbacks. The Vulkan disk cache
and both consumers use the same `runtime/include/at1_sha256.hpp` implementation.

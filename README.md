# TurboKurwaTwinEngine (TKTE)

TKTE is a C++20 and Rust engine for running recompiled PlayStation 2 code
on a PC. It translates Emotion Engine code to C++, emulates the I/O processor
and other devices, and renders scenes with Vulkan. Game projects provide their
own adapters and assets.

## Build the translator and run the tests

The translator and tests build from this checkout alone. No game files,
generated guest code or additional repositories are required.
Both adapters include `cmake/runtime_tests.cmake` and call
`ps2_add_runtime_tests()` to exercise the EE, IOP, SIF, CDVD, FILEIO,
VIF, VU and save fixtures against their actual runtime. In a configured
consumer build, run `cmake --build build --target ps2runtimechecks` for the
common device suite. Build and run `ps2savetest` with a separate writable
profile for memory card publication and recovery. Run translator checks from an adapter with `python -B tests/ee_generated_fixture.py
codegen_fallthrough --recompiler <eerecomp>`. Run with `--help` for the
other programs.

    cmake -S . -B build -DCMAKE_CXX_COMPILER=clang++
    cmake --build build --parallel
    ctest --test-dir build --output-on-failure

### Compile a boot image

`eerecomp <elf> --out <dir>` writes the fixed-address ELF32 load map and
entry point into `table.cpp` together with the dispatch table. No extra
translator invocation or generated source inventory is needed. The map
retains PT_LOAD order, file extents, zero tails, physical aliases and
scratchpad destinations. Only initialized executable words participate in
code discovery. This is not a dynamic linker for relocatable objects.

During import, `tools/tkte_banks.py` partitions logical source bytes into
adapter-named banks and a complement. The game selects the disc program,
unpacks any game-specific container, and defines the extents and identity.
`ps2/program_banks.hpp` validates the partition before opening extra banks.
Authenticate the reconstructed bytes, then call `ps2::ee::compiled_image().bind(bytes)`
from `ps2/native_image.hpp`. Keep the bytes and the returned `BoundImage`
alive while using `ps2::load_program(bound->program(), entry)` or restarting.
Binding reads no ELF headers. Dynamic guest file loads still use the ELF
loader; both paths validate destinations before changing live state.

For adjacent LUI-based RAM accesses the generator can resolve the effective
address without replacing the live memory read or store. It stops at another
entry, control transfer, probe or native hook. Device visibility and write
tracking still use the adapter's normal memory operations.

Consecutive LD or SD instructions with a stable base and consecutive memory
slots can share one range check, including stack saves and restores. The
generated operation accesses host bytes only for an uncontended RAM range.
`ram_policy::group_ram_writes` must reject any range with pending writes or
individual observers. In all other mappings each instruction retains its
original access order, including device side effects and watch callbacks.

### Restricted VU matrix products

The exact axis-aligned affine/diagonal product uses a support restriction
inspired by the matrix-tensor restrictions in OpenAI, *Staggered extraction
for exact matrix multiplication over every field* (family 107, §1.1,
[manuscript](https://github.com/openai/math/blob/a2bbc6fd79ca59f967fa6599169d1e688ca75185/preprints/Staggered-extraction-for-exact-matrix-multiplication-over-every-field-September-24-2026/Staggered-extraction-for-exact-matrix-multiplication-over-every-field-September-24-2026.pdf)).
This is a finite specialization, not that paper's asymptotic field algorithm:
VU arithmetic is rounded/truncated and cannot be freely reassociated.
Canonical positive zero off-axis entries prove that only one product per
column can be nonzero. A selected zero retains the sign intersection of
all four products; exceptional operands use the existing exact scalar
arithmetic. Non-axis-aligned matrices preserve the original transform chain.
For a diagonal right matrix this removes twelve vector multiplications and
all twelve vector additions; an affine translation retains its full column.

### Shared media preparation

Installed-file media and optical address spaces use one bounded host
read-ahead lane per CDVD owner (at most one 2 MiB request). They retain
their own guest timing, layout, error and publication policy. Optical
readers opened by the shared image/volume loader retain the admitted
file handles. Both installed and optical readers use the shared
`ps2/positioned_file.hpp` offset-based read primitive (pread/OVERLAPPED).
Independent reads need no shared seek cursor or medium-wide position lock;
installed media still requires complete spans while optical media retains
short-read zero fill. The generic callback API remains
synchronous unless its caller explicitly admits immutable, retained,
worker-safe bytes with `open_retained`. Neither callback probes nor
IOP/EE RAM, counters or replay state run on the staging worker.

The optical path still schedules 400 µs plus 250 µs per sector and
observes exactly the original readiness/replay decisions. At a positive
publication poll it joins its staged bytes, even on a cold host; it never
adds a guest-visible retry because the speculative worker is late.
Missing staging credit, large requests, failed preparation and restored
jobs use the existing synchronous path. Direct nonblocking stream reads
retain their original behavior. A seek/stop, waiter release, checkpoint
or changed mount discards staged ownership without publishing stale
bytes; a canceled worker retains its single credit until completion.
Installed-file deadlines and exact-read failures, optical short-read
zero fill, both RAM publication boundaries and guest completion order
remain unchanged.

Use `disc_access` for the retained-source/worker, canceled-credit and
remount checks; the optical consumer's `ps2iopmediatest` checks deadline,
readiness, replay, stream restart, split-volume and checkpoint behavior.
This change overlaps host reads with guest work without shortening
emulated optical latency. It does not establish a retail load-time or
frame-rate speedup.

### Ordered host preparation scheduler

The EE/IOP, VU, graphics and WSI retain their existing owners and boundaries.
An immutable replacement image instead has three stages: read/validate its
header, reserve bounded staging credit and prepare its payload, then publish
on the render owner. Different payload preparations can overlap. Their credit
reservations and public completions still form the original ordered prefix.
A later header must not take credit ahead of an earlier header, and the head
must be removed before its successor can consume that credit. Failed headers,
refusals and failed bodies advance the same frontier. The existing job limit
(16), staging allowance (16 MiB, or one oversized image alone), cache budget
and upload interval budget (4 MiB) do not increase with worker count.

This is the restricted interval/dependency exercise motivated by OpenAI's
*A Polynomial-Time Algorithm for Three-Machine Unit-Job Scheduling*, family
124, §2.1–2.2 ([manuscript](https://github.com/openai/math/blob/a2bbc6fd79ca59f967fa6599169d1e688ca75185/preprints/A-polynomial-time-algorithm-for-three-machine-unit-job-scheduling-September-24-2026/paper.pdf)).
The paper's general theorem concerns unit jobs with identical processors; it
does **not** solve variable file I/O, memory credits, Vulkan ownership or the
PS2's guest timing. Here each published interval's independent preparation is
permitted to overlap, while the actual dependency frontier is kept exact. The
runtime does not run the manuscript's enormous polynomial-time search.

`Worker(cache_budget)` prepares independent immutable sources with three readers
on hosts reporting at least 16 hardware threads, two on 12–15, and one below
12 or when the count is unknown. Each read must use local buffers and independent
file positions. Readers sharing mutable state must use `Worker(cache_budget, 1)`.
Process settings cannot change either policy.
The consumer still owns all texture/cache/GPU publication; no work stealing
from EE, VU, GPU or WSI, and no new guest-time scheduler.

The same ordered-prefix idea coalesces notifications of the SPSC background
raster/replay inbox: only an empty-to-nonempty transition needs to wake a
consumer, and close always signals. The consumer still detaches and reverses
exact FIFO batches. A burst while the consumer owns an earlier job therefore
needs one signal for the burst, not one signal per queued job.

#### Reproduce the host-work microbenchmark

`tools/bench_replacement_work.cpp` reads synthetic, valid DDS files with the
production `dds::File` reader, XXH3, and optional SHA-256 (the authored-style
validation path). It checks all digests and FIFO identities. It excludes GPU,
render admission, retail assets and cold disk latency. It times submission
through ordered completion; it does not time the game's frame rate.

    clang++ -std=c++20 -O3 -march=native -pthread \
      -I runtime/include -I runtime/src -I runtime/src/render/gpu \
      tools/bench_replacement_work.cpp -o /tmp/tkte-bench-work
    /tmp/tkte-bench-work

For same-process comparisons with the former single-reader and per-job wake
implementations, make namespace-renamed copies of the old headers (this
only permits both versions to coexist in this benchmark):

    mkdir -p /tmp/tkte-work-ab
    git show b3729828a792dc5efca75594fe713b68acc27a50:runtime/src/render/gpu/replacement_worker.hpp | \
      sed 's/namespace ps2::renderer::gpu::replacement/namespace ps2::renderer::gpu::oldreplacement/g' > /tmp/tkte-work-ab/old.hpp
    git show b3729828a792dc5efca75594fe713b68acc27a50:runtime/src/ordered_job_inbox.hpp | \
      sed 's/namespace ps2/namespace oldps2/g' > /tmp/tkte-work-ab/oldinbox.hpp
    clang++ -std=c++20 -O3 -march=native -pthread \
      -I runtime/include -I runtime/src -I runtime/src/render/gpu -I /tmp/tkte-work-ab \
      -DTKTE_OLD_REPLACEMENT_HEADER='"old.hpp"' -DTKTE_OLD_INBOX_HEADER='"oldinbox.hpp"' \
      tools/bench_replacement_work.cpp -o /tmp/tkte-bench-work
    /tmp/tkte-bench-work

## Build the Vulkan renderer

The C++ interface in `engine/vulkan/include/at1/vulkan.h` shares Vulkan blend,
stencil and clear records directly with Rust via ash. Buffer-to-image copies
use Vulkan units. Offsets are bytes, row lengths and image heights are texels,
and a zero pitch selects tight packing. Rebuild the renderer and consumers
together when this header changes.

For NativeScene provide Rust 1.93, libclang, glslangValidator and SPIR-V tools.
Cargo dependencies must be available locally for offline builds.

    cargo fetch --locked --manifest-path engine/vulkan/Cargo.toml
    cargo rustc --offline --locked --release --lib --crate-type staticlib \
        --manifest-path engine/vulkan/Cargo.toml --target-dir target
    cmake -S . -B build -DCMAKE_CXX_COMPILER=clang++ \
        -DAT1_VULKAN_LIBRARY="$PWD/target/release/libat1_vulkan.a"
    cmake --build build --parallel

### Submit object-space geometry

For an indexed model, publish object-space XYZ, unscaled UV and RGBA bytes
as `ModelVertex` values. Place absolute 32-bit indices in the same immutable
buffer with vertex and index usage. `Draw::first` and `Draw::count` select
indices. `ModelSample` supplies the two poses, interpolation phase and
material coefficients. The vertex shader projects each point, scales UV,
applies tint and caps opacity before texture modulation.

[NativeModelStrips](runtime/src/render/gpu/native_model_strips.hpp) accepts
up to 64 points per batch. Bit i selects the triangle ending at point i.
Leave a gap for culled faces and the first two points after a restart.
Flush the writer before submission. A retained draw keeps its page alive
across rollovers. The caller still owns visibility decisions and any VU
state that later packets read.

#### Immutable model strip overlap

The page-local smooth-vertex reuse is inspired by the containment reduction
in Section 2 of OpenAI, *A Polynomial-Time 2-Approximation for Shortest
Common Superstring* (family 128, September 24, 2026),
[manuscript](https://github.com/openai/math/blob/a2bbc6fd79ca59f967fa6599169d1e688ca75185/preprints/A-Polynomial-Time-2-Approximation-for-Shortest-Common-Superstring-September-24-2026/paper.pdf).
Its preprocessing removes required strings already contained in another
without changing the common-superstring optimum. Unlike contiguous strings,
TKTE's indexed draws can reuse arbitrary already-resident positions of the
same immutable source, with the original order supplied by fresh indices.
The union of requested source positions is therefore sufficient within a
page; only the set difference must be uploaded for each new face mask. Flat
shading has different per-triangle color identity and is excluded from that
reuse. This is a separate, exact indexed-buffer implementation of the
containment/overlap idea, not the paper's general approximation algorithm
or a claim of its global factor-two guarantee. No external source code or
new dependency is incorporated.


For the sampling precision probe, add `--features shader-fixtures` to the
Vulkan Cargo build and run `ps2_immutable_image [--gpu] --sampling`.
It checks cutout RGB rounding, alpha thresholds and canvas scale on the device.

Run `ps2_model_vertex` with a software Vulkan device or add `--gpu` for a
hardware device. It checks actual pixels after sparse packing, interpolation,
material changes and page eviction. Run `ps2_recording_upload` with the same
device selection to check buffer leases across recorded, cancelled and
completed draws.

The CPU suite checks geometry before recording. `model_projection` and
`raster_projection` cover clipping, visibility, winding and transforms.
`gs_local_memory` and `local_texture` exercise circular GS storage, CLUT
selection, region repeat, mip chains and exact comparison of dirty regions.
For a local PSMCT32 move into a live color bank, `local_color_update` maps
the copied rectangle to raster pixel centers. Submit earlier draws before
uploading the patch and retain the other pixels for the next pass. `atlas_tiles`
checks indexed color, border coverage, subpixel alignment and cache reuse
across alternating palettes. These tests run without Vulkan or game data.

## Integration

When a game exposes a defect, use the [ownership and regression guide](AGENTS.md)
to trace it across the adapter boundary.

### Reusable adapter services

| Engine operation | What the adapter supplies |
| --- | --- |
| `ps2/utf8.hpp`, `ps2/named_text.hpp`, `ps2/localization.hpp`: strict decoding, bounded named substitutions and editable catalogs. Duplicate keys select no override; values are never reparsed. | Header, size limit, key and field schema, font coverage and fallback text. |
| `ps2/text_flow.hpp`: measured line breaking and fitting; `ps2/text_flow_ru.hpp` supplies optional Russian typography. | Text tokens, control codes, limits, allowed scales and measurements. |
| `ps2/font_raster.hpp`, `ps2/font_gdi.hpp`: face metrics, glyph masks, outlines and packed coverage. | Font identity, face provider, glyph repertoire, baseline and atlas geometry. |
| `ps2/native_adx.hpp`, `ps2/native_lossless_music.hpp`: bounded ADX member decoding with predictor-aligned seeking and loop replay, bounded WAV/FLAC source-window replacement and catalog admission. Use `ps2_attach_audio_sources(target)` to compile the native readers (including MIT-0 dr_flac). | Exact media identity, manifest tag, selected cue, guest-facing loop/stop/status and clock ownership. Does not replace SPU2 or the device callback. |
| `ps2/audio_source_work.hpp`, `ps2/native_stereo_stream.hpp`, `iop/native_sample_voice.hpp`: replaceable producer lanes and shared prefix admission, bounded native stereo producer with ADX restore/fallback, immutable sample-bank voice DSP and serialized voice state. | Source lease and prefix admission, cue identity, worker scheduling and mixer-credit return, note allocation/register parameters, game clock and checkpoint ownership. |
| `ps2/audio_codec.hpp`, `ps2/adx_cursor.hpp`, `ps2/wave_pcm.hpp`, `ps2/audio_mix.hpp`: ADX history and partial-block playback, bounded RIFF PCM reads, sample conversion and mixing. | Source reads, scale convention, accepted rates, looping and gain. |
| `tools/tkte_media.py`: ISO9660 records and layered volumes, checked range copies with optional hashing. | Image identity, allowed layout, destination paths and publication. |
| `tools/tkte_dispatch.py`: check generated entry, ordered placements including zero-fill, unit inventory and boot dispatch against ELF32. | Admission of the executable and stage/cache ownership. Run on the final generated files, including reused results. |
| `ps2/file_bytes.hpp`: whole-file reads with pre-allocation bounds and exact EOF, including caller-owned output spans. | Ordinary host path, size policy and content verification. Keep mounted and no-follow readers on their existing handles. |
| `ps2/atomic_file.hpp`, `host/input/key_snapshot.hpp` and `host/window/display_transaction.hpp`: checked replacement, input snapshots and rollback of rejected window changes. | Settings schema, conflict handling, retry policy and display validation. |
| `ps2/lzr.hpp`, `ps2/tim2.hpp`, `ps2/gs_image_transfer.hpp`, `ps2/texture_atlas.hpp`: bounded resource decompression, picture descriptors and upload/atlas math. | Member selection, RAM mappings, SDK alignment and instruction continuation. |
| `ps2_attach_sprite_geometry`, `ps2_attach_effect_renderer`: optional HSE part geometry, waves, sprite sampling, attachment leases and Vulkan recording. | Actor and mode selection, projection input, bias, draw order, authored materials and effects. |
| `ps2/presentation_exchange.hpp`, `ps2/presented_history.hpp`, `host/input/pointer_queue.hpp`: receipt handoff, bounded history and input publication. | Input meaning, action lifetime, presentation counters and snapshot contents. |
| `ps2/scene_journal.inl`, `ps2/gif_stream.hpp`, `ps2/gs_packet.hpp`: typed ordered publication, packet cursor and GS primitive assembly. | Command vocabulary, routes, checkpoint bindings and accepted traffic. |
| `ps2/world_geometry.hpp`, `world_mesh_packing.hpp`: immutable vertex windows, deferred order, normal prefixes and GPU packing. | Asset import, topology selection, authored animation and material rules. |
| `scene_reuse.hpp`, `native_pose_pages.hpp`, `capture_completion.hpp`, `present_capture.hpp`: sealed scene reuse, pose uploads, capture requests and completion. | Scene revisions, presentation and diagnostic requests. |
| `sprite_texture_bounds.hpp`, `texture_coverage.hpp`, `scene_bank_copy.hpp`, `additive_ribbon.hpp`: sampling footprints, opacity proofs, copy admission and ribbon closure. | Identify the authored primitive, material and surface owners. |
| `render/gpu/texture_region.hpp`, `replacement_intake.hpp` and `replacement_residency.hpp`: crop, packed or decoded DDS, retry timing, stable-node LRU, exact immutable payload groups, stream matching and bounded memoization. | Texture identity, layer priority, representation, visibility and pinning policy. |
| `ps2/vif_transfer.hpp` and `runtime/src/ee`: VIF command and DIRECT lengths, parked-thread device clock. | Packet routing, wait conditions and checkpoint priority. |
| `host/pad_port.hpp`: input edges, device handoff and neutral gating. | Device observations, bindings and game actions. |
| `runtime/src/render/packet_ring.hpp`: bounded byte-message transport (FIFO, batched publish, wrap, oversized payload spill and wakeup). `ps2_attach_packet_ring(target)` attaches the optional runtime. | Command ID, payload format, thread roles and guest/device behavior. Typed scene journals remain separate. |
| `runtime/src/render/ordered_pages.hpp`, `runtime/src/async_raster_spool.hpp` and `render/gpu/replacement_worker.hpp`: ordered storage, raster retention and budgeted FIFO publication. | Payloads, cache cost and visibility policy. |
| `submission_queue.hpp`, `submission_worker.hpp`, `concurrent_submissions.hpp`: ordered credits, worker shutdown, arbitration and Vulkan submission. | Work class, recording/capture budget, presentation and error policy. |
| `surface_programs.hpp`, `scene_images.hpp`, `scene_buffers.hpp`, `scene_depth.hpp`, `ps2/indirect_readback.hpp`: format programs, backing leases, feedback budget, mapped buffers, depth snapshots and completion. | Formats, requested passes, dimensions, limits and interpretation of the results. |
| `scene_history.hpp`, `scene_storage.hpp`, `scene_prefix_cache.hpp`, `ps2/scene_retirement.hpp`: timed histories, reusable storage, submitted prefixes and generation retirement. | Object identity, visibility, admission and invalidation events. |
| `render/device_transport.hpp`, `render/packet_lanes.hpp`, `ee/gif_transport.hpp`, `ee/packet_device.hpp`: lane publication, barriers, GIF transfer and GS state. | Packet payloads, traffic policy, guest bindings and video output. |
| `ps2/native_file.hpp`, `ps2/installed_catalog.hpp`, `ps2/installed_components.hpp`, `ps2/installed_root.hpp`, `ps2/afs.hpp`, `ps2/retained_bank.hpp`, `ps2/audio_clip_work.hpp`: positioned sources, retained directory and component identity, archive members and clip preparation. | Layout, accepted names, media selection, guest publication and timing. |
| `host/input/binding_edits.hpp`, `pad_events.hpp`, `mouse_profile.hpp`, `host/window/controller_input.hpp`, `desktop_session.hpp`, `popup_menu.hpp`, `notification_text.hpp`: edit transactions, device events, mouse settings and desktop controls. | Bindings, game actions, labels, fonts and menu policy. |
| `raster_compiler.hpp`: layout creation, independent shader families, bounded parallel compilation and join. | Material signatures, optional programs, startup utilities and diagnostics. |
| `descriptor_cache.hpp`, `prepared_vertex_cache.hpp`, `resource_pool.hpp`: descriptor retention, immutable vertex reuse and GPU storage leases. | Exact operands, compatibility, byte limits and the queue ordering or completion guarantee. |
| `ps2/range_reader.hpp`, `ps2/replay_cache.hpp`: cancellable reads of retained sources and bounded clip reuse. | Slots, mount validation, guest memory/status publication, clip keys, costs and admission policy. |
| `tools/tkte_vulkan.py`: build the pinned Vulkan crate, verify Cargo output and publish an immutable archive. | Workspace, SDK paths, staging and fixture packaging. |
| `tools/tkte_optimization.py`: ThinLTO options and content-bound PGO snapshots. | Workspace layout and build receipts. |

### Check a consumer

Pin `Xipong/TurboKurwaTwinEngine/.github/actions/checkout-runtime` by full commit SHA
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
names both files. Even inside a larger file the checker compares complete
executable blocks of at least 64 tokens and four semicolons, ignoring the
enclosing function name. New, untracked sources are checked locally too.

Keep the translator and Vulkan backend out of the adapter's `recomp/` and
`engine/vulkan/` directories. In production sources, submit through NativeScene
instead of calling Vulkan command, queue, creation or destruction functions.
The same boundary applies to `at1VkSubmit*`, render pipeline and layout creation,
and direct Cargo builds of the renderer in Python. Worker, cache and pool hints
are advisory: check for a shared primitive before implementing new scheduling
or resource management. Do not remove game-specific policy just to silence one.
Use `read_blocks` or `RgbaIntake` rather than reading a DDS payload directly.
Header inspection, unrelated archive readers and standalone driver probes in
`tools/` or `tests/` remain possible. These lexical rules do not resolve types
or catch independent rewrites. Review the operation's inputs and owner as well.

### Integrate the runtime

Pin a commit of `https://github.com/Xipong/TurboKurwaTwinEngine.git` in the consumer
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
  A prelinked title can supply `ee::Program` regions backed by independent
  immutable spans. The loader checks all destination ranges before retiring
  live writers, clears uninitialized tails and publishes bytes in order.
  ELF consumers use the same installer after address translation.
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
  A soft reset drops outstanding DMA jobs and serial transfers without
  ejecting the card or discarding samples already accepted into RAM.
* SIF uses the protocol found in the reboot image. Copied packets are
  complete when the copy returns. Interrupt callbacks run on a permitted
  dispatch. Timer status, mailbox payloads, registered drivers, RPC
  ownership, queued device work and interrupts survive a checkpoint.
  Releasing a thread detaches its current wait. A late disc, module or
  RPC completion cannot wake a later wait on that thread. An RPC request
  packet remains reserved until the outstanding transfer completes.
  CDVD jobs retain their own SIF reply handles. On restore each handle must
  be unique among outstanding jobs and match the held server and method.
* CDVD and CDVDFSV share one drive, stream cursor, ring capacity and bank
  count. A native file can publish at the first eligible dispatch. An
  optical image uses one 400 us seek plus 250 us per sector, with a 1 ms
  retry for unavailable data. Splitting the same image across host files
  leaves the IOP, RPC and stream timing unchanged. A direct stream poll
  cannot consume unavailable sectors. A blocking reader wakes on delivery,
  and a stop or seek releases it without writing the canceled payload.
  A checkpoint preserves the pending transfer and its reader. These are
  emulated timing rules.
* The SIO2 snapshot saves the serial queue, drain position, controller
  mode, mask, motor mapping and both samples latched at VBlank. A poll
  later in the same tick sees the same buttons, axes and pressures. Loading
  clears queued host input, stops vibration and leaves the external card in
  place. The next VBlank takes fresh input. The first mount seeds a formatted
  default card in a new profile. Existing images, explicitly erased cards
  and recovery files are never seeded over.
  A damaged card requires a verified backup and a preserved original.
  Compare an initial image with the independent filesystem implementation
  using `python -B tests/pc_card_oracle.py path/to/ps2savetest`.
* The host selects the writable profile once. A separate card path never
  redirects keys, reports, quick saves or the Vulkan cache. An explicit
  `--quick-dir` moves the quick-save and report destination only.
* `ps2/vif_unit.hpp` owns FIFO assembly, control commands, status registers
  and interrupt stalls. Each adapter routes completed commands to the
  execution and graphics paths available to that guest.
  `ps2/gs_types.hpp` defines GS pixel storage modes and the common vertex
  format. The renderer owns the state specific to its scene representation.
* Both renderers use `checkpoint_planes.hpp` to capture physical color and
  depth in one ordered Vulkan submission. The saved texel counts are checked
  against each surface before upload. A uniform D32 plane uses one word.
  Its full size comes from the matching uncompressed color plane. This keeps
  subpixel detail, including a field displayed before the next scene draws.
* Each scene author supplies a MaterialProfile and selects eligible textures.
  The renderer owns the shared Vulkan code, shader registry, mip generation
  and resource management. Effects, UI, material recognition and assets stay
  with the author. Existing at1-prefixed ABI and archive names are retained.
* `cmake/desktop.cmake` binds the same SDL sources to the desktop player
  and virtual controller fixture. The host owns display mode discovery,
  window transitions, keyboard and mouse sampling and input configuration.
  Keyboard and controller events use the same digital button order. Adapters
  choose the confirm button and the shoulder layout in `input/pad_layout.hpp`.
  `ps2/pad_presses.hpp` retains short digital presses until the simulation
  samples them, inserting a release between repeated presses on one button.
  Publish under the pad lock and project once per latch, not once per poll.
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
* Playback requires `ps2-inputs 2` and `check-every 15 slices 64`. Both pad
  records include L2, R2, Cross and Square pressure. Omitted ports start at
  the power-on defaults (idle first pad, disconnected second pad). Later
  frames retain the last recorded sample. A power-on recording can also
  name a boot mode. Only its adapter can accept that mode before
  execution. A recording made from a checkpoint cannot set it. The parser
  rejects the retired pace directive, out-of-range values and ambiguous
  checkpoints. Both installed and optical media journal guest-visible
  readiness polls as `io-wait` ranges. A replay holds a warm result or
  waits for the backing reader at the recorded poll. Speculative reads
  never advance the journal.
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
* The EE records the actual source-ready time separately from the pacing
  boundary in `host/presentation.hpp` before enqueueing.
  `host/visual_clock.hpp` samples that timeline once per output. The shared
  `ps2/visual_timeline.hpp` history keeps immutable coefficients and reserves
  phases 0 and 1 for exact endpoints. Adapters define continuity, scene
  ownership, token width and the default presentation rate.
* `ps2/source_material_program.hpp` compiles shared GS registers into the
  raster program. The caller supplies the target width and material selection.
  For draws with one sampler, `single_filter_linear()` resolves the active
  TEX1 filter. A shader supporting separate filters can use `mip_policy` directly.
* The readback pool reuses idle mappings by size. The graphics owner controls
  allocation, submission, CPU access and retirement for its device.
* Source-level integration allows inline access to hot memory and CPU paths.
  There is no requirement that two game executables share a save format or a
  dynamically loaded plugin ABI.

See PROVENANCE.md for source attribution and redistribution notices.

## Device policies

The IOP interpreter runs blocks by default. For instruction-level comparison use
`PS2_IOP_BLOCKS=0`. A list of hexadecimal addresses in `PS2_IOP_PROBE` also
selects single stepping and logs the matching instructions. Optionally set
`PS2_IOP_PROBE_MEM` to a register number to inspect a RAM window.
The IPU has an optional PS2_IPU_OBSERVER_HEADER compile definition for the decoder
translation unit. It provides ps2::ipu_observer::start(frame_counter), DecodeScope
with record_starvation(), and finish(stream). Without it no tracing code is built.
Callbacks observe an operation and must not drive the hardware clock.

The MPEG inverse transform also uses a finite tensor-axis saving, inspired by
[OpenAI math family 130, *Finite tensor savings and exact Fourier circuits*](https://github.com/openai/math/blob/a2bbc6fd79ca59f967fa6599169d1e688ca75185/preprints/Finite-tensor-savings-and-exact-Fourier-circuits-September-25-2026/main.pdf)
(Introduction and §1.1). Rather than transfer the paper's unrestricted exact
complex arithmetic theorem, the decoder exploits a restricted, exact case:
when nonzero coefficients have only one varying axis, the other axis has the
same stored DC multiplier in all eight coordinates. Calculate the eight
unique pixels with the original binary64 product/add order and replicate
those values. For mixed blocks restricted to the lowest two frequencies of
each axis, plus an optional (7,7) corner, only three first-pass rows can
contribute. Reuse the DC row's vertical product without reassociating the
other two products. BDEC tracks the pre-corner positions and the dispatcher
reads the actual corner after MPEG mismatch control. All other mixed blocks
retain the general transform. `idct_exact` compares the portable and AVX2
paths to the old pixel oracle, and `ipu_bdec` covers register/FIFO output.
No claim is made about the paper's asymptotic complexity for MPEG blocks.

The shared host audio stretcher is `host/stretch.cpp`. The adapter supplies the
SDL key mapping, frame rate defaults and scene callbacks. The Vulkan disk cache
and both consumers use the same `runtime/include/at1_sha256.hpp` implementation.

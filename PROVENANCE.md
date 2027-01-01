# Source provenance

The base runtime is MIT licensed. Preserve LICENSE and the additional notices
in licenses/ when distributing relevant source or binaries.

* Xipong/ArTonelico-NativeRemaster, 18117124900eea4460343b8c599957d21e98e499,
  upstream/runtime (MIT). Sources for recomp/, the NativeScene and Vulkan
  renderer under engine/, optimization settings, EE support, common runtime
  headers, IPU, host scheduling, timing, input and platform code. Game-specific
  providers and effects are retained in the consumer. The renderer includes
  adaptations of the maintainer's tested mip and anisotropic sampling path.
* Xipong/GT4-ATRuntime, 3de81bccc9ca28d9d066095b909787a4fc794aa1, source/
  (MIT). Sources for the state stream, vector execution and transfer logic,
  device scheduling, read delivery, GPU support and corresponding changes to
  the common code. Identical host files and headers occur in both projects.
* The shared IOP and controller fixtures, including tests/mcformat.py and
  tests/pc_card_oracle.py, extend tests from Xipong/ArTonelico-NativeRemaster
  (fc3f16aae911c67019172c211a7fb664cbc68dc1) and Xipong/GT4-ATRuntime
  (2c6dc4062ec1d6669a57f368bcd762309bfc0292). Their source references
  and license notices are retained.
* Xipong/ArTonelico-NativeRemaster, f6a83a66d46fdecd301ed215d77de4b521303bde, upstream/runtime (MIT).
  Bounded ADX decoder, lossless PCM replacement catalog and adapted dr_flac reader
  (vendor provenance and MIT-0 notice in licenses/runtime/dr_flac-README.md).
  The format tag, media identity, cue selection, audio clocks and game hooks
  remain the responsibility of the consumer.
* Xipong/GT4-ATRuntime, 210454dec731868c276e3eddad2e1aa6043b823d,
  bounded packet ring and its payload-independent transport stress fixture (MIT; retained runtime notice).
* Xipong/ArTonelico-NativeRemaster, e23189e1ea7a56ad983dc29204722ef410850016 (MIT):
  extracted source-work/prefix transport and stereo decoder producer, immutable
  ADPCM bank view and sample voice DSP. Game-specific AFS and EzMIDI policies
  are retained in the consumer.
* Device/adapter boundaries, CMake integration, tests and documentation are
  maintained here. Git dependencies are pinned in engine/vulkan/Cargo.lock.
  Rust dependency sources and compiled shaders are not vendored here.

The original runtime notice is reproduced in licenses/runtime/LICENSE. The
IPU VLC tables derive from Play! (licenses/runtime/ipu-NOTICE). Retain the
xxHash notice where applicable. Downstream packaging must also include the
notices for the actual linked dependencies of each build.

## Numerical certification of native strip winding

The adaptive sign check is an independent implementation inspired by the
stage-wise numerical certification and unresolved-case fallback in OpenAI,
*The maximum number of mutually unbiased bases in dimension six* (family 266,
September 24, 2026), [`VERIFY.md`](https://github.com/openai/math/blob/a2bbc6fd79ca59f967fa6599169d1e688ca75185/preprints/The-maximum-number-of-mutually-unbiased-bases-in-dimension-six-September-24-2026/verification/saved-run/VERIFY.md)
and its `stageC.cpp` / `ub.cpp` verification sources. No manuscript proof or
source code is incorporated; the MUB theorem itself makes no claim about
rendering. The reference checks compiler and arithmetic assumptions before
using numerical exclusions and retains unresolved records for refinement.
Here an unproved sign is refined, not treated as a rejected draw.

The winding predicate applies to the already-projected binary32 homogeneous
coordinates, not an ideal unrounded model or a replacement for GPU clip rules.
Its six determinant monomials have at most five rounded operations along any
path. For finite coordinate magnitudes at most M <= 2^24, the SIMD rejection
threshold is `2^-17 * M^3 + 2^-72`, conservatively covering those operations
and subnormal flushing (an input perturbation <= 2^-126 is amplified by at
most M² per term). The fallback computes each pair product exactly in
binary64 (48 significand bits), filters the six-term sum with a conservative
binary64 error bound, and resolves remaining finite inputs by exact FMA
residuals and error-free TwoSum expansions. IEEE binary32/binary64,
round-to-nearest and non-reassociated operations are assumed. Nonfinite
winding cannot be certified. Strip parity, author masks and the homogeneous
clip-plane tests retain their existing contract.

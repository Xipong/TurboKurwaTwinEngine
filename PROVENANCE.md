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
* Device/adapter boundaries, CMake integration, tests and documentation are
  maintained here. Git dependencies are pinned in engine/vulkan/Cargo.lock.
  Rust dependency sources and compiled shaders are not vendored here.

The original runtime notice is reproduced in licenses/runtime/LICENSE. The
IPU VLC tables derive from Play! (licenses/runtime/ipu-NOTICE). Retain the
xxHash notice where applicable. The renderer license texts are preserved
in licenses/renderer. Downstream packaging must also include the notices for
the actual linked dependencies of each build.

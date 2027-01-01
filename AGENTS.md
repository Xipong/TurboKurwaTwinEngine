# TurboKurwaTwinEngine

## Find the first incorrect result

One game is enough to expose an engine bug. Trace the smallest failing operation
from the adapter input to the first incorrect value, event or pixel. Record the
engine commit the consumer actually built. Check the [integration contract](README.md#integration)
and the relevant call site before assigning work or proposing a fix.

- **Engine.** A valid input produces the wrong result, or the shared API cannot
  express a required operation. Fix the owning implementation here. EE translation
  lives in `recomp/`, common execution, transfers and device scheduling in
  `runtime/`, shared clocks and audio utilities in `host/`, and NativeScene,
  texture lifetime, sampling and Vulkan in `engine/`.
- **Adapter.** The game supplies the wrong input or policy. Keep memory mappings,
  disc layout, event payloads, save format, material recognition, authored effects,
  UI and gameplay with the consumer. An `at1` symbol alone says nothing about
  ownership.

For example, the adapter selects the texture and declares its filter. If a valid
point draw starts sampling linearly when another draw creates mips, fix sampling
here. Test both draws sharing the image. Keep the linear draw working.

## Changes and review

Before adding an adapter helper, check the integration table in README.md
and both call sites. If the operation can be specified and tested without
game data, put that mechanism here and pass the game's policy as data.
For example `replacement_intake.hpp` reads DDS payloads; the game selects
the file and representation. Extend `tools/check_core.py` and its negative
and positive cases in `tests/test_core_boundary.py` for new enforceable seams.
Consumers must pin both the runtime and the checker when adopting a new rule.

- Express missing behavior in terms of device state, data or capabilities.
  Reject title switches, magic guest PCs, asset hashes, frame exceptions and
  per-game build flags that select a workaround. Keep one implementation.
- Ask delegated agents to bring back the failing input and its owner. If a
  consumer is unavailable, preserve the minimal reproducer and name the
  unverified integration. Never require retail data to build standalone tests.
- Add or extend a regression in `tests/` that fails before the fix and observes
  the result afterwards. Include a nearby case that must stay unchanged.
  Follow [the build instructions](README.md#build-the-translator-and-run-the-tests).
  For GPU behavior, exercise the Vulkan path and check its output. For example,
  [immutable_image](tests/immutable_image.cpp) checks image identity with the
  Vulkan library linked. The default standalone build omits Vulkan.
- Keep consumer updates separate. Link the engine change and exact revision,
  then verify the original scenario and the affected path in the other consumer
  on that revision. Report which checks ran, including hardware or software
  rendering when relevant. Keep existing pixel, timing and state checks intact.

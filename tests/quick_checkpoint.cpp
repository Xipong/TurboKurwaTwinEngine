#include "ps2/state_stream.hpp"
#include <atomic>

namespace ps2::quick {
constexpr unsigned kSave = 1, kLoad = 2, kReport = 4;
std::atomic<unsigned> g_requests{};
bool g_resumed{}, halted{};
void halt(const std::string &) { halted = true; }

namespace kernel {
struct CheckpointBusy : std::runtime_error {
    CheckpointBusy() : std::runtime_error("in interrupt") {}
};
}

// Simulate the machine boundary. A busy save can already have emitted
// bytes. A damaged section can fail after modifying registers.
enum class Mode { normal, busy, error, empty };
struct MachineCheckpoint {
    static void prepare_file_load();
};
struct Machine {
    Mode mode = Mode::normal;
    bool writable = true, rollback_fails = false;
    std::uint32_t image = 42;
    unsigned captures{}, prepares{}, restores{};
} slot;

void preflight_state_load(const std::uint8_t *, std::size_t size, MachineCheckpoint) {
    if (size != sizeof slot.image + 1) throw std::runtime_error("bad envelope");
}
void capture_checkpoint(state::Writer &w, MachineCheckpoint) {
    ++slot.captures;
    if (slot.mode == Mode::empty) return;
    w.pod(slot.image);
    if (slot.mode == Mode::busy) throw kernel::CheckpointBusy();
    if (slot.mode == Mode::error) throw std::runtime_error("snapshot failed");
    std::uint8_t ok = 1;
    w.pod(ok);
}
void MachineCheckpoint::prepare_file_load() {
    ++slot.prepares;
    if (!slot.writable) throw std::runtime_error("card write failed");
}
bool restore_checkpoint(const std::uint8_t *data, std::size_t size, MachineCheckpoint) {
    ++slot.restores;
    state::Reader r(data, size);
    std::uint8_t ok{};
    r.fields(slot.image, ok);
    r.require_end();
    if (!ok || (slot.rollback_fails && slot.image == 42)) return false;
    g_resumed = true;
    return true;
}

#include "quick_checkpoint.inl"
} // namespace ps2::quick

int main() {
    using namespace ps2::quick;
    std::string why;
    ps2::state::Writer saved;
    std::uint32_t replacement = 77;
    std::uint8_t ok = 1;
    saved.fields(replacement, ok);
    const auto load = [&] { return restore_quick_state({}, saved.out, why); };

    if (restore_quick_state({}, {}, why) != LoadResult::refused || slot.captures) return 1;
    slot.mode = Mode::busy;
    for (unsigned i = 0; i < 59; ++i) {
        if (load() != LoadResult::requeued || g_requests.exchange(0) != kLoad) return 2;
    }
    // A concurrent F5 has its own budget. Exhausting F8 must leave F5 pending.
    ps2::state::Writer another;
    if (g_save.capture(another, why, {}) != Serialized::requeued) return 3;
    if (load() != LoadResult::failed || why != "in interrupt" || g_requests.exchange(0) != kSave) return 4;
    if (load() != LoadResult::requeued || g_requests.exchange(0) != kLoad) return 5;
    slot.mode = Mode::error;
    if (load() != LoadResult::failed || why != "snapshot failed") return 6;
    slot.mode = Mode::empty;
    if (load() != LoadResult::failed || slot.prepares || slot.restores || slot.image != 42) return 7;
    slot.mode = Mode::normal;
    slot.writable = false;
    if (load() != LoadResult::failed || slot.prepares != 1 || slot.restores) return 8;

    slot.writable = true;
    saved.out.back() = 0;
    if (load() != LoadResult::rolled_back || slot.image != 42 || g_resumed || halted) return 9;
    if (slot.prepares != 2 || slot.restores != 2) return 10;
    saved.out.back() = 1;
    if (load() != LoadResult::loaded || slot.image != 77 || !g_resumed || halted) return 11;
    slot.image = 42;
    slot.rollback_fails = true;
    saved.out.back() = 0;
    if (load() != LoadResult::halted || !halted || slot.restores != 5) return 12;
    return 0;
}

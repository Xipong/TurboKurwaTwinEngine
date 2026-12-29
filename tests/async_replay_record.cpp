#include "async_replay_record.hpp"
#include "ps2/os.hpp"
#include "ps2/quick_file_worker.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <semaphore>
#include <source_location>

namespace ps2 {
Cpu g_cpu{};
alignas(64) std::uint8_t g_ram[kRamSize]{}, g_spr[kScratchpadSize]{};
std::uint64_t now() { return 1234567; }
}

using namespace ps2;

static void frame(std::uint64_t n) {
    g_cpu.pc = 0x100001;
    g_cpu.sa = 9;
    g_cpu.r[3].d[0] = 100 + n;
    g_cpu.hi.d[1] = 2 * n;
    g_cpu.lo.d[0] = n + 4;
    g_cpu.f[7] = 57;
    g_ram[n * (kRamSize / 64)] = static_cast<std::uint8_t>(n);
    g_spr[n] = 5;
}

static void check(bool passed, std::source_location at = std::source_location::current()) {
    if (passed) return;
    std::fprintf(stderr, "%s:%u: check failed\n", at.file_name(), unsigned(at.line()));
    std::abort();
}

static void recording() {
    const auto path = std::filesystem::temp_directory_path() /
        ("ps2-replay-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".inputs");
    const auto read = [&] {
        std::ifstream in(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    quick::AsyncReplayRecord sink(os::open(os::utf8(path), "wbx"));
    const std::string header = "ps2-inputs 2\ncheck-every 15 slices 64\n";
    const std::string gas = "p1 1 4000 128 128 128 128 255 255 1 27 255\n";
    const std::string brake = "p1 30 8000 128 128 128 128 255 255 1 255 92\n";
    check(sink.flush(header));
    // Golden hashes from the synchronous writer, including a non-default
    // slice count used by older recordings. Pad lines precede a same-frame h.
    const auto prefix = header + gas + "h 15 560b5521\n" + brake + "h 30 3aeba227\n";
    for (unsigned n = 1; n <= 60; ++n) {
        frame(n);
        check(sink.post(quick::capture_frame_digest(n), n == 1 ? gas : n == 30 ? brake : "", n == 60));
        if (n == 30) {
            check(sink.flush()); // an F9 snapshot must not finish the run
            check(read() == prefix);
        }
    }
    check(quick::capture_frame_digest(61, 32).finish() == 0x56df42e1b838ccd4ull);
    check(sink.flush("e 60\n"));
    sink.close();
    check(!sink.failure() && !sink.pending_bytes());
    check(read() == prefix + "h 45 fe8253a9\nh 60 1113cae9\ne 60\n");
    check(!sink.flush());

    // A caller can close between scheduled flushes. Preserve accepted pad
    // lines even when the journal has not yet written them to stdio.
    quick::AsyncReplayRecord tail(os::open(os::utf8(path), "wb"));
    check(tail.post(quick::capture_frame_digest(1), gas, false));
    tail.close();
    check(!tail.failure() && !tail.pending_bytes() && read() == gas);

    quick::AsyncReplayRecord broken(os::open(os::utf8(path), "rb"));
    check(!broken.flush(header));
    check(broken.failed() && broken.failure()->code);
    broken.close();
    check(std::filesystem::remove(path));
}

static void bounded_worker() {
    std::binary_semaphore entered(0), resume(0);
    std::string order;
    quick::Worker worker;
    check(worker.post([&] {
        entered.release();
        resume.acquire();
        order += '1';
    }));
    entered.acquire();
    check(worker.post([&] { order += '2'; }));
    check(worker.post([&] { order += '3'; }));
    check(!worker.available() && !worker.post([] {})); // active write counts
    check(!worker.stop_for(0));
    resume.release();
    check(worker.stop_for(5000));
    check(order == "123" && !worker.post([] {}));
}

int main() {
    recording();
    bounded_worker();
}
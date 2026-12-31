#include "../runtime/src/render/gpu/replacement_worker.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <future>
#include <memory>

namespace {
constexpr std::size_t MiB = 1u << 20;
struct Gate {
    std::promise<void> entered, resume;
};
struct Source {
    std::size_t bytes;
    Gate *gate = nullptr;
};
struct Intake {
    std::unique_ptr<int> image;
    std::size_t bytes{};

    static Intake read(const Source &source, const auto &admit) {
        if (source.gate) {
            source.gate->entered.set_value();
            source.gate->resume.get_future().wait();
        }
        // Account like the real decoder, without allocating megabytes of pixels.
        if (!admit(source.bytes)) return {nullptr, source.bytes};
        return {std::make_unique<int>(42), source.bytes};
    }
};
}

int main() {
    Gate gate;
    constexpr auto limit = 6 * MiB;
    const Source sources[] = {
        {limit + 1}, {5 * MiB}, {limit + 1},
        {2 * MiB}, {3 * MiB}, {MiB}, {1}, {1, &gate}
    };
    ps2::renderer::gpu::replacement::Worker<Source, Intake> worker(limit);
    for (const auto &source : sources)
        if (!worker.enqueue(source)) std::abort();

    // The single reader has committed the entire prefix and is still busy
    // on the final source. No scheduling assumptions about readiness.
    if (gate.entered.get_future().wait_for(std::chrono::seconds(5)) != std::future_status::ready)
        std::abort();
    std::size_t next = 0;
    const auto publish = [&](const Source &source, Intake &&intake) {
        if (&source != &sources[next++] || intake.bytes != source.bytes ||
            bool(intake.image) != (source.bytes <= limit)) std::abort();
        auto retained = std::move(intake.image);
        if (retained && *retained != 42) std::abort();
    };
    // Refusals charge zero even before/after an oversized first image.
    if (!worker.drain_ready(publish) || next != 3) std::abort();
    // No skipping the 3 MiB head to fit its smaller successor.
    if (!worker.drain_ready(publish) || next != 4) std::abort();
    if (!worker.drain_ready(publish) || next != 6) std::abort(); // exactly 4 MiB
    if (!worker.drain_ready(publish) || next != 7) std::abort();
    if (worker.drain_ready(publish) || next != 7) std::abort();
    gate.resume.set_value();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!worker.drain_ready(publish)) {
        if (std::chrono::steady_clock::now() >= deadline) std::abort();
        std::this_thread::yield();
    }
    if (next != 8 || worker.drain_ready(publish)) std::abort();
    std::puts("Replacement FIFO publication PASS");
}

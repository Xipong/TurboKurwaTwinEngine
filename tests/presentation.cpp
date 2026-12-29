#include "presentation.hpp"

namespace hp = host_presentation;
using namespace std::chrono_literals;

int main() {
    // No override must preserve both a game default and a user-selected cap.
    for (int initial : {60, 120, 144, 0}) {
        int fps = initial;
        if (!hp::parse_limit(nullptr, fps) || fps != initial) return 1;
        if (hp::parse_limit("2147483648", fps) || fps != initial) return 2;
        if (!hp::parse_limit("0", fps) || fps != 0) return 3;
    }

    // A monitor change must not drop a custom cap or a windowed restore size.
    const auto sizes = hp::sizes_for_display({1920,1080}, {1400,850},
        {{1920,1080},{0,0},{320,240},{999999,1080}});
    if (sizes.front() != std::pair{320,240} || sizes.back() != std::pair{3840,2160} ||
        std::count(sizes.begin(),sizes.end(),std::pair{1920,1080}) != 1 ||
        std::count(sizes.begin(),sizes.end(),std::pair{1400,850}) != 1) return 20;
    const auto choices = hp::rates_for_display(hp::presentation_rates, 75, 171);
    for (const int rate : {0, 75, 171, 200, 360})
        if (std::count(choices.begin(),choices.end(),rate) != 1 || choices.back() != 0) return 21;

    hp::Boundary gate;
    const hp::Clock::time_point start{};
    if (hp::render_wakeup(start, false, false, start, 250us) != start + 4ms ||
        hp::render_wakeup(start, false, true, start + 1ms, 250us) != start + 250us ||
        hp::render_wakeup(start, true, true, start + 100us, 250us) != start + 100us ||
        hp::render_wakeup(start, true, false, start, 250us) != start + 250us ||
        hp::render_wakeup(start, true, false, start + 2ms, 250us) != start + 2ms ||
        hp::render_wakeup(start, true, false, start + 10ms, 250us) != start + 4ms) return 13;
    gate.configure(120);
    if (gate.limit() != 120 || !gate.begin(start)) return 4;
    gate.ee_vblank();
    gate.completed(true, start + 1ms);
    gate.configure(120);
    if (gate.begin(start + 8ms) || !gate.begin(start + 8'333'333ns)) return 5;
    if (!gate.begin(start + 16'666'666ns) || gate.deadline() != start + 25ms) return 6;

    // A missed period starts one new grid, with no burst of extra samples.
    if (!gate.begin(start + 60ms) || gate.begin(start + 60ms)) return 7;
    gate.completed(false, start + 61ms);
    const auto stats = gate.snapshot();
    if (stats.deadline_resyncs != 1 || stats.presents != 1 || stats.failed != 1 ||
        stats.ee != 1 || stats.capped != 2) return 8;
    gate.configure(0);
    if (gate.limit() != 0 || !gate.begin(start + 61ms) || !gate.begin(start + 61ms)) return 9;
    // Match the full EE token before narrowing it to the consumer's width.
    constexpr auto token = (std::uint64_t{1} << 32) + 7;
    // A paced source can finish early. Handoff and latency start at its
    // real completion, while interpolation still follows the pacing edge.
    hp::source_stamp = {token, start + 2s, 20ms};
    const auto wide = hp::source_frame<std::uint64_t>(token, 3, 123, true, start + 1980ms);
    const auto narrow = hp::source_frame<std::uint32_t>(token, 4, 321, false);
    if (wide.token != token || narrow.token != 7 || wide.epoch != 3 || narrow.epoch != 4 ||
        wide.time_ns != 123 || narrow.time_ns != 321 || wide.host_time_ns != 2'000'000'000 ||
        narrow.period_ns != 20'000'000) return 10;
    const auto receipt = hp::ready_receipt(wide);
    if (receipt.frame != token || receipt.epoch != 3 || receipt.ready != start + 1980ms ||
        wide.ready_ns != 1'980'000'000) return 15;
    auto now_ns = [] { return std::chrono::duration_cast<std::chrono::nanoseconds>(
        hp::Clock::now().time_since_epoch()).count(); };
    const auto before = now_ns();
    const auto stale = hp::source_frame<std::uint32_t>(7, 1, 0, false);
    hp::source_stamp = {0, {}, {}};
    const auto empty = hp::source_frame<std::uint64_t>(0, 1, 0, true);
    hp::source_stamp = {token, {}, 17ms};
    const auto rejected = hp::source_frame<std::uint64_t>(token, 1, 0, false);
    const auto after = now_ns();
    for (auto edge : {stale.host_time_ns, empty.host_time_ns, rejected.host_time_ns})
        if (edge < before || edge > after) return 11;
    if (stale.ready_ns != stale.host_time_ns || empty.ready_ns != empty.host_time_ns ||
        rejected.ready_ns != rejected.host_time_ns) return 14;
    if (stale.period_ns != 16'666'666 || empty.period_ns != 20'000'000 ||
        rejected.period_ns != 17'000'000) return 12;
    return 0;
}

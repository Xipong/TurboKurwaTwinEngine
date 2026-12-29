#include "ee/boot_image.hpp"
#include "ee/events.hpp"
#include "ps2/scripted_input.hpp"
#include "ps2/state_stream.hpp"

#include <array>
#include <string>

using namespace ps2;

static int test_events() {
    ee::HaltSignal halt;
    const auto &before = halt.reason();
    if (halt.pending() || !before.empty() || !halt.request("window") || !halt.pending()) return 7;
    if (halt.request("EE") || halt.reason() != "window" || !before.empty()) return 8;
    ee::Events queue;
    std::string calls;
    const auto clock = [] { return std::uint64_t{10}; };
    queue.schedule(1, 10, [&] {
        calls += 'a';
        queue.schedule(2, 10, [&] { calls += 'b'; });
    });
    queue.schedule(2, 10, [&] { calls += '!'; });
    queue.schedule(3, 10, [&] { calls += 'c'; });
    queue.schedule(5, 20, [] {});
    queue.schedule(4, 20, [] {});
    if (queue.run_due(clock) != 20 || calls != "acb" || queue.scheduled_at(1) != UINT64_MAX) return 1;
    auto restore = [&](int id, std::uint64_t tick) {
        return [&, id, tick] { calls += tick == 20 ? char('0' + id) : '!'; };
    };
    state::Writer writer;
    queue.state(writer, restore);
    queue.clear();
    state::Reader reader(writer.out.data(), writer.out.size());
    queue.state(reader, restore);
    reader.require_end();
    if (queue.scheduled_at(4) != 20 || queue.run_due([] { return 20u; }) != UINT64_MAX || calls != "acb54") return 2;
    if (ee::slice_cycles(11,10) != 1 || ee::slice_cycles(10,10) != 1 ||
        ee::slice_cycles(10,25) != 15 || ee::slice_cycles(0,UINT64_MAX-1) != ee::kMaxSlice ||
        ee::slice_cycles(10,UINT64_MAX) != ee::kMaxSlice) return 3;
    return 0;
}

static int test_final_picture() {
    // At the last VBlank the worker can still be about to execute VIF1, or
    // have popped it but not flushed its output. Drive both orders without
    // depending on the scheduler or on a native screenshot being requested.
    for (bool replay : {false, true}) for (bool popped : {false, true}) {
        ee::HaltSignal halt;
        std::string visible;
        struct Worker {
            ee::HaltSignal &halt;
            std::string &visible;
            bool popped;
            void publish_tail() const {
                std::string batch = popped ? "kick" : "";
                if (!popped && !halt.pending()) batch += "kick";
                visible += batch + "present";
            }
        } worker{halt, visible, popped};
        const auto stop = [&](const char *why) {
            if (visible != "kickpresent") visible += "early halt";
            halt.request(why);
        };
        ee::finish_frame(8, 9, false, worker, stop);
        if (!visible.empty() || halt.pending()) return 13;
        ee::finish_frame(9, replay ? 0 : 9, replay, worker, stop);
        if (visible != "kickpresent" || !halt.pending() ||
            halt.reason() != (replay ? "the replay is over" : "frame limit reached")) return 14;
    }
    struct Inline {} direct;
    ee::HaltSignal halt;
    ee::finish_frame(9, 9, true, direct, [&](const char *why) { halt.request(why); });
    return halt.reason() == "the replay is over" ? 0 : 15;
}

static int test_image() {
    std::array<std::uint8_t,160> elf{};
    std::array<std::uint8_t,64> ram{};
    std::array<std::uint8_t,16384> scratch{};
    std::memcpy(elf.data(), "\177ELF", 4);
    auto word = [&](std::size_t offset, std::uint32_t value) { std::memcpy(elf.data()+offset,&value,4); };
    word(24,16);
    word(28,52);
    elf[42]=32;
    elf[44]=3;
    auto segment = [&](int i, std::uint32_t at, std::uint32_t filesz, std::uint32_t memsz) {
        const auto header = 52 + i * 32;
        word(header,1);
        word(header+4,148);
        word(header+8,at);
        word(header+16,filesz);
        word(header+20,memsz);
    };
    elf[148]=0x42;
    segment(0,0x80000010,1,1);
    segment(1,16,0,8);
    segment(2,0x70003fff,1,2);
    std::uint32_t entry=7;
    bool prepared=false;
    ram.fill(0x55);
    auto load = [&] {
        return ee::load_image(elf,entry,0x70000000,scratch,
            [&](auto segments) { prepared=segments.size()==3; },
            [&](auto at,auto bytes) { std::memset(ram.data()+at,0,bytes); },
            [&](auto at,auto data,auto bytes) { std::memcpy(ram.data()+at,data,bytes); });
    };
    if (load() || prepared || entry!=7 || ram[16]!=0x55 || scratch.back()) return 4;
    segment(2,0x70003fff,1,1);
    // A zero stride must not replay header zero as all three segments.
    elf[42]=0;
    if (load() || prepared || entry!=7 || ram[16]!=0x55) return 5;
    elf[42]=32;
    if (!load() || !prepared || entry!=16 || ram[16]!=0x42 || ram[17] || ram[23] ||
        ram[24]!=0x55 || scratch.back()!=0x42) return 6;
    return 0;
}

static int test_scripted_input() {
    Press press{};
    if (!parse_press("12:start+cross+lup:4", press) || press.frame != 12 || press.frames != 4 ||
        press.buttons != ((1u << 3) | (1u << 14)) || press.stick != 1) return 9;
    for (auto spec : {"-1:up", "4:up+", "4:up:0", "4:up:5junk", "18446744073709551615:up"})
        if (parse_press(spec, press) || press.frame != 12 || press.frames != 4) return 10;
    AxisPress axis{};
    if (!parse_axis("2:lx:0xff", axis) || axis.frame != 2 || axis.frames != 6 ||
        axis.axis != 2 || axis.value != 255) return 11;
    for (auto spec : {"2:lx:256", "2:ly:", "2:rx:0x100", "2:x:22", "2:rx:128:4294967296"})
        if (parse_axis(spec, axis) || axis.value != 255 || axis.axis != 2) return 12;
    return 0;
}

int main() {
    if (const auto result=test_final_picture()) return result;
    if (const auto result=test_scripted_input()) return result;
    if (const auto result=test_events()) return result;
    return test_image();
}

#include "ee/boot_image.hpp"
#include "ee/events.hpp"
#include "ee/graphics_registers.hpp"
#include "ps2/scripted_input.hpp"
#include "ps2/state_stream.hpp"

#include <array>
#include <string>

using namespace ps2;

namespace ps2 {
static ee::Events devices;
static std::uint64_t cycle;
static unsigned gs_interrupts;
std::uint64_t now() { return cycle; }
void schedule(int id, std::uint64_t at, std::function<void()> action) { devices.schedule(id, at, std::move(action)); }
void cancel_event(int id) { devices.cancel(id); }
std::uint64_t scheduled_at(int id) { return devices.scheduled_at(id); }
void hw::intc_raise(unsigned cause) { if (cause == 0) ++gs_interrupts; }
}

static int test_graphics() {
    gs::GifControl gif;
    gif.path3_masked = true;
    gif.write(0x10, 1);
    if (gif.read(0x20) != 3 || gif.read(0x20, 2) != 0x02000003 || gif.read(0x20, 17) != 0x10000003) return 14;
    gs::PacketRegisters regs;
    regs.vblank();
    if (gs_interrupts || regs.read(0x1000) != 0x551b6008) return 15;
    regs.write(0x1010, 0x7500);
    if (gs_interrupts != 1) return 16;
    regs.signal(0x60, 0xff000000abull);
    regs.signal(0x62, 0xff000000cdull);
    if (regs.read(0x1080) != 0xcd000000abull || !(regs.read(0x1000) & 1u)) return 17;
    regs.signal(0x61, 0);
    regs.signal(0x61, 0);
    if (!gif.write(0, 1) || gif.read(0x20) || regs.read(0x1000) != 0x551b6009 ||
        regs.read(0x1010) != 0x7500 || devices.next() != 1000) return 18;
    const auto run = [](unsigned at) { cycle = at; devices.run_due(ps2::now); };
    run(999);
    if (regs.read(0x1000) & 2u) return 19;
    run(1000);
    run(2000);
    if (gs_interrupts != 2 || !(regs.read(0x1000) & 2u)) return 20;
    regs.write(0x1000, 2);
    if (gs_interrupts != 3 || !(regs.read(0x1000) & 2u)) return 21;
    regs.write(0x1000, 2);
    if (regs.read(0x1000) != 0x551b6009) return 22;

    // Reset while one FINISH is latched, one pending and two still timed.
    for (int i = 0; i < 4; ++i) regs.signal(0x61, 0);
    run(3000);
    run(4000);
    bool neighbor = false;
    devices.schedule(hw::kEventTimer0, 5000, [&] { neighbor = true; });
    if (!regs.write(0x1000, 0x202) || scheduled_at(hw::kEventGsFinish) != UINT64_MAX) return 23;
    run(5000);
    if (!neighbor || gs_interrupts != 4 || regs.read(0x1000) != 0x551b6000 || regs.read(0x1010) != 0x7500) return 24;
    regs.signal(0x61, 0);
    run(6000);
    regs.write(0x1000, 2);
    if (gs_interrupts != 5 || devices.next() != UINT64_MAX || regs.read(0x1000) != 0x551b6000) return 25;
    regs.signal(0x61, 0);
    regs.reset();
    if (devices.next() != UINT64_MAX || regs.read(0x1000) != 0x551b4000 || regs.read(0x1010) != 0x7f00) return 26;
    return 0;
}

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
    // A parked thread retains its slot. It must not cross a device deadline
    // or spend the minimum dispatch cycle when the device is already due.
    queue.schedule(6, 25, [&] { calls += 'p'; });
    if (ee::parked_until(10, queue.next(), 8) != 18 ||
        ee::parked_until(18, queue.next(), 9) != 25 ||
        ee::parked_until(25, queue.next(), 9) != 25 ||
        ee::parked_until(26, queue.next(), 9) != 26 || calls != "acb54") return 27;
    queue.run_due([] { return 25u; });
    if (calls != "acb54p" || ee::parked_until(25, queue.next(), 5) != 30) return 28;
    for (int budget : {-1, 0, 100000})
        if (ee::parked_until(25, queue.next(), budget) != 25 + ee::kMaxSlice ||
            ee::parked_until(25, 30, budget) != 30) return 29;
    return 0;
}


// Independent insertion-order model. Check the chronological legacy wire, not
// merely a round-trip between two copies of the new queue.
static int test_event_window() {
    struct Entry { int id; std::uint64_t at; };
    std::vector<Entry> live;
    std::vector<int> actual, expected;
    ee::Events q;
    auto action = [&](int id, std::uint64_t) { return [&, id] { actual.push_back(id); }; };
    auto cancel = [&](int id) { std::erase_if(live, [=](auto e) { return e.id == id; }); };
    auto post = [&](int id, std::uint64_t at) {
        cancel(id);
        live.push_back({id,at});
        q.schedule(id,at,action(id,at));
    };
    auto run = [&](std::uint64_t at) {
        for (;;) {
            auto it = std::min_element(live.begin(),live.end(),[](auto a,auto b){return a.at < b.at;});
            if (it == live.end() || it->at > at) break;
            expected.push_back(it->id);
            live.erase(it);
        }
        q.run_due([=]{return at;});
        return actual == expected;
    };
    std::uint32_t x = 7321;
    auto rand = [&] { x = x*1664525u+1013904223u; return x>>8; };
    for (unsigned step=0; step<4096; ++step) {
        const int id = int(rand()%73)-1;
        switch(rand()%8) {
        case 0: case 1: cancel(id); q.cancel(id); break;
        case 2: if(!run(rand()%8)) return 41; break;
        default: post(id,rand()%17); break;
        }
        const auto it=std::find_if(live.begin(),live.end(),[=](auto e){return e.id==id;});
        if(q.scheduled_at(id)!=(it==live.end()?UINT64_MAX:it->at)) return 42;
        if(step%113==0) {
            state::Writer wire, saved;
            auto entries=live;
            std::stable_sort(entries.begin(),entries.end(),[](auto a,auto b){return a.at<b.at;});
            wire.vec(entries,[&](Entry &e){wire.fields(e.id,e.at);});
            q.state(saved,action);
            if(wire.out!=saved.out) return 43;
            state::Reader reader(wire.out.data(),wire.out.size());
            q.state(reader,action);
            reader.require_end();
        }
    }
    if (!run(UINT64_MAX)) return 44;
    // The old reader accepted duplicate IDs and sorted noncanonical wires by
    // tick. Replacement must still remove *all* old copies and join the tie.
    state::Writer wire;
    std::vector<Entry> duplicates{{7,5},{8,2},{7,1},{9,4}};
    wire.vec(duplicates,[&](Entry &e){wire.fields(e.id,e.at);});
    state::Reader reader(wire.out.data(),wire.out.size());
    q.state(reader,action);
    live=duplicates;
    post(7,4);
    return run(UINT64_MAX) ? 0 : 45;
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
        return ee::load_image(elf,entry,scratch,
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

static int test_native_image() {
    std::array<std::uint8_t, 24> heap{};
    std::array<std::uint8_t, 4> local{};
    const std::uint8_t code[]{42, 43}, data[]{7, 8, 9};
    // Independent host allocations, no ELF and no console address space.
    ee::Region regions[]{{6, code, 3, false}, {4, {}, 7, false}, {2, data, 3, true}};
    std::uint32_t entry=98;
    int prepares=0;
    auto apply=[&] {
        return ee::install_regions({6,regions},entry,heap.size(),local,
            [&](auto) { ++prepares; },
            [&](auto at,auto bytes) { std::memset(heap.data()+at,0,bytes); },
            [&](auto at,auto src,auto bytes) { std::memcpy(heap.data()+at,src,bytes); });
    };
    heap.fill(99);
    if (apply() || prepares || entry!=98 || heap[6]!=99 || local[2]) return 20;
    regions[2].at=1;
    regions[1].at=0xfffffffeu;
    if (apply() || prepares || heap[6]!=99 || entry!=98) return 21;
    regions[1].at=4;
    if (!apply() || prepares!=1 || entry!=6 || heap[3]!=99 || heap[4] || heap[6]!=42 ||
        heap[7]!=43 || heap[8] || heap[10] || heap[11]!=99 || local[0] || local[3]!=9) return 22;
    heap[7]=3;
    return apply() && prepares==2 && heap[7]==43 ? 0 : 23;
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
    if (const auto result=test_graphics()) return result;
    if (const auto result=test_final_picture()) return result;
    if (const auto result=test_scripted_input()) return result;
    if (const auto result=test_events()) return result;
    if (const auto result=test_event_window()) return result;
    if (const auto result=test_native_image()) return result;
    return test_image();
}

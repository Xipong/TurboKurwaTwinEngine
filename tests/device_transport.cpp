#include "ee/gif_transport.hpp"
#include "ee/packet_device.hpp"
#include "ps2/state_stream.hpp"
#include "render/device_transport.hpp"
#include <cstdio>
#include <cstdlib>
#include <source_location>
#include <memory>
#include <thread>

namespace {
void check(bool ok, std::source_location at = std::source_location::current()) {
    if (!ok) {
        std::fprintf(stderr, "%s:%u: device transport check failed\n", at.file_name(), unsigned(at.line()));
        std::abort();
    }
}
}

namespace ps2 {
void hw::intc_raise(unsigned) { check(false); }
void cancel_event(int id) { check(id == hw::kEventGsFinish); }
}

namespace {
using namespace ps2;
using namespace ps2::packet_queue;
enum Command : std::uint32_t { packet = 1, reset_gif, idle_path, marker, present, sync_call };

void device_state() {
    gs::PacketDisplay display;
    unsigned changes = 0;
    auto pace = [&] { ++changes; };
    display.write(0, 2, pace);
    display.write(0x20, 3, pace);
    display.write(0x90, 5, pace);
    display.write(0x90, 5, pace);
    display.write(0xa0, (479ull << 44) | (639ull << 32) | (54u << 12), pace);
    const auto ntsc = display.snapshot(17, 2, false);
    const auto hd = display.snapshot(18, 0x50, false);
    display.vblank();
    display.write(0x1080, 0x4321, pace);
    state::Writer wire;
    display.checkpoint(wire);
    display.reset();
    check(changes == 1 && ntsc.frame == 17 && ntsc.field && ntsc.height == 444);
    check(hd.frame == 18 && hd.height == 480 && hd.width == 640 && hd.base == 160);
    check(!display.snapshot(19, 2, false).width);
    state::Reader restore(wire.out.data(), wire.out.size());
    display.checkpoint(restore);
    restore.require_end();
    check(display.snapshot(20, 2, false).height == ntsc.height && display.read(0x1080) == 0x4321);
    check(display.write(0x1000, 0x200, pace) && display.odd_field);

    packets::State state{};
    auto render = std::make_unique<packets::RenderState>(state);
    render->primitives = 23;
    render->publish();
    ++render->primitives;
    check(render->published() == 23);
    state.clut[4] = 81;
    state.count = 2;
    render->transfer.carried = 1;
    state::Writer saved;
    render->checkpoint(saved);
    render->reset(false);
    check(!state.count && !render->transfer.carried && state.clut[4] == 81 && render->primitives == 24);
    render->reset(true);
    check(!state.clut[4] && !render->published());
    state::Reader load(saved.out.data(), saved.out.size());
    render->checkpoint(load);
    load.require_end();
    check(state.count == 2 && state.clut[4] == 81 && render->transfer.carried == 1 && render->published() == 24);

    // Wire prefix: raw decoder followed by the FIFO continuation, not a
    // dump of the transport (which also contains references and atomics).
    saved.out[sizeof state + offsetof(gs::Transfer, carried)] = 3;
    state::Reader invalid(saved.out.data(), saved.out.size());
    try { render->checkpoint(invalid); check(false); }
    catch (const std::runtime_error &) {}
}

void budget() {
    Ring ring;
    ring.start(1024);
    std::uint8_t spill[256]{};
    spill[255] = 91;
    for (unsigned i = 1; i <= 7; ++i) ring.post(marker, i, 0, nullptr, 0);
    ring.post(present, 8, 0, spill, sizeof spill);
    ring.post(marker, 9, 0, nullptr, 0);
    unsigned next = 1;
    auto visit = [&](Header h, const std::uint8_t *data) {
        check(h.arg0 == next++);
        if (h.type != present) return false;
        check(data[255] == 91);
        return true;
    };
    check(drain(ring, -1, visit) == Rendered::busy && next == 8);
    check(drain(ring, -1, visit) == Rendered::presented && next == 9);
    check(drain(ring, -1, visit) == Rendered::idle && next == 10 && ring.empty());
}

struct Output {
    static constexpr auto transfer_command = packet, reset_command = reset_gif, idle_command = idle_path;
    static inline int signals{}, packed_words{}, flushes{};
    static void reset_q() {}
    static void write(unsigned, std::uint64_t) { check(false); }
    static void packed(const std::uint8_t *, unsigned count, std::uint64_t, unsigned, unsigned) { packed_words += count; }
    static void image(const std::uint8_t *, unsigned) { check(false); }
    static void flush_vif1() { ++flushes; }
    static void wait_vu() { check(vector_unit().empty()); }
    static void signal(unsigned reg, std::uint64_t value) {
        check(role() == Role::Emulation && reg == 0x61 && value == 37);
        ++signals;
    }
};

void gif_owners() {
    gif::Transport<Output> transport;
    // Queue two packets, save on the direct path, restore on a VU owner.
    const std::uint64_t words[] = {0x8000, 0, (1ull << 60) | 0x8001, 0xe, 37, 0x61};
    const auto *data = reinterpret_cast<const std::uint8_t *>(words);
    transport.set_path3_masked(true);
    transport.transfer(3, data, 3);
    state::Writer saved;
    transport.checkpoint(saved);
    transport.reset();
    render().start(4096);
    vector_unit().start(4096);
    state::Reader load(saved.out.data(), saved.out.size());
    transport.checkpoint(load);
    load.require_end();
    check(transport.read(0x20) == 0x03000002 && !Output::signals);
    role() = Role::Vu;
    transport.set_path3_masked(false);
    role() = Role::Emulation;
    transport.set_path3_masked(false);
    check(transport.read(0x20) == 0x02000000 && !Output::signals);
    role() = Role::Vu;
    transport.transfer(1, nullptr, 0); // continuation traffic releases the suffix
    role() = Role::Emulation;
    check(transport.read(0x20) == 0 && Output::signals == 1);
    check(transport.read(0x20) == 0 && Output::signals == 1);
    role() = Role::Render;
    auto decode = [&](Header h, const std::uint8_t *bytes) {
        check(h.type == packet && h.arg0 == 3);
        transport.render(h.arg0, bytes, h.arg1);
        return false;
    };
    check(drain(render(), 100, decode) == Rendered::idle);
    check(Output::packed_words == 1 && Output::signals == 1);
    role() = Role::Emulation;

    transport.vif1_idle();
    check(!Output::flushes && render().empty());
    role() = Role::Vu;
    auto idle = [&](Header h, const std::uint8_t *) {
        check(h.type == idle_path);
        transport.vif1_idle();
        return false;
    };
    check(drain(vector_unit(), 100, idle) == Rendered::idle && Output::flushes == 1);
    role() = Role::Emulation;

    // A truncated FIFO cannot be rounded down and reused as a packet.
    saved.out.pop_back();
    const std::uint32_t short_size = sizeof words - 1;
    std::memcpy(saved.out.data() + saved.out.size() - short_size - sizeof short_size, &short_size, sizeof short_size);
    state::Reader invalid(saved.out.data(), saved.out.size());
    try { transport.checkpoint(invalid); check(false); }
    catch (const std::runtime_error &) {}
}

void barriers(RenderBarrier &ordered) {
    int seen = 0;
    std::thread consumer([&] {
        role() = Role::Render;
        unsigned completed = 0;
        while (completed < 2) {
            drain(render(), 100, [&](Header h, const std::uint8_t *data) {
                if (h.type == marker) seen = h.arg0;
                else {
                    check(h.type == sync_call);
                    ordered.serve(data);
                    ++completed;
                }
                return false;
            });
            if (completed != 2) render().wait_for_work(10);
        }
    });
    std::thread vu([&] {
        role() = Role::Vu;
        Header h;
        const std::uint8_t *payload = nullptr;
        auto &in = vector_unit();
        while (!in.peek(h, payload)) in.wait_for_work(10);
        check(h.type == sync_call && &outbox() == &render());
        // This VU call must flush a held batch, without acknowledging the
        // EE call that is still in the VU input queue.
        outbox().hold();
        outbox().post(marker, 5, 0, nullptr, 0);
        check(render().empty());
        ordered([&] {
            check(seen == 5 && role() == Role::Render);
            ordered([&] { ++seen; }); // already on the consumer
        });
        outbox().post(h.type, h.arg0, h.arg1, payload, h.bytes);
        in.pop(h);
    });
    check(&outbox() == &vector_unit());
    try {
        ordered([&] {
            check(seen == 6 && role() == Role::Render);
            throw std::runtime_error("readback");
        });
        check(false);
    } catch (const std::runtime_error &error) { check(!std::strcmp(error.what(), "readback")); }
    vu.join();
    consumer.join();
    check(render().empty() && vector_unit().empty());
}
}

int main() {
    device_state();
    budget();
    RenderBarrier ordered(sync_call);
    bool inline_call = false;
    ordered([&] { inline_call = true; });
    check(inline_call);
    gif_owners();
    barriers(ordered);
}
#include "ps2/vif_unit.hpp"
#include "ps2/state_stream.hpp"

using namespace ps2::vif;

int main() {
    Unit u;
    std::size_t decoded = 0;
    auto run = [&](const std::uint32_t *p, std::size_t count) {
        return decode(u, 1, p, count, [](auto) {}, [&](auto cmd, auto payload, auto, auto) {
            const auto op = (cmd >> 24) & 127;
            control(u, op, cmd & 0xffff, payload);
            if (cmd >> 31) interrupt(u, op);
            ++decoded;
        });
    };
    auto transfer = [&](auto &words) {
        feed(u, words, std::size(words), [&](auto p, auto n, auto) { return run(p, n); });
    };
    // Finish a split STROW with the interrupt bit set. The remainder
    // must be queued exactly once and applied only after FBRST resumes.
    std::uint32_t first[] = {0xb0000000,1,2};
    std::uint32_t second[] = {3,4,0x87000011,0x03000020};
    transfer(first);
    if (decoded || u.code != first[0] || read_register(u,1,0,false) != 1) return 1;
    transfer(second);
    if (decoded != 1 || !u.stalled || u.row[3] != 4 || u.pending.size() != 2 || u.mark) return 2;
    write_register(u,1,0x10,8,[&] { process_pending(u,run); });
    if (decoded != 3 || u.stalled || u.mark != 0x11 || u.base != 0x20 || !u.pending.empty()) return 3;
    if ((u.stat & (kStatMrk | kStatInt)) != (kStatMrk | kStatInt)) return 4;
    write_register(u,1,0,0x800000,[] {});
    if (read_register(u,1,0,true) >> 24 != 16 || read_register(u,1,0,false) >> 24 != 0) return 5;
    std::uint32_t incomplete[] = {0x6c000000};
    transfer(incomplete);
    if (u.num != 256) return 6;
    write_register(u,1,0x10,1,[] {});
    if (u.tops != 0x20 || u.row[2] != 3 || u.num || !u.pending.empty()) return 7;
    u.stalled = true;
    u.pending.resize(17);
    if (!fifo_full(u,0) || fifo_full(u,1)) return 8;

    // A held MSCAL belongs to the stream being saved. A load must neither
    // lose that command nor inherit one from the replaced machine.
    for (bool held : {false, true}) {
        Unit source;
        source.vu_pending = held;
        source.vu_addr = 0x120;
        source.pending = {0x30000000u, 42};
        ps2::state::Writer saved;
        serialize_unit(saved, source);
        // An address is present only for a deferred launch. The worker's
        // idle register value cannot become part of a portable checkpoint.
        if (saved.out.size() != 22 * 4 + 3 + (held ? 4 : 0) + 4 + 2 * 4) return 10;
        Unit restored;
        restored.vu_pending = !held;
        restored.vu_addr = 0x80;
        ps2::state::Reader reader(saved.out.data(), saved.out.size());
        serialize_unit(reader, restored);
        reader.require_end();
        if (restored.vu_pending != held || restored.vu_addr != (held ? source.vu_addr : 0u)
            || restored.pending != source.pending) return 9;
    }
}

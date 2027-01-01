#include "ps2/vif_unit.hpp"
#include "ps2/state_stream.hpp"

using namespace ps2::vif;

static int test_commands() {
    for (auto op : {0x50u, 0x51u}) for (auto irq : {0u, 0x80000000u}) {
        for (auto imm : {0u, 1u, 65535u}) {
            Unit port;
            const auto header = irq | (op << 24) | 0xAB0000u | imm;
            const auto count = imm ? imm : 65536u;
            // Both the rejecting port and the GIF consumer must see the same
            // length, even when the first transfer ends at the command word.
            std::uint32_t inspected = 0, delivered = 0;
            auto run = [&](auto p, auto n, auto) {
                return decode(port, 1, p, n, [&](Command command) {
                    inspected = command.direct_qwc();
                }, [&](Command command, auto payload, auto words, auto) {
                    if (command.word == header && command.opcode() == op && !command.uses_vu() &&
                        words == count * 4u && payload[words - 1] == 42) delivered += command.direct_qwc();
                });
            };
            feed(port, &header, 1, run);
            if (inspected != count || delivered || port.pending.size() != 1) return 11;
            std::vector<std::uint32_t> payload(count * 4u);
            payload.back() = 42;
            feed(port, payload.data(), count * 4u - 1, run);
            if (delivered || port.pending.size() != count * 4u) return 12;
            feed(port, &payload.back(), 1, run);
            if (delivered != count || !port.pending.empty()) return 13;
        }
    }
    for (auto op : {0x14u, 0x15u, 0x17u, 0x4Au, 0x60u, 0x7Fu}) {
        Command command{(op << 24) | 0x80000001u};
        if (!command.uses_vu() || command.direct_qwc()) return 14;
    }
    for (auto op : {0x06u, 0x13u, 0x16u, 0x4Bu, 0x52u, 0x5Fu}) {
        Command command{op << 24};
        if (command.uses_vu() || command.direct_qwc()) return 15;
    }
    return 0;
}

// Exercise declared payload length, pending NUM, IRQ/resume, TOPS and VU
// memory as one stream. In 512 full packets each source half visits every
// RGB5A1 value once. Different neighboring inputs make swaps observable.
static int test_packed_colors() {
    for (unsigned unit : {0u, 1u}) {
        const unsigned wrap = unit ? 1024 : 256;
        Unit u;
        std::vector<std::uint32_t> mem(4 * wrap, 0x9aca34f1u), want = mem;
        auto run = [&](auto p, auto n) {
            return decode(u, unit, p, n, [](auto) {}, [&](Command c, auto d, auto, auto) {
                if (!control(u, c.opcode(), c.immediate(), d))
                    unpack(c.word, d, u, reinterpret_cast<std::uint8_t *>(mem.data()), wrap, u.tops);
                if (c.word >> 31) interrupt(u, c.opcode());
            });
        };
        auto feed_words = [&](auto p, unsigned n) {
            feed(u, p, n, [&](auto w, auto size, auto) { return run(w, size); });
        };
        unsigned seed = 0;
        for (unsigned batch = 0; batch < 516; ++batch) {
            const unsigned count = batch < 512 ? 256 : 1 + 2 * (batch - 512);
            const unsigned at = wrap - 1 - (batch & 1), tops = (batch & 2) ? 3 : 0;
            const bool masked = batch == 515; // keep Y and W; also skip one qword every two colors
            const unsigned cmd = 0xef000000u | (masked ? 1u << 28 : 0u) | ((count & 255) << 16) |
                                 ((batch & 1) << 14) | (tops ? 1u << 15 : 0u) | at;
            std::vector<std::uint32_t> stream{masked ? 0x01000203u : 0x01000000u,
                0x03000003u, 0x02000000u, 0x20000000u, 0xccccccccu,
                0x30000000u, 12, 34, 56, 78, cmd};
            const auto payload = static_cast<unsigned>(stream.size());
            for (unsigned i = 0; i < count; i += 2, ++seed)
                stream.push_back((seed & 65535) | (((seed * 40503u + 7) & 65535) << 16));
            for (unsigned i = 0; i < count; ++i) {
                const auto q = (at + tops + i + (masked ? i/2 : 0)) % wrap;
                const auto c = (stream[payload + i/2] >> ((i % 2)*16)) & 65535u;
                for (unsigned lane = 0; lane < 4; ++lane)
                    if (!masked || !(lane & 1)) want[4*q+lane] =
                        lane == 3 ? (c / 32768) * 128 : ((c >> (5*lane)) % 32) * 8;
            }
            stream.push_back(0x07000000u | (batch + 1));
            const auto cut = payload + count / 4;
            feed_words(stream.data(), cut);
            if (u.code != cmd || u.stalled || u.num != (count == 256 && !unit ? 0u : count)) return 20;
            feed_words(stream.data()+cut, static_cast<unsigned>(stream.size()-cut));
            if (!u.stalled || !(u.stat & kStatInt) || u.pending.size() != 1 || u.num || mem != want ||
                u.row[0] != 12 || u.row[1] != 34 || u.row[2] != 56 || u.row[3] != 78) return 21;
            write_register(u, unit, 0x10, 8, [&] { process_pending(u, run); });
            if (u.stalled || !u.pending.empty() || u.mark != batch+1) return 22;
        }
    }
    return 0;
}

int main() {
    if (const auto result = test_commands()) return result;
    if (const auto result = test_packed_colors()) return result;
    Unit u;
    std::size_t decoded = 0;
    auto run = [&](const std::uint32_t *p, std::size_t count) {
        return decode(u, 1, p, count, [](auto) {}, [&](auto cmd, auto payload, auto, auto) {
            control(u, cmd.opcode(), cmd.immediate(), payload);
            if (cmd.word >> 31) interrupt(u, cmd.opcode());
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

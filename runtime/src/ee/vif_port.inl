// Include once, after binding the graphics output and queue owner.
#include "vif.hpp"
#include "vu_micro.hpp"
#include "dmac.hpp"
#include "ee/hw.hpp"
#include "ee/vif_trace.hpp"
#include "ee/vu1.hpp"
#include "ps2/state.hpp"
#include "ps2/vif_unit.hpp"

#include <cstdlib>
#include <stdexcept>

namespace ps2::vif {
namespace {

Unit units[2];

// A transfer or register write runs entirely on one owner. The EE shadow
// tracks the same stream but never writes VU1 memory or runs its programs.
template<class Sink>
struct Port {
    static constexpr bool has_vu1 = vu::kUnitCount > 1;
    static inline Unit worker_unit;
    static inline VifTrace trace;
    static inline std::uint8_t scratch[sizeof g_vu1_mem];

    int unit;
    bool worker;
    bool shadow;
    Unit &u;
    int index;

    explicit Port(int id)
        : unit(id), worker(on_worker()), shadow(id == 1 && !worker && queued()),
          u(id == 1 && worker ? worker_unit : units[id]), index(id == 1 && worker ? 2 : id) {}

    static bool on_worker() {
        if constexpr (has_vu1) return Sink::worker();
        return false;
    }

    static Unit &active(int id) {
        return id == 1 && on_worker() ? worker_unit : units[id];
    }

    static bool queued() {
        if constexpr (has_vu1) return Sink::queued();
        return false;
    }

    static bool defer_enabled() {
        static const bool enabled = [] {
            const char *value = std::getenv("PS2_VIF_DEFER");
            return !value || value[0] != '0';
        }();
        return enabled;
    }

    void submit(std::uint32_t address) {
        if (shadow) return;
        vu::begin_vif1(address, u.top, u.itop);
        if (!Sink::submit(vu::regs(1), g_vu1_mem, address, u.top, u.itop))
            vu::run(1, address);
    }

    void flush() {
        if constexpr (has_vu1) {
            if (unit != 1 || !u.vu_pending) return;
            u.vu_pending = false;
            submit(u.vu_addr);
        }
    }

    // A dependent UNPACK may fill the other buffer before MSCAL runs.
    // Any other operation must observe the old buffer already consumed.
    bool keeps_pending(Command cmd) const {
        const auto op = cmd.opcode();
        if (op == 0x00 || op == 0x01) return true;
        if (!u.cycle.skipping()) return false;
        if (op == 0x05 || op == 0x20 || op == 0x30 || op == 0x31) return true;
        return cmd.kind() == Command::Kind::unpack && (cmd.immediate() & 0x8000u) && u.ofst;
    }

    void start(std::uint32_t op, std::uint32_t imm) {
        u.itop = u.itops;
        if (unit == 0) return vu::run(op == 0x17 ? vu::tpc() : imm * 8u);
        if constexpr (has_vu1) {
            const auto address = op == 0x17 ? (shadow ? 0u : vu::tpc(1)) : imm * 8u;
            u.top = u.tops;
            u.dbf = !u.dbf;
            u.tops = u.base + (u.dbf ? u.ofst : 0);
            u.vu_pending = u.ofst && defer_enabled();
            if (!shadow) trace.start(u.vu_pending);
            if (u.vu_pending) u.vu_addr = address;
            else submit(address);
        }
    }

    void upload(std::uint32_t cmd, const std::uint32_t *data) {
        if (shadow) return;
        if constexpr (has_vu1) {
            if (unit == 1) {
                const auto pages = vu::upload_program(g_vu1_code, sizeof g_vu1_code, cmd, data);
                if (pages) vu::code_changed(1, pages);
                return;
            }
        }
        const auto pages = vu::upload_program(g_vu0_code, sizeof g_vu0_code, cmd, data);
        if (pages) vu::code_changed_pages(pages);
    }

    void unpack_data(std::uint32_t cmd, const std::uint32_t *data) {
        if constexpr (has_vu1) {
            if (unit == 1) {
                // Only STMOD 2 and 3 write back to ROW in the EE shadow.
                if (shadow && u.mode < 2) u.num = 0;
                else unpack(cmd, data, u, shadow ? scratch : g_vu1_mem, sizeof g_vu1_mem / 16, u.tops);
                return;
            }
        }
        unpack(cmd, data, u, g_vu0_mem, sizeof g_vu0_mem / 16);
    }

    void execute(Command cmd, const std::uint32_t *data) {
        const auto op = cmd.opcode(), imm = cmd.immediate();
        if constexpr (has_vu1) {
            if (u.vu_pending && !keeps_pending(cmd)) flush();
            if (!worker) ++trace.commands[unit][op];
        }
        u.code = cmd.word;
        if (control(u, op, imm, data)) {
            if (op == 0x01 && !u.cycle.skipping()) flush();
        } else switch (cmd.kind()) {
        case Command::Kind::start: start(op, imm); break;
        case Command::Kind::upload: upload(cmd.word, data); break;
        case Command::Kind::unpack: unpack_data(cmd.word, data); break;
        case Command::Kind::direct:
            if constexpr (has_vu1)
                Sink::direct(reinterpret_cast<const std::uint8_t *>(data), cmd.direct_qwc(), shadow);
            break;
        case Command::Kind::other:
            if (op == 0x06) Sink::mask_path3(imm & 0x8000u);
            else if constexpr (has_vu1) note_unknown(index, trace.history[index], cmd.word);
            else if (!trace.history[index].unknown++)
                std::fprintf(stderr, "[vif%d] unknown command 0x%08X ignored (shown once)\n", unit, cmd.word);
        }
        if ((cmd.word & 0x80000000u) && !(u.err & 1u)) {
            flush();
            interrupt(u, op);
            if (!worker) hw::intc_raise(4u + static_cast<unsigned>(unit));
        }
    }

    std::size_t run(const std::uint32_t *words, std::size_t count, std::size_t remaining) {
        return decode(u, unit, words, count, [&](Command cmd) {
            if constexpr (!has_vu1) Sink::inspect(unit, cmd);
        }, [&](auto cmd, auto data, auto need, auto pos) {
            if constexpr (has_vu1) {
                auto &h = trace.history[index];
                h.last[h.head++ & 7u] = {cmd.word, need, h.received - remaining + pos};
            }
            execute(cmd, data);
        });
    }

    void transfer(const std::uint32_t *words, std::uint32_t count) {
        if constexpr (has_vu1) {
            if (shadow) Sink::post_words(words, count);
            trace.history[index].received += count;
        }
        feed(u, words, count, [&](auto p, auto n, auto remaining) { return run(p, n, remaining); });
    }

    void write(std::uint32_t reg, std::uint32_t value) {
        if constexpr (has_vu1) {
            if (shadow) Sink::post_write(reg, value);
        }
        write_register(u, unit, reg, value, [&] {
            process_pending(u, [&](auto p, auto n) { return run(p, n, n); });
            if (!worker && !fifo_full(u, unit)) dmac::resume(unit);
        });
    }
};

using Device = Port<Output>;

} // namespace

void reset() {
    for (auto &u : units) u = Unit{};
    for (auto &h : Device::trace.history) h = History{};
}

void reset_vu_side() {
    Device::worker_unit = Unit{};
    Device::trace.history[2] = History{};
}

void stats() {
    if constexpr (Device::has_vu1) Device::trace.report(vu::interpreted_calls());
}

void describe_vu1() {
    const Device port(1);
    Device::trace.describe(port.u, port.index);
}

std::uint32_t itop(int unit) { return units[unit].itop; }

// TTE can contribute only two words to a command spanning DMA tags.
void transfer_words(int unit, const std::uint32_t *words, std::uint32_t count) {
    Device(unit).transfer(words, count);
}

void transfer(int unit, const std::uint8_t *data, std::uint32_t qwc) {
    transfer_words(unit, reinterpret_cast<const std::uint32_t *>(data), qwc * 4);
}

bool stalled(int unit) { return fifo_full(Device::active(unit), unit); }

std::uint32_t read(int unit, std::uint32_t reg) {
    return read_register(Device::active(unit), unit, reg, Device::has_vu1);
}

void write(int unit, std::uint32_t reg, std::uint32_t value) { Device(unit).write(reg, value); }

void flush(int unit) { Device(unit).flush(); }

void state(ps2::state::Stream &s) {
    s.tag("vif");
    // After the queue fence the EE owns the register image, but only the
    // worker resolves MSCNT's TPC and observes an idle GIF releasing a start.
    // Taking a checkpoint must not itself issue the deferred program.
    if (s.saving() && Device::queued()) {
        units[1].vu_pending = Device::worker_unit.vu_pending;
        units[1].vu_addr = Device::worker_unit.vu_addr;
    }
    for (auto &u : units) serialize_unit(s, u);
    if (s.loading()) {
        if (units[0].vu_pending || (!Device::has_vu1 && units[1].vu_pending))
            throw std::runtime_error("invalid deferred VIF start");
        if constexpr (Device::has_vu1) {
            Device::worker_unit = units[1];
            auto &history = Device::trace.history;
            history[0].resume(units[0]);
            history[1].resume(units[1]);
            history[2].resume(Device::worker_unit);
        }
    }
}

} // namespace ps2::vif

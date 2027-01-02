#pragma once
#include "ee/graphics_registers.hpp"
#include "ps2/gif_stream.hpp"
#include "render/packet_lanes.hpp"
#include <algorithm>
#include <stdexcept>

namespace ps2::gif {

// The EE owns control and the signal shadow. Only the VU (or the EE in
// its absence) owns PATH3 storage; only the renderer advances the decoder.
// Output binds the queue command IDs, VIF fence and destination registers.
template<class Output>
class Transport {
    static constexpr int end_packet = 0x100;
    Path paths_[4]{}, scan_[4]{};
    gs::GifControl control_{};
    Path3 held_;
    Signals signals_;

    static bool worker() { return packet_queue::role() == packet_queue::Role::Vu; }
    static bool owns_fifo() { return !packet_queue::vu_active() || worker(); }

    // Only the released prefix can raise signals, even across a one-EOP
    // unmask. Do not touch the worker's vector before its memory fence.
    std::size_t observe_path3() {
        if (!signals_.tracking()) return 0;
        Output::wait_vu();
        const auto count = held_.held();
        signals_.observe(count, Output::signal);
        return count;
    }

    void send(int path, const std::uint8_t *data, std::uint32_t count) {
        if (!count) return;
        if (!packet_queue::active()) return render(path, data, count);
        if (!worker()) {
            const bool defer = path == 3 && !owns_fifo() && (control_.path3_masked || signals_.pending());
            signals_.scan(scan_[path], data, count, defer, Output::signal);
        }
        packet_queue::outbox().post(Output::transfer_command, static_cast<std::uint32_t>(path), count, data, count * 16);
    }

    auto sink() {
        return [this](int path, const std::uint8_t *data, std::uint32_t count) { send(path, data, count); };
    }

public:
    void drop_held() { held_ = {}; }
    void render_reset() { for (auto &path : paths_) path = {}; }

    void reset() {
        control_ = {};
        signals_.reset();
        if (owns_fifo()) drop_held();
        if (!packet_queue::active()) return render_reset();
        for (auto &path : scan_) path = {};
        packet_queue::outbox().post(Output::reset_command, 0, 0, nullptr, 0);
    }

    void render(int path, const std::uint8_t *data, std::uint32_t count) {
        if (path & end_packet) [[unlikely]] {
            paths_[path & 3] = {};
            return;
        }
        paths_[path].decode(data, count, Output{});
    }

    void end_runaway_kick() {
        if (!packet_queue::active()) {
            paths_[1] = {};
            return;
        }
        if (!worker()) scan_[1] = {};
        packet_queue::outbox().post(Output::transfer_command, 1 | end_packet, 0, nullptr, 0);
    }

    void transfer(int path, const std::uint8_t *data, std::uint32_t count) {
        if (path & end_packet) [[unlikely]] return end_runaway_kick();
        if (owns_fifo()) {
            // Even a zero-length kick can resume a flowing PATH3 suffix.
            held_.transfer(path, data, count, sink());
            return;
        }
        if (path == 3) signals_.submit(count);
        send(path, data, count);
        if (signals_.pending()) observe_path3();
    }

    void scan_signals(int path, const std::uint8_t *data, std::uint32_t count) {
        if (signals_.pending()) observe_path3();
        signals_.scan(scan_[path], data, count, false, Output::signal);
    }

    std::uint32_t read(std::uint32_t address) {
        if (!gs::GifControl::is_stat(address)) return 0;
        return control_.read(address, owns_fifo() ? held_.held() : observe_path3());
    }
    void write(std::uint32_t address, std::uint32_t value) {
        if (control_.write(address, value)) reset();
    }

    void vif1_idle() {
        if (!owns_fifo()) {
            packet_queue::vector_unit().post(Output::idle_command, 0, 0, nullptr, 0);
            if (signals_.pending()) observe_path3();
            return;
        }
        Output::flush_vif1();
        held_.idle(sink());
    }

    void set_path3_masked(bool masked) {
        if (!worker()) control_.path3_masked = masked;
        if (owns_fifo()) held_.mask(masked, sink());
        else if (signals_.pending()) observe_path3();
    }

    // Called with both queues drained. Keep the original cursor arrays and
    // control word on the wire; FQC is derived, not additional saved state.
    template<class Stream>
    void checkpoint(Stream &s) {
        auto flags = control_.read(0x20);
        if (s.saving() && !packet_queue::active()) std::copy_n(paths_, 4, scan_);
        s.fields(paths_, flags, scan_, held_.masked, held_.mid_packet, held_.flowing, held_.left, held_.eop);
        s.vec(held_.data);
        if (!s.loading()) return;
        if (held_.data.size() % 16) throw std::runtime_error("invalid PATH3 FIFO length");
        for (unsigned i = 1; i <= 3; ++i)
            if (!scan_[i].valid() || !paths_[i].valid()) throw std::runtime_error("invalid packet cursor");
        control_ = {bool(flags & 1u), bool(flags & 2u)};
        // Recreate positions from the drained cursor, never resubmit traffic.
        signals_.reset();
        scan_[3] = paths_[3];
        if (!owns_fifo() && !held_.data.empty()) {
            const auto count = static_cast<std::uint32_t>(held_.held());
            signals_.submit(count);
            signals_.scan(scan_[3], held_.data.data(), count, true, Output::signal);
        }
    }
};

} // namespace ps2::gif

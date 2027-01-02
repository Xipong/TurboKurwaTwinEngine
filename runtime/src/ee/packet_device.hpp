#pragma once
#include "ee/graphics_registers.hpp"
#include "ps2/gs_local_memory.hpp"
#include "ps2/gs_packet.hpp"
#include "ps2/gs_picture.hpp"
#include <algorithm>
#include <atomic>
#include <cstring>
#include <stdexcept>

namespace ps2::gs {

class PacketDisplay : public PacketRegisters {
    std::uint64_t pmode_{}, smode2_{}, dispfb_[2]{}, display_[2]{};

    // TV timing crops the active vertical range after DY; progressive
    // modes use the whole rectangle. FFMD affects sampling, not height.
    std::uint32_t shown_lines(std::uint32_t dh, std::uint32_t dy, std::uint32_t mode, bool pal) const {
        if (mode != 0u && mode != 2u && mode != 3u) return dh;
        const std::uint32_t scale = (smode2_ & 1u) ? 2u : 1u;
        const auto lines = (pal ? 288u : 240u) * scale;
        const auto top = (pal ? 36u : 25u) * scale, span = (pal ? 256u : 224u) * scale;
        const auto below = dy > top ? std::min(dy - top, span) : 0u;
        return std::min({dh, lines, below ? span - below : lines});
    }

public:
    void reset() {
        pmode_ = smode2_ = dispfb_[0] = dispfb_[1] = display_[0] = display_[1] = 0;
        PacketRegisters::reset();
    }

    bool write(std::uint32_t address, std::uint64_t value, auto pace_picture) {
        switch (address & 0x1ff0u) {
        case 0x0000: pmode_ = value; break;
        case 0x0020: smode2_ = value; break;
        case 0x0070: case 0x0090: {
            auto &fb = dispfb_[(address & 0x1ff0u) == 0x0090];
            if (value != fb) pace_picture();
            fb = value;
            break;
        }
        case 0x0080: display_[0] = value; break;
        case 0x00a0: display_[1] = value; break;
        default: return PacketRegisters::write(address, value);
        }
        return false;
    }

    template<class Frame>
    Picture<Frame> snapshot(Frame frame, std::uint32_t mode, bool pal) const {
        Picture<Frame> r{};
        r.frame = frame;
        if (!(pmode_ & 3u)) return r;
        const auto circuit = (pmode_ >> 1) & 1u;
        const auto fb = dispfb_[circuit], disp = display_[circuit];
        const unsigned magh = ((disp >> 23) & 15u) + 1;
        const unsigned magv = ((disp >> 27) & 3u) + 1;
        const unsigned width = (((disp >> 32) & 0xfffu) + 1) / magh;
        unsigned lines = ((disp >> 44) & 0x7ffu) + 1;
        if ((smode2_ & 3u) == 1 && lines / magv > 576) lines /= 2;
        const unsigned height = shown_lines(lines, (disp >> 12) & 0x7ffu, mode, pal) / magv;
        if (!width || !height || width > 2048 || height > 2048) return r;
        r.base = (fb & 0x1ffu) * 32;
        r.stride = (fb >> 9) & 0x3fu;
        r.format = (fb >> 15) & 0x1fu;
        r.x = (fb >> 32) & 0x7ffu;
        r.y = (fb >> 43) & 0x7ffu;
        r.width = width;
        r.height = height;
        r.field = (smode2_ & 3u) == 3;
        return r;
    }

    void checkpoint(auto &s) {
        s.fields(pmode_, smode2_, dispfb_, display_, status, interrupt_mask, busdir, siglblid,
                 finish_pending, finish_queued, odd_field);
    }
};

} // namespace ps2::gs

namespace ps2::packets {

// The render owner advances the decoder and FIFO. Other threads may read
// the published counter, never a partial frame or the live transfer cursor.
class RenderState {
    State &state_;
    std::atomic<std::uint64_t> published_{};
    std::uint32_t cbp_[2] = {~0u, ~0u};
public:
    gs::LocalMemory memory;
    gs::Transfer transfer;
    std::uint64_t primitives{};

    explicit RenderState(State &state) : state_(state) {}
    void publish() { published_.store(primitives, std::memory_order_relaxed); }
    std::uint64_t published() const { return published_.load(std::memory_order_relaxed); }
    void load_clut(std::uint64_t tex0) {
        memory.load_clut(tex0, static_cast<std::uint32_t>(state_.texclut), state_.clut, cbp_);
    }
    void reset(bool full) {
        State clean{};
        // CSR.RESET drops the vertex window but preserves texture memory.
        if (full) {
            memory.clear();
            primitives = 0;
            publish();
        } else std::memcpy(clean.clut, state_.clut, sizeof clean.clut);
        state_ = clean;
        cbp_[0] = cbp_[1] = ~0u;
        transfer = {};
    }
    void checkpoint(auto &s) {
        s.fields(state_, transfer, cbp_, primitives);
        memory.checkpoint(s);
        if (s.loading()) {
            if (unsigned(state_.count) > 2 || transfer.carried > 2)
                throw std::runtime_error("invalid packet continuation");
            publish();
        }
    }
};

} // namespace ps2::packets

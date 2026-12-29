#pragma once

#include "ps2/state_stream.hpp"
#include <array>
#include <cstdint>
#include <deque>
#include <stdexcept>
#include <string>
#include <vector>

namespace ps2::iop::sio2 {

constexpr std::uint8_t kDigital = 0x41, kAnalog = 0x73, kPressure = 0x79, kConfig = 0xF3;

struct Pad {
    std::uint8_t mode = kDigital;
    bool config = false;
    bool locked = false;
    std::uint8_t poll_mask[3] = {0xFF, 0xFF, 0x03};
    std::uint8_t motors[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
};

struct Dma {
    bool armed = false;
    std::uint32_t madr = 0, block_bytes = 0, blocks = 0;
};

// Hardware order: 16 SEND3 descriptors, then one CTRL1/CTRL2 pair per port.
inline constexpr unsigned kDescriptors=16;
struct Transport {
    std::array<std::uint32_t,kDescriptors+8> config{};
    std::uint32_t index{},stat{};
    std::vector<std::uint8_t> in;
    std::deque<std::uint8_t> out;
    Pad pads[2];
    Dma dma[2];

    void state(ps2::state::Stream &s) {
        s.fields(config, index, stat);
        s.vec(in);
        s.deque(out);
        for (auto &p : pads)
            s.fields(p.mode, p.config, p.locked, p.poll_mask, p.motors);
        for (auto &d : dma) {
            s.fields(d.armed, d.madr, d.block_bytes, d.blocks);
            // BCR supplies a 16-bit word count and a 16-bit block count.
            if (d.block_bytes % 4 || d.block_bytes > 4 * 0xffffu || d.blocks > 0xffffu)
                throw std::runtime_error("invalid SIO2 DMA length");
        }
    }
};

} // namespace ps2::iop::sio2

#pragma once
#include "gif_tag.hpp"
#include <algorithm>
#include <cstddef>
#include <vector>

namespace ps2::gif {

// A message can split any tag. Both owners advance the same descriptor
// cursor, but only the EE scanner schedules SIGNAL/FINISH/LABEL events.
struct Path {
    std::uint64_t regs = 0;
    std::uint32_t remaining = 0, nreg = 0, reg = 0, mode = 0;

    bool valid() const noexcept {
        return !remaining || (nreg && nreg <= 16 && reg < nreg && mode <= 3);
    }

    template<class Begin, class Run>
    void consume(const std::uint8_t *data, std::uint32_t qwc, Begin begin, Run run) {
        while (qwc) {
            if (!remaining) {
                const auto tag = Tag::read(data);
                std::memcpy(&regs, data + 8, 8);
                mode = tag.mode();
                nreg = tag.nreg();
                remaining = tag.values();
                reg = 0;
                begin(tag);
                data += 16;
                --qwc;
                continue;
            }
            // REGLIST packs two descriptors per qword with a pad at tag end.
            const unsigned lanes = mode == 1 ? 2 : 1;
            const auto used = std::min(remaining, std::min(qwc, remaining) * lanes);
            const auto words = (used + lanes - 1) / lanes;
            run(data, used, qwc);
            reg = (reg + used) % nreg;
            remaining -= used;
            data += words * 16;
            qwc -= words;
        }
    }

    template<class Output>
    void decode(const std::uint8_t *bytes, std::uint32_t count, Output output) {
        consume(bytes, count, [&](Tag tag) {
            output.reset_q();
            if (!mode && tag.pre()) output.write(0, tag.prim());
        }, [&](const std::uint8_t *data, unsigned used, unsigned) {
            if (!mode) output.packed(data, used, regs, nreg, reg);
            else if (mode == 1) {
                for (auto i = 0u; i < used; ++i) {
                    std::uint64_t value;
                    std::memcpy(&value, data + 8 * i, 8);
                    output.write(descriptor(regs, (reg + i) % nreg), value);
                }
            } else output.image(data, used);
        });
    }
};

// Shadow scanner. Only PACKED A+D can address EE-visible signals. During a
// masked transfer keep positions, not a second copy of the worker's FIFO.
class Signals {
    struct Signal {
        std::uint64_t position, value;
        std::uint8_t reg;
    };
    std::vector<Signal> pending_;
    std::uint64_t submitted_{};
public:
    void reset() { pending_.clear(); submitted_ = 0; }
    bool pending() const noexcept { return !pending_.empty(); }
    bool tracking() const noexcept { return submitted_ != 0; }
    void submit(std::uint32_t qwc) { submitted_ += qwc; }

    template<class Emit>
    void observe(std::size_t held, Emit emit) {
        const auto released = submitted_ - held;
        auto first = pending_.begin();
        while (first != pending_.end() && first->position < released) {
            emit(first->reg, first->value);
            ++first;
        }
        pending_.erase(pending_.begin(), first);
        if (!held) submitted_ = 0;
    }

    template<class Emit>
    void scan(Path &path, const std::uint8_t *bytes, std::uint32_t count, bool defer, Emit emit) {
        path.consume(bytes, count, [](Tag) {}, [&](const std::uint8_t *data, unsigned used, unsigned qwc) {
            if (path.mode) return;
            unsigned mask = 0;
            for (auto r = 0u; r < path.nreg; ++r)
                if (descriptor(path.regs, r) == 14) mask |= 1u << r;
            if (!mask) return;
            auto r = path.reg;
            for (auto i = 0u; i < used; ++i) {
                const auto *q = data + 16 * i;
                if (((mask >> r) & 1u) && q[8] >= 0x60 && q[8] <= 0x62) {
                    std::uint64_t value;
                    std::memcpy(&value, q, 8);
                    if (defer) pending_.push_back({submitted_ - qwc + i, value, q[8]});
                    else emit(q[8], value);
                }
                if (++r == path.nreg) r = 0;
            }
        });
    }
};

// MSKPATH3 cannot interrupt a packet before EOP. A brief unmask starts
// just one packet; the remaining suffix waits for traffic or VIF1 idle.
struct Path3 {
    bool masked = false, mid_packet = false, flowing = false;
    std::uint64_t left = 0;
    bool eop = false;
    std::vector<std::uint8_t> data;

    std::size_t held() const noexcept { return data.size() / 16; }

    template<class Output>
    void transfer(int path, const std::uint8_t *bytes, std::uint32_t qwc, Output out) {
        if (flowing && !masked) idle(out);
        if (path != 3) {
            out(path, bytes, qwc);
            return;
        }
        if (data.empty() && (!masked || mid_packet)) {
            std::uint32_t done = 0;
            while (done < qwc && (!masked || mid_packet))
                done += packet_length(bytes + static_cast<std::size_t>(done) * 16, qwc - done);
            out(3, bytes, done);
            bytes += static_cast<std::size_t>(done) * 16;
            qwc -= done;
        }
        if (qwc) data.insert(data.end(), bytes, bytes + static_cast<std::size_t>(qwc) * 16);
    }

    template<class Output>
    void idle(Output out) {
        flowing = false;
        if (!masked) release(false, out);
    }

    template<class Output>
    void mask(bool value, Output out) {
        const bool was = masked;
        masked = value;
        if (was && !masked && !data.empty()) {
            release(true, out);
            flowing = !data.empty();
        }
    }

private:
    std::uint32_t packet_length(const std::uint8_t *bytes, std::uint32_t qwc) {
        std::uint32_t i = 0;
        while (i < qwc) {
            if (!left) {
                const auto tag = Tag::read(bytes + static_cast<std::size_t>(i) * 16);
                eop = tag.eop();
                left = tag.body_qwords();
                mid_packet = true;
                ++i;
            } else {
                const std::uint32_t take = static_cast<std::uint32_t>(std::min<std::uint64_t>(left, qwc - i));
                left -= take;
                i += take;
            }
            if (!left && eop) {
                mid_packet = false;
                return i;
            }
        }
        return qwc;
    }

    template<class Output>
    void release(bool only_one, Output out) {
        std::size_t done = 0;
        const std::uint32_t total = static_cast<std::uint32_t>(held());
        while (done < total && (!masked || mid_packet)) {
            const std::uint8_t *at = data.data() + done * 16;
            const std::uint32_t n = packet_length(at, static_cast<std::uint32_t>(total - done));
            out(3, at, n);
            done += n;
            if (only_one && !mid_packet) break;
        }
        data.erase(data.begin(), data.begin() + static_cast<std::ptrdiff_t>(done * 16));
    }
};

} // namespace ps2::gif

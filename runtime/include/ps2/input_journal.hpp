#pragma once

// The SDL, EE and render owners only append. Dump after all writers stop.
#include "ps2/source_frame_range.hpp"
#include "ps2/os.hpp"
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>

namespace ps2::diagnostics {
using InputFields = std::array<unsigned long long, 8>;

#ifdef _WIN32
// The same source-frame interval gates SDL, guest and renderer observations.
// Keep the existing QA variable and the owner's eight-field record schema.
namespace input_response {
using Number = unsigned long long;
using ps2::os::qpc;
inline const auto &range() {
    static const auto window = SourceFrameRange<512>::from_environment("AT1_INPUT_RESPONSE_TRACE");
    return window;
}
inline bool enabled() { return bool(range()); }
inline bool includes(std::uint64_t frame) { return range().includes(frame); }
}
#endif

template<auto &Names>
class InputJournal {
    struct Record { unsigned tag; InputFields fields; };
    std::array<Record, 8192> records_;
    std::atomic<unsigned> used_{0};

public:
    static InputJournal &instance() {
        static InputJournal value;
        return value;
    }
    void add(unsigned tag, InputFields fields) {
        const auto at = used_.fetch_add(1, std::memory_order_relaxed);
        if (at < records_.size()) records_[at] = {tag, fields};
    }
    void dump(unsigned pid, std::uint64_t frequency) const {
        const auto length = used_.load(std::memory_order_relaxed);
        if (!length || !frequency) return;
        std::fprintf(stderr, "[input-qa] pid=%u qpc_hz=%llu count=%u overflow=%u\n",
                     pid, static_cast<unsigned long long>(frequency), length, unsigned(length > records_.size()));
        for (unsigned i = 0; i < length && i < records_.size(); ++i) {
            const auto &r = records_[i];
            const auto &v = r.fields;
            std::fprintf(stderr, "[input-qa-%s] %llu %llu %llu %llu %llu %llu %llu %llu\n",
                         Names[r.tag], v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
        }
    }
};
}

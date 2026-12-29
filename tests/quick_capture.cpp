#include "ps2/crc32.hpp"
#include "ps2/rgb.hpp"
#include "quick_report.hpp"
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <stdexcept>

namespace ps2::quick {
using ReportPicture = std::uint32_t;
bool valid_picture(ReportPicture p) { return p != 0; }
bool read_report_picture(ReportPicture p, auto &pixels, auto &w, auto &h) {
    pixels = {p};
    w = h = 1;
    return true;
}
bool synchronous = false;
std::function<void(ReportPicture)> deferred;
bool queue_picture(auto read) {
    if (synchronous) return false;
    deferred = std::move(read);
    return true;
}
bool current_picture(auto &pixels, auto &w, auto &h) {
    return read_report_picture(91, pixels, w, h);
}
std::int64_t now_ms() { return 100; }
#include "quick_capture.inl"
} // namespace ps2::quick

int main() {
    using namespace ps2::quick;
    std::vector<std::uint32_t> pixels;
    std::uint32_t w = 0, h = 0;
    post_request(kReport);
    if (take_picture(claim_requests().second, pixels, w, h, false) || !deferred) return 1;
    post_request(kReport);
    deferred(19); // the expired read must not complete the next request
    on_present(0);
    on_present(42);
    on_present(63);
    if (!take_picture(claim_requests().second, pixels, w, h, true) ||
        !ps2::valid_frame_size(pixels, w, h) || pixels[0] != 42) return 2;
    synchronous = true;
    post_request(kReport);
    if (!take_picture(claim_requests().second, pixels, w, h, false) || pixels[0] != 91) return 3;
    post_request(kReport);
    post_request(kSave);
    if (claim_expired(100).first || claim_expired(5100).first) return 4; // window also stalled
    for (int i = 1; i < 4; ++i) if (claim_expired(5100 + i * 1000).first) return 5;
    const auto [bits, shot] = claim_expired(9100);
    if (bits != (kReport | kSave) || !shot || take_picture(shot, pixels, w, h, true)) return 6;
    if (claim_requests().first) return 7;

    // Reference 1x1 RGB PNG with one uncompressed DEFLATE block, including all chunk CRCs.
    const std::uint32_t pixel = 0xff332211;
    const auto png = make_png(&pixel, 1, 1);
    if (png.size() != 72 || ps2::crc32(png) != 0x69d12bcdu) return 8;
    try {
        make_png(&pixel, UINT32_MAX, UINT32_MAX);
        return 9;
    } catch (const std::length_error &) {}
}

#include "ps2/adx_cursor.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <span>

namespace {
using namespace ps2::audio::adx;

struct Source {
    static constexpr unsigned start = 17;
    std::array<std::uint8_t, start + 4 * 36> bytes{};
    unsigned reads{};
    std::size_t end = bytes.size();
    std::size_t page = bytes.size();
    std::span<const std::uint8_t> at(std::uint64_t offset, std::size_t minimum) {
        ++reads;
        if (offset >= end || minimum != 36) return {};
        return std::span(bytes).subspan(offset, std::min<std::size_t>(page, end - offset));
    }
};

int check(ScaleMask mask) {
    Source source;
    // Unit predictor: the channels accumulate +scale and -2*scale independently.
    for (unsigned block = 0; block < 4; ++block) {
        auto *p = source.bytes.data() + Source::start + block * 36;
        p[1] = p[19] = static_cast<std::uint8_t>(block);
        std::fill_n(p + 2, 16, 0x11);
        std::fill_n(p + 20, 16, 0xee);
    }
    source.bytes[Source::start + 3 * 36] = 0x20;
    constexpr Coefficients coef{4096, 0};
    constexpr std::array seed{History{7, 0}, History{-3, 0}};
    std::array<std::int16_t, 256> reference{};
    int left = 7, right = -3;
    for (int n = 0; n < 128; ++n) {
        const int scale = 1 + n / 32;
        left = std::min(32767, left + scale + (mask == ScaleMask::low15 && n >= 96 ? 8192 : 0));
        right -= 2 * scale;
        reference[2*n] = static_cast<std::int16_t>(left);
        reference[2*n+1] = static_cast<std::int16_t>(right);
    }
    StereoCursor cursor(seed);
    StereoReader input(source, Source::start, mask, coef);
    if (input.skip(cursor, 47) != CursorError::none || cursor.position() != 47) return 1;
    const auto saved = cursor;
    std::array<std::int16_t, 162> tail{};
    if (input.render(cursor, std::span(tail).first(3)) != CursorError::invalid_range ||
        input.skip(cursor, std::numeric_limits<std::uint32_t>::max()) != CursorError::invalid_range ||
        cursor.position() != 47 || tail[0] != 0) return 9;
    if (input.render(cursor, tail) != CursorError::none || cursor.position() != 128 ||
        !std::equal(tail.begin(), tail.end(), reference.begin()+94) || source.reads != 1) return 2;

    // No borrowed span in the snapshot. Its partial block survives even if the
    // source invalidates that page; the next request starts exactly at block 2.
    cursor = saved;
    source.bytes[Source::start + 36] |= 0x80;
    source.page = 36;
    StereoReader resumed(source, Source::start, mask, coef);
    if (resumed.skip(cursor, 5) != CursorError::none || source.reads != 1) return 3;
    tail.fill(0);
    for (unsigned frame = 52; frame < 128; ++frame) {
        auto pair = std::span(tail).subspan(2 * (frame - 47), 2);
        if (resumed.render(cursor, pair) != CursorError::none ||
            !std::equal(pair.begin(), pair.end(), reference.begin() + frame*2)) return 4;
    }
    if (source.reads != 3 || cursor.position() != 128) return 5;
    source.bytes[Source::start + 36] &= 0x7f;

    for (bool marker : {false, true}) {
        if (marker) source.bytes[Source::start + 2*36 + 18] |= 0x80; // right channel only
        source.end = marker ? source.bytes.size() : Source::start + 3*36 - 1;
        const auto error = marker ? CursorError::end_marker : CursorError::short_read;
        StereoReader broken(source, Source::start, mask, coef);
        cursor = StereoCursor(seed);
        std::array<std::int16_t, 256> pcm;
        pcm.fill(3210);
        if (broken.render(cursor, pcm) != error || cursor.position() != 64 ||
            !std::equal(pcm.begin(), pcm.begin()+128, reference.begin()) ||
            !std::all_of(pcm.begin()+128, pcm.end(), [](auto s) { return s == 3210; })) return 6;
        cursor = StereoCursor(seed);
        if (broken.skip(cursor, 100) != error || cursor.position() != 64) return 7;
        source.end = source.bytes.size();
        source.bytes[Source::start + 2*36 + 18] &= 0x7f;
        StereoReader retry(source, Source::start, mask, coef);
        if (retry.render(cursor, std::span(pcm).subspan(128)) != CursorError::none ||
            pcm != reference) return 8;
    }
    return 0;
}
} // namespace

int main() {
    if (int result = check(ScaleMask::low13)) return result;
    return check(ScaleMask::low15);
}

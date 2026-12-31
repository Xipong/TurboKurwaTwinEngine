#pragma once

#include "ps2/audio_codec.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>

namespace ps2::audio::adx {

enum class CursorError { none, short_read, end_marker, invalid_range };

// A value snapshot, including the unconsumed part of a decoded block. At a
// block boundary history predicts the next block; otherwise it already
// includes the cached block. No source pointers survive a snapshot.
class StereoCursor {
public:
    StereoCursor() = default;
    explicit StereoCursor(std::array<History, 2> seed) : history_(seed) {}
    std::uint32_t position() const { return position_; }

private:
    template<class> friend class StereoReader;
    std::array<History, 2> history_{};
    std::array<std::int16_t, 64> pcm_{};
    std::uint32_t position_{};
};

// One reader per render or preroll request. Source::at(offset, minimum)
// lends bytes beginning at offset until the next source access. The caller
// bounds each request at its authored frame limit and owns any loop policy.
template<class Source>
class StereoReader {
public:
    StereoReader(Source &source, std::uint32_t data_offset, ScaleMask mask, Coefficients coef)
        : source_(source), data_offset_(data_offset), mask_(mask), coef_(coef) {}

    // On a read/marker failure position and output reflect exactly the good
    // prefix. A partial block is decoded only once, even across requests.
    CursorError render(StereoCursor &cursor, std::span<std::int16_t> pcm) {
        if (pcm.size() % 2) return CursorError::invalid_range;
        return consume<true>(cursor, pcm.size()/2, pcm);
    }
    CursorError skip(StereoCursor &cursor, std::uint32_t frames) {
        return consume<false>(cursor, frames, {});
    }

private:
    template<bool publish>
    CursorError consume(StereoCursor &cursor, std::size_t frames, std::span<std::int16_t> pcm) {
        if (frames > std::numeric_limits<std::uint32_t>::max() - cursor.position_)
            return CursorError::invalid_range;
        while (frames) {
            const auto phase = cursor.position_ % 32;
            const auto count = std::min<std::size_t>(frames, 32 - phase);
            if (!phase) {
                constexpr std::size_t block_size = 36;
                const auto at = data_offset_ + std::uint64_t(cursor.position_ / 32) * block_size;
                if (at < begin_ || at - begin_ > bytes_.size() || block_size > bytes_.size() - (at - begin_)) {
                    bytes_ = source_.at(at, block_size);
                    begin_ = at;
                    if (bytes_.size() < block_size) return CursorError::short_read;
                }
                const auto block = bytes_.subspan(at - begin_).first<block_size>();
                // Publish whole blocks directly; preroll needs only their histories.
                if (count == 32) {
                    const auto dest = publish ? pcm.first<64>() : std::span(cursor.pcm_);
                    if (!decode_stereo_block<publish>(block, mask_, coef_, cursor.history_, dest))
                        return CursorError::end_marker;
                } else if (!decode_stereo_block<true>(block, mask_, coef_, cursor.history_, cursor.pcm_)) {
                    return CursorError::end_marker;
                }
            }
            if constexpr (publish) {
                if (count != 32) std::copy_n(cursor.pcm_.data() + phase*2, count*2, pcm.data());
                pcm = pcm.subspan(count*2);
            }
            cursor.position_ += static_cast<std::uint32_t>(count);
            frames -= count;
        }
        return CursorError::none;
    }

    Source &source_;
    std::uint32_t data_offset_;
    ScaleMask mask_;
    Coefficients coef_;
    std::span<const std::uint8_t> bytes_;
    std::uint64_t begin_{};
};

} // namespace ps2::audio::adx

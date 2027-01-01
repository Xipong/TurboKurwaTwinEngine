#pragma once

#include "ps2/native_adx.hpp"
#include "ps2/native_lossless_music.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <memory>
#include <mutex>
#include <span>
#include <stdexcept>
#include <utility>

namespace ps2::audio::stream {

using ps2::iop::native_adx::Decoder;
using ps2::iop::native_music::LosslessMusicCatalog;
using ps2::iop::native_music::TrackKey;
// Checkpoints serialize these values; retain their exact numeric order.
enum class MusicSource : std::uint8_t { selecting, original, lossless };

// Optional bounded native stereo stream: two published PCM credits, private
// encoded read window, original ADX predictor and selected replacement cue.
// Input is a retained adapter-owned lease. It exposes size, positional read,
// immutable prefix, a nonblocking prime operation, prefix wait and cancellation.
// Prime may supply at most WindowBytes into the bounded page; await_prefix
// returns false only after cancellation.
// The owner schedules read() serially, owns all mix-side credit returns, and
// keeps catalog_mutex alive across the stream lifetime. Neither the device
// callback nor guest addresses, clocks, archive tables or cue IDs live here.
template<class Input, std::size_t Frames, std::size_t WindowBytes>
struct StereoStream {
    static_assert(Frames > 0 && WindowBytes > 0);
    struct Chunk {
        std::atomic<bool> ready{false};
        std::array<std::int16_t, Frames * 2> pcm;
        std::size_t frames{}, offset{};
        MusicSource source{MusicSource::selecting};
        bool last{}, replacement_rejected{};
    };

    StereoStream(Input input, MusicSource source, std::uint64_t frame, bool restore,
                 std::shared_ptr<const LosslessMusicCatalog> catalog,
                 TrackKey track, std::mutex &catalog_mutex)
        : input_(std::move(input)), track_(track), catalog_mutex_(catalog_mutex),
          restoring(restore), produced(frame) {
        if (source != MusicSource::original && catalog) {
            if (const auto candidate = catalog->describe(track_)) {
                description = *candidate;
                replacement = std::move(catalog);
            }
        }
        if (!restore) prime();
    }

    bool await_restore() {
        restoring.wait(true, std::memory_order_acquire);
        return chunks[0].frames != 0;
    }

    // Only the mixer advances the read side. A new stream (including restore)
    // always starts at its first chunk, regardless of the saved cue position.
    Chunk &front() { return chunks[read_chunk_]; }
    void advance() { read_chunk_ = (read_chunk_ + 1) % chunks.size(); }

    void cancel() { input_.cancel(canceled_); }

    void read() noexcept {
        for (auto count = 0u; count < chunks.size() && !terminal_ &&
             !canceled_.load(std::memory_order_acquire); ++count) {
            auto &chunk = chunks[write_chunk_];
            if (chunk.ready.load(std::memory_order_acquire)) break;
            try {
                if (!opened_) open();
                if (canceled_.load(std::memory_order_acquire)) break;
                // A failed HD read rejects its entire block. After a mid-block
                // restore, finish the original block before probing the next
                // one, or a later fault would advance the handoff to ADX.
                const auto requested = replacement ? Frames - produced % Frames : Frames;
                chunk.frames = render(std::span(chunk.pcm).first(requested * 2));
                terminal_ = chunk.frames < requested ||
                            (!decoder_.header().has_loop && produced + chunk.frames == decoder_.header().samples);
                produced += chunk.frames;
            } catch (const std::exception &) {
                chunk.frames = 0;
                terminal_ = true;
            }
            if (canceled_.load(std::memory_order_acquire)) break;
            if (resident_only_ && (!chunk.frames || decoder_.status() == ps2::iop::native_adx::Status::error)) {
                // A padded header or short prefix can exhaust the resident
                // window mid-block. Retry from frame zero on the real worker.
                opened_ = terminal_ = false;
                page_size_ = 0;
                produced = 0;
                break;
            }
            // The producer resets the cursor before publishing recycled PCM.
            chunk.offset = 0;
            chunk.last = terminal_;
            chunk.source = replacement ? MusicSource::lossless : MusicSource::original;
            chunk.replacement_rejected = std::exchange(replacement_rejected_, false);
            chunk.ready.store(true, std::memory_order_release);
            // Restore needs a playable first chunk, not a fully refilled
            // queue. The original source slot keeps its second credit.
            finish_restore_wait();
            write_chunk_ = (write_chunk_ + 1) % chunks.size();
            if (resident_only_) break;
        }
        finish_restore_wait();
    }

private:
    // The play command may fill the existing first chunk from resident ADX
    // only. No file read, reader lock or prefix wait is allowed here.
    void prime() {
        // Only a resident, nonblocking initial window can be consumed here.
        // The adapter may return false without supplying any bytes.
        if (replacement || !input_.prime(page_, page_size_)) return;
        resident_only_ = true;
        read();
        resident_only_ = false;
    }

    void finish_restore_wait() {
        if (restoring.load(std::memory_order_relaxed)) {
            restoring.store(false, std::memory_order_release);
            restoring.notify_one();
        }
    }

    void open() {
        if (!resident_only_ && !input_.await_prefix(canceled_)) return;
        if (!decoder_.open({input_.size(), [this](std::uint64_t offset, std::size_t minimum) {
                return window(offset, minimum);
            }})) throw std::runtime_error("invalid music cue header");
        const auto &h = decoder_.header();
        if (!h.has_loop && produced > h.samples) throw std::runtime_error("invalid music cue position");
        decoder_.set_looping(h.has_loop);
        if (replacement) {
            const bool compatible = description.frame_count == h.samples &&
                ((!h.has_loop && !description.loop) ||
                 (h.has_loop && description.loop && description.loop->begin == h.loop_start &&
                  description.loop->end == h.loop_end));
            if (!compatible) {
                replacement_rejected_ = true;
                replacement.reset();
            }
        }
        if (canceled_.load(std::memory_order_acquire)) return;
        if (!replacement && produced && !decoder_.seek_playback(produced))
            throw std::runtime_error("invalid music cue position");
        opened_ = true;
    }

    ps2::iop::native_adx::Source::Window window(std::uint64_t offset, std::size_t minimum) {
        if (canceled_.load(std::memory_order_acquire)) return {};
        if (offset > input_.size() || minimum > input_.size() - offset) return {};
        const auto prefix = input_.prefix();
        if (offset <= prefix.size() && minimum <= prefix.size() - offset)
            return prefix.subspan(offset);
        if (offset < page_offset_ || offset - page_offset_ > page_size_ ||
            minimum > page_size_ - (offset - page_offset_)) {
            if (resident_only_ || minimum > page_.size()) return {};
            const auto length = std::min<std::uint64_t>(page_.size(), input_.size() - offset);
            input_.read(offset, page_.data(), length);
            if (canceled_.load(std::memory_order_acquire)) return {};
            page_offset_ = offset;
            page_size_ = length;
        }
        return std::span(page_).first(page_size_).subspan(offset - page_offset_);
    }

    std::size_t render(std::span<std::int16_t> out) {
        if (replacement) {
            const auto &h = decoder_.header();
            const auto capacity = out.size() / 2;
            const auto count = h.has_loop ? capacity : std::min<std::uint64_t>(capacity, h.samples - produced);
            if (!count) return 0;
            bool read = false;
            try {
                std::lock_guard lock(catalog_mutex_);
                if (canceled_.load(std::memory_order_acquire)) return 0;
                read = replacement->read_interleaved(track_, produced, out.first(count * 2));
            } catch (const std::exception &) {
                // The selected file can disappear or become unreadable.
            }
            if (canceled_.load(std::memory_order_acquire)) return 0;
            if (read) return count;
            // The installed original remains the content source if the
            // configured replacement can no longer publish a stereo block.
            replacement_rejected_ = true;
            replacement.reset();
            if (!decoder_.seek_playback(produced)) return 0;
        }
        return decoder_.render(out);
    }

    Input input_;
    TrackKey track_;
    std::mutex &catalog_mutex_;
    std::shared_ptr<const LosslessMusicCatalog> replacement;
    ps2::iop::native_music::TrackDescription description{};
    std::array<Chunk, 2> chunks{};
    std::atomic<bool> restoring;
    std::uint64_t produced;

    Decoder decoder_{};
    std::array<std::uint8_t, WindowBytes> page_{};
    std::uint64_t page_offset_{};
    std::size_t page_size_{};
    unsigned write_chunk_{}, read_chunk_{};
    bool opened_{}, terminal_{}, replacement_rejected_{}, resident_only_{};
    std::atomic<bool> canceled_{false};
};

} // namespace ps2::audio::stream

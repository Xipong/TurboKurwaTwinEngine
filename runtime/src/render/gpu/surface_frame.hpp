#pragma once

#include "surface_worker.hpp"
#include "visual_timing.hpp"
#include <chrono>
#include <memory>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace ps2::renderer::gpu {

// Acquire first, sample the visual clock only after owning a drawable.
// A cancelled admission or a throwing recorder must return its image on
// the WSI thread. Releasing it on the graphics owner could block in Present.
class SurfaceFrame {
    SurfaceWorker &worker_;
    std::optional<SurfaceWorker::Acquisition> acquisition_;
public:
    explicit SurfaceFrame(SurfaceWorker &worker) : worker_(worker), acquisition_(worker.take_image()) {}
    SurfaceFrame(const SurfaceFrame &)=delete;
    ~SurfaceFrame() {
        if (acquisition_) worker_.discard(acquisition_->image.texture);
    }
    explicit operator bool() const noexcept { return bool(acquisition_); }
    At1VkTexture texture() const { return acquisition_.value().image.texture; }
    const SurfaceWorker::Acquisition &acquisition() const { return acquisition_.value(); }

    // Seal the immutable upload prefix before recording any visual writes.
    using Encoder=std::unique_ptr<std::remove_pointer_t<At1VkEncoder>,void (*)(At1VkEncoder)>;
    Encoder begin(At1VkDevice device, void (*release)(At1VkEncoder)=at1VkEncoderRelease) const {
        if (!acquisition_) throw std::logic_error("recording without a drawable");
        Encoder encoder(at1VkBeginDeferredEncoding(device),release);
        if (!encoder || !at1VkEncoderSealPendingUploads(encoder.get()))
            throw std::runtime_error("cannot capture visual recording dependencies");
        return encoder;
    }

    // Queue admission and acceptance can happen later on another thread.
    void submit(At1VkSurface surface) {
        worker_.begin_submission(surface,texture());
        acquisition_.reset();
    }
};

inline std::int64_t surface_ns(SurfaceWorker::Clock::time_point value) {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(value.time_since_epoch()).count();
}

// A retired successful Present counts toward output cadence. Its pixels
// cannot acknowledge a new source or publish new input geometry.
struct SurfaceReceipt {
    const SurfaceWorker::Completion &completion;
    bool stale{};
    bool success() const { return completion.status==At1VkStatus_Success; }
    bool shown() const { return success() && !stale && !completion.retired; }
    std::uint64_t acknowledge(std::uint64_t source) const { return shown() ? source : 0; }

    host_presentation::VisualSample timed(host_presentation::VisualSample sample,std::uint32_t visible_epoch,
                                        std::uint64_t source,std::uint64_t epoch,std::int64_t ready_ns) const {
        sample.submitted_ns=surface_ns(completion.submitted);
        sample.returned_ns=surface_ns(completion.returned);
        sample.success=success();
        sample.native_record_cpu_ns=completion.native_record_cpu_ns;
        sample.shown_source(stale || completion.retired,visible_epoch,source,epoch,ready_ns);
        return sample;
    }
};
} // namespace ps2::renderer::gpu

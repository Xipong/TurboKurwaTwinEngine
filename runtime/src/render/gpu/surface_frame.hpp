#pragma once

#include "surface_worker.hpp"
#include "visual_timing.hpp"
#include <presentation.hpp>
#include "ps2/hitch.hpp"
#include <chrono>
#include <memory>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace ps2::renderer::gpu {

enum class DrawableState { pending, revoked, ready };

// Optional per-thread evidence. Record the CPU spent finishing native
// commands separately from the owner recording the visual scene.
class VisualCpuTimer {
    double start_;
public:
    explicit VisualCpuTimer(bool measure=true)
        :start_(measure && host_presentation::visual_journal() ? hitch::thread_cpu_ms() : -1.) {}
    std::int64_t elapsed_ns() const {
        if (start_<=0.) return -1;
        const double end=hitch::thread_cpu_ms();
        return end>=start_ ? static_cast<std::int64_t>((end-start_)*1e6) : -1;
    }
};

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

    void complete(std::uint64_t requested) const {
        const auto ack=acknowledge(requested);
        host_presentation::completed(success(),ack,completion.returned);
        if (ack) hitch_history::observe(hitch_history::Counter::original_ack,ack);
    }
    void report(host_presentation::VisualSample sample,std::uint32_t visible_epoch,
                const session_timing::SourceReceipt &source) const {
        if (auto *journal=host_presentation::visual_journal())
            journal->push(timed(sample,visible_epoch,source.frame,source.epoch,surface_ns(source.ready)));
        if (success())
            session_timing::session.visual_presented(sample.output,sample.epoch,sample.content,
                                                     completion.submitted,completion.returned);
    }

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

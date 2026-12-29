#pragma once

#include "surface_frame.hpp"
#include "presentation.hpp"
#include "simulation_wait.hpp"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace ps2::renderer::gpu {

// Sampling and submission belong to the display adapter. The returned
// metadata follows this exact WSI submission even if a newer source arrives.
struct PictureSubmission {
    host_presentation::VisualSample sample;
    bool wide{};
    bool more_samples{};
};

// A single latest source can supersede an earlier one. This is separate
// from the ordered input FIFO and from SurfaceWorker's one native drawable.
template<class Picture>
class LatestPictureWorker {
    struct Overlay {
        At1VkRect2D rect;
        std::vector<std::uint32_t> pixels;
    };
    struct Receipt {
        PictureSubmission frame;
        session_timing::SourceReceipt source;
    };

    std::mutex mutex_;
    std::optional<Picture> pending_;
    std::shared_ptr<const Overlay> overlay_;
    unsigned width_{}, height_{};
    bool redraw_{}, stopping_{}, wide_{};
    std::atomic<std::uint32_t> epoch_{1};
    std::thread worker_;
    std::atomic<bool> finished_{};
#ifdef _WIN32
    HANDLE wake_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HANDLE done_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
#else
    // A WSI callback can race the transition to waiting, including while
    // the source owns mutex_. A separate latch preserves that wake.
    std::mutex event_mutex_;
    std::condition_variable changed_;
    bool signaled_{};
#endif

    void wait(std::chrono::nanoseconds delay = std::chrono::nanoseconds::max()) {
#ifdef _WIN32
        const auto ms = delay == std::chrono::nanoseconds::max() ? INFINITE :
            static_cast<DWORD>(std::chrono::ceil<std::chrono::milliseconds>(delay).count());
        WaitForSingleObject(wake_, ms);
#else
        std::unique_lock lock(event_mutex_);
        const auto ready = [&] { return signaled_; };
        if (delay == std::chrono::nanoseconds::max()) changed_.wait(lock, ready);
        else changed_.wait_for(lock, delay, ready);
        signaled_ = false;
#endif
    }

    void run(auto &surface, auto &display) {
        using namespace std::chrono;
        using host_presentation::boundary;
#ifdef _WIN32
        host_simulation::DeadlineTimer timer;
#endif
        std::shared_ptr<const Overlay> active;
        std::uint32_t current = epoch();
        bool dirty = false;
        std::uint64_t acknowledged = 0;
        session_timing::SourceReceipt source;
        std::optional<Receipt> presenting;

        const auto collect = [&](bool drain) {
            if (!presenting) return;
            const auto completion = surface.collect(drain);
            if (!completion) return;
            const auto receipt = *presenting;
            presenting.reset();
            const auto &sample = receipt.frame.sample;
            SurfaceReceipt result{*completion};
            {
                // Invalidation and visible geometry must be ordered together:
                // an old completion must not restore a discarded aspect ratio.
                std::lock_guard lock(mutex_);
                result.stale = sample.epoch != epoch() || !width_ || !height_;
                if (result.shown()) wide_ = receipt.frame.wide;
                else if (completion->status == At1VkStatus_SurfaceLost) wide_ = false;
            }
            const auto requested = sample.source == acknowledged ? 0 : sample.source;
            result.complete(requested);
            if (requested) {
                if (result.shown()) acknowledged = requested;
                session_timing::session.acknowledged(receipt.source, result.shown(), completion->returned);
            }
            if (sample.source) result.report(sample, sample.epoch, receipt.source);
            dirty |= !result.success();
        };
        for (;;) {
            std::optional<Picture> next;
            std::shared_ptr<const Overlay> overlay;
            unsigned width, height;
            {
                std::lock_guard lock(mutex_);
                if (stopping_) break;
                width = width_;
                height = height_;
                overlay = overlay_;
                next = std::exchange(pending_, {});
                dirty |= std::exchange(redraw_, false);
            }
            if (const auto generation = epoch(); current != generation) {
                if (presenting) surface.retire();
                current = generation;
                acknowledged = 0;
                source = {};
                display.reset();
                dirty = bool(overlay);
            }
            collect(false);
            if (next && next->stamp.epoch == current) {
                source = host_presentation::ready_receipt(next->stamp);
                session_timing::session.received(source);
                display.publish(std::move(*next));
                dirty = true;
            }
            if (!width || !height || !dirty || presenting) { wait(); continue; }
            surface.resize(width, height);
            const auto state = surface.poll();
            if (state == DrawableState::revoked) {
                std::lock_guard lock(mutex_);
                wide_ = false;
            }
            if (state != DrawableState::ready) { wait(); continue; }
            if (!boundary.ready()) {
                const auto remaining = duration_cast<nanoseconds>(boundary.deadline() - host_presentation::Clock::now());
                if (remaining > 0ns) {
#ifdef _WIN32
                    if (!timer.block((remaining.count() + 99) / 100, wake_)) wait(1ms);
#else
                    wait(remaining);
#endif
                }
                continue;
            }
            if (active != overlay) {
                surface.overlay(overlay ? overlay->rect : At1VkRect2D{}, overlay ? overlay->pixels.data() : nullptr);
                active = std::move(overlay);
            }
            const auto admit = [&] { return epoch() == current && boundary.begin(); };
            PictureSubmission submitted{};
            if (!display.has_selection()) {
                if (!admit()) continue;
                submitted.sample = {0, 0, current, 0, surface.present(width, height, false, {})};
            } else {
                // No scratch slot: poll its fence later. A cancelled sample
                // has no submission and therefore cannot yield a receipt.
                auto frame = display.present(surface, admit);
                if (!frame) { wait(1ms); continue; }
                submitted = *frame;
            }
            if (!submitted.sample.submission) continue;
            presenting = Receipt{submitted, source};
            dirty = submitted.more_samples;
        }
        collect(true);
    }

public:
    LatestPictureWorker() = default;
    LatestPictureWorker(const LatestPictureWorker &) = delete;
    ~LatestPictureWorker() {
        close();
#ifdef _WIN32
        if (wake_) CloseHandle(wake_);
        if (done_) CloseHandle(done_);
#endif
    }

    // The display and its surface must outlive the worker. Close WSI on this
    // thread while the native window owner can still dispatch sent messages.
    void start(auto &surface, auto &display, unsigned width, unsigned height) {
#ifdef _WIN32
        if (!wake_ || !done_) throw std::runtime_error("cannot create presentation events");
#endif
        width_ = width;
        height_ = height;
        worker_ = std::thread([this, &surface, &display] {
            try { run(surface, display); }
            catch (const std::exception &error) { std::fprintf(stderr, "[display] %s\n", error.what()); }
            surface.close();
            finished_.store(true);
#ifdef _WIN32
            SetEvent(done_);
#endif
        });
    }

    void signal() {
#ifdef _WIN32
        SetEvent(wake_);
#else
        std::lock_guard lock(event_mutex_);
        signaled_ = true;
        changed_.notify_one();
#endif
    }
    bool running() const { return !finished_.load(); }
    std::uint32_t epoch() const { return epoch_.load(); }
    bool wide() {
        std::lock_guard lock(mutex_);
        return wide_;
    }
    void publish(Picture next) {
        std::lock_guard lock(mutex_);
        if (next.stamp.epoch != epoch()) return;
        pending_ = std::move(next);
        signal();
    }
    void resize(unsigned width, unsigned height) {
        std::lock_guard lock(mutex_);
        if (width == width_ && height == height_) return;
        width_ = width;
        height_ = height;
        if (!width || !height) wide_ = false;
        redraw_ = true;
        signal();
    }
    void discard() {
        std::lock_guard lock(mutex_);
        ++epoch_;
        pending_.reset();
        wide_ = false;
        signal();
    }
    void set_overlay(const std::uint32_t *rgba, unsigned width, unsigned height, unsigned x, unsigned y) {
        std::shared_ptr<Overlay> panel;
        if (rgba && width && height) {
            panel = std::make_shared<Overlay>();
            panel->rect = {x, y, width, height};
            panel->pixels.assign(rgba, rgba + std::size_t(width) * height);
        }
        std::lock_guard lock(mutex_);
        overlay_ = std::move(panel);
    }
    void redraw() {
        std::lock_guard lock(mutex_);
        redraw_ = true;
        signal();
    }
    void close() {
        if (!worker_.joinable()) return;
        {
            std::lock_guard lock(mutex_);
            stopping_ = true;
        }
        signal();
#ifdef _WIN32
        while (MsgWaitForMultipleObjectsEx(1, &done_, INFINITE, QS_SENDMESSAGE, MWMO_INPUTAVAILABLE) == WAIT_OBJECT_0 + 1) {
            MSG message{};
            PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
        }
#endif
        worker_.join();
    }
};

} // namespace ps2::renderer::gpu

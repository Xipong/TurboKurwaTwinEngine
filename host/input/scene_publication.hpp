#pragma once
#include "native_input_geometry.hpp"
#include "ps2/latest_value.hpp"
#include <atomic>
#include <cstdint>
#include <utility>

namespace desktop_input {
// Graphics publishes the actual displayed picture. The input owner serializes
// refresh/reset and reads shown() without involving the graphics thread.
class ScenePublication {
    struct Context {
        std::uint32_t timeline{}, revision{};
        bool operator==(const Context &) const = default;
    };
    static_assert(std::atomic<Context>::is_always_lock_free);
public:
    struct Picture {
        std::uint64_t source{};
        VisualCamera camera{};
        GeometryReceipt geometry;
        unsigned history_ticks{};
    };
    // Graphics only. Re-presenting a source may change the actual camera.
    void publish(std::uint32_t timeline, Picture picture) {
        const auto context=graphics_context();
        if(!picture.source || timeline!=context.timeline || picture.source<graphics_source_)return;
        graphics_source_=picture.source;
        pending_.publish({context,graphics_forget_,std::move(picture)});
    }
    void forget() {
        const auto context=graphics_context();
        graphics_source_=0;
        pending_.publish({context,++graphics_forget_,{}});
    }
    // Input only. Even resetting to the same timeline invalidates an in-flight
    // publication. A coalesced forget still revokes the last input context.
    void reset(std::uint32_t timeline) {
        const auto prior=context_.load(std::memory_order_relaxed);
        context_.store({timeline,prior.revision+1},std::memory_order_release);
        observed_forget_=0;
        shown_={};
    }
    [[nodiscard]] bool refresh() {
        auto *next=pending_.observe();
        if(!next || next->context!=context_.load(std::memory_order_relaxed))return false;
        const bool lost=next->forget!=observed_forget_;
        observed_forget_=next->forget;
        shown_=std::move(next->picture);
        return lost;
    }
    bool awaiting_picture() const noexcept {return observed_forget_ && !shown_.source;}
    const Picture &shown() const noexcept {return shown_;}
private:
    struct Publication {
        Context context;
        std::uint64_t forget{};
        Picture picture;
    };
    std::atomic<Context> context_{Context{}};
    ps2::LatestValue<Publication> pending_;
    Context graphics_context_{};
    std::uint64_t graphics_forget_{},graphics_source_{},observed_forget_{};
    Picture shown_{};

    Context graphics_context() {
        const auto context=context_.load(std::memory_order_acquire);
        if(context!=graphics_context_) {
            graphics_context_=context;
            graphics_source_=graphics_forget_=0;
        }
        return context;
    }
};
} // namespace desktop_input

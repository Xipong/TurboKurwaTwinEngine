#pragma once

#include <cstdint>

namespace ps2 {

struct SourceQueueProgress { std::uint64_t pending, consumed; bool observation; };
SourceQueueProgress source_queue_progress() noexcept; // render owner only
struct SceneRequest {
    // Zero selects each exact observation for capture, audit or headless work.
    std::uint64_t through{};
    bool maintenance{};
};

namespace renderer::gpu {
enum class PictureAdmission { no_work, deferred, pending, admitted, rejected };
} // namespace renderer::gpu

} // namespace ps2

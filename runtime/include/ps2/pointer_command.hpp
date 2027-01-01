#pragma once
#include "native_input_geometry.hpp"
#include <array>
#include <cstdint>

namespace desktop_input {
enum class PointerSpace { source_scene, native_canvas };
enum class PointerAction { activate, cancel, increment, decrement, position, hover };
struct DragRegion {
    std::uint32_t target{};
    std::array<int,4> bounds{}; // normalized actual presented rectangle
    bool operator==(const DragRegion &) const = default;
};
struct PointerCommand {
    PointerAction action{};
    std::uint64_t generation{}, frame{};
    int x{}, y{}; // normalized surface space, 0..65535, NOT desktop pixels
    std::uint64_t presented_frame{}; // immutable clicked image; frame above stays event clock
    std::uint64_t gesture{};
    std::uint32_t target{};
    VisualCamera visual_camera{}; // exact matrix used by the successfully displayed world
};
struct HostEnvironment {
    bool published{}, focused{}, widescreen{};
    std::uint64_t viewport_revision{};
    // One host publication captures both SDL event units and drawable pixels.
    int client_width{}, client_height{}, drawable_width{}, drawable_height{};
    bool allowed() const noexcept {return published && focused && viewport_revision;}
    bool same_viewport(const HostEnvironment &other) const noexcept {
        return viewport_revision==other.viewport_revision && widescreen==other.widescreen &&
            client_width==other.client_width && client_height==other.client_height &&
            drawable_width==other.drawable_width && drawable_height==other.drawable_height;
    }
    bool supports(PointerSpace space) const noexcept {
        return space==PointerSpace::source_scene || (space==PointerSpace::native_canvas &&
            client_width>0 && client_height>0 && drawable_width>0 && drawable_height>0);
    }
};

// Host action-queue envelope, including the displayed camera value across
// deferred dispatch. Source and host consumers are rebuilt together.
struct PointerDispatch {
    PointerCommand command{};
    std::uint64_t epoch{};
};

} // namespace desktop_input

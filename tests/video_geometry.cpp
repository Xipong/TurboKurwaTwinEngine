#include "ps2/video_geometry.hpp"
#include "../runtime/src/render/gpu/surface_programs.hpp"
#include <climits>

namespace v = ps2::native_video;
static_assert(v::fit(3440, 1440, true).x == 440);
static_assert(v::fit(3440, 1440, 43, 18).width == 3440);
static_assert(v::fit(1, INT_MAX, false).height == 1);
static_assert(v::fit(1, 1, 0, 1).width == 0);
static_assert(v::scene_extent(INT_MAX, 721, 200).width == 4294967294u);
static_assert(v::scene_extent(641, 361, 50).height == 181);
static_assert(v::client_viewport({137,0,1065,799},1339,799,1071,639).width == 852);

namespace gpu = ps2::renderer::gpu;
constexpr auto capabilities = [] {
    At1VkSurfaceCapabilities caps{};
    caps.presentModeCount = 3;
    caps.presentModes[0] = At1VkPresentMode_Immediate;
    caps.presentModes[1] = At1VkPresentMode_Fifo;
    caps.presentModes[2] = At1VkPresentMode_Mailbox;
    return caps;
}();
static_assert(gpu::choose_surface_mode(capabilities, gpu::surface_mode_index("auto")) == At1VkPresentMode_Mailbox);
static_assert(gpu::choose_surface_mode(capabilities, gpu::surface_mode_index("immediate")) == At1VkPresentMode_Immediate);
static_assert(gpu::choose_surface_mode(capabilities, gpu::surface_mode_index("relaxed")) == At1VkPresentMode_Undefined);
static_assert(gpu::choose_surface_mode(capabilities, gpu::surface_mode_index("invalid")) == At1VkPresentMode_Undefined);
static_assert([] {
    auto caps = capabilities;
    caps.presentModeCount = 2;
    if (gpu::choose_surface_mode(caps, 0) != At1VkPresentMode_Fifo) return false;
    caps.presentModeCount = 1;
    return gpu::choose_surface_mode(caps, 0) == At1VkPresentMode_Undefined;
}());

int main() {
    v::WindowMode<720> first;
    v::WindowMode<1440> second;
    if (v::initial(nullptr, nullptr, nullptr, false, false, first) ||
        first.width != 960 || first.height != 720 || first.fullscreen) return 1;
    if (v::initial(nullptr, nullptr, "0", true, true, second) ||
        second.width != 2560 || second.height != 1440 || !second.fullscreen) return 2;
    if (v::initial("2147483647", "1", "1", true, false, first) ||
        first.width != INT_MAX || first.height != 1 || !first.fullscreen) return 3;
    if (!v::initial("2147483648", "1", "0", true, false, second) ||
        !v::initial("640", nullptr, nullptr, false, false, first)) return 4;
    int n = 0;
    if (!v::scale(nullptr, n) || n != 1 || v::scale("7", n)) return 5;
    if (!v::render_percent("125", n) || n != 125 || v::render_percent("0125", n)) return 6;
}

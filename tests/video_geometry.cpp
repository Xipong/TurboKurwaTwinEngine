#include "ps2/video_geometry.hpp"
#include "ps2/scene_aperture.hpp"
#include "ps2/hud_layout.hpp"
#include "../runtime/src/render/gpu/surface_programs.hpp"
#include <climits>
#include "../runtime/src/render/gpu/native_surface.hpp"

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

namespace projection = ps2::camera_projection;
namespace hud = ps2::hud_geometry;
static_assert(projection::drawable_aspect(900, 900, true) == projection::classic_aspect);
static_assert(projection::x_scale(projection::drawable_aspect(2560, 1440, true)) == 0.75f);
static_assert(projection::unproject_x(projection::project_x(25.5, 512, 0.75), 512, 0.75) == 25.5);

// A 320x240 source with a nonzero GS origin, an eight-pixel side
// guard band and a one-third-pixel vertical band. None are GPU dimensions.
constexpr projection::SceneAperture aperture{320,240,160,320,8,1,3};
static_assert(!aperture.overlaps({}));
static_assert(aperture.overlaps({160,160,320,320}));
static_assert(aperture.overlaps({5280,5280,4160,4160}));
static_assert(!aperture.overlaps({150,160,320,321}));
static_assert(!aperture.overlaps({160,161,4160,4161}));
static_assert(!aperture.horizontal(159,160,false,1.f));
static_assert(aperture.horizontal(159,160,true,1.f));
static_assert(!aperture.horizontal(5280,5290,true,1.f));
static_assert(aperture.horizontal(5280,5290,true,.75f));
static_assert(aperture.x64(161,.625f)==3842.5);
static_assert(!aperture.overlaps_apron({31,32,320,321},1.f));
static_assert(aperture.overlaps_apron({32,33,315,315},1.f));
static_assert(!aperture.overlaps_apron({32,33,314,314},1.f));
static_assert(aperture.overlaps_apron({5407,5407,4165,4165},1.f));
static_assert(!aperture.overlaps_apron({5408,5408,4165,4165},1.f));
static_assert(!aperture.overlaps_apron({5407,5407,4166,4166},1.f));
static_assert(!aperture.overlaps_apron({INT_MAX,INT_MIN,320,320},.75f));
static_assert(!aperture.overlaps_apron({160,160,INT_MIN,INT_MIN},.75f));

int main() {
    const auto side=aperture.widened_side({.8,0,.6},{-.8,0,.6},.75f);
    const auto bottom=aperture.widened_bottom({0,1,0},{0,0,-1},4.);
    if(std::abs(side[0]/side[2]-20./21.)>1e-12 ||
       std::abs(std::hypot(side[0],side[2])-1.)>1e-12 ||
       std::abs(bottom[2]/bottom[1]+1./12.)>1e-12 ||
       std::abs(std::hypot(bottom[1],bottom[2])-1.)>1e-12)return 16;
    // The logical board follows drawable aspect, independently of client
    // resolution and the game's source lattice. Offsets are already logical.
    constexpr auto space = ps2::ui_geometry::make_canvas({1280, 720, 1920, 1080, 1});
    const auto right = hud::resolve<512, 384>(space, {hud::Anchor::right, -8, 2});
    const auto center = hud::resolve<640, 480>(space, {hud::Anchor::center, 0, 0});
    if (!right.valid() || right.tx != 472 || right.ty != 2 || right.sx * 512 != 1440) return 12;
    if (!center.valid() || center.tx != 240 || center.sy * 480 != 1080) return 13;
    if (hud::resolve<512, 384>({}, {hud::Anchor::left, 0, 0}).valid()) return 14;
    const auto span = ps2::source_geometry::HorizontalPlacement<512>{2048, 0.75f, 1}.canvas(0, 16);
    if (!span || span->left != 259 || span->width != 48 || span->logical_x != 1) return 15;

    int display{}, window{};
    ps2::WindowTarget target{ps2::WindowTarget::X11, &display, 7};
    const auto xlib = gpu::surface_descriptor(target);
    if (!xlib || xlib->kind != At1VkNativeSurfaceKind_Xlib || xlib->window != 7) return 7;
    target.kind = ps2::WindowTarget::Win32;
    if (gpu::surface_descriptor(target)) return 8;
    target.surface = &window;
    const auto win = gpu::surface_descriptor(target);
    if (!win || win->kind != At1VkNativeSurfaceKind_Win32 || win->surface != &window) return 9;
    target.kind = ps2::WindowTarget::Wayland;
    const auto wayland = gpu::surface_descriptor(target);
    if (!wayland || wayland->kind != At1VkNativeSurfaceKind_Wayland || wayland->display != &display) return 10;
    target.display = nullptr;
    if (gpu::surface_descriptor(target)) return 11;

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

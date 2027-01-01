#include "ps2/lzr.hpp"
#include "at1_display_resources.hpp"
#include "at1_surface_resources.hpp"
#include "at1_source_ram_view.hpp"
#include "at1/effect_wave.hpp"
#include "at1/hse_geometry.hpp"
#include <cassert>

int main() {
    // One literal followed by an overlapping distance-one reference.
    std::vector<std::uint8_t> in{'L','Z','R',0,4,0,0,0,3,0,0,0,6,0,0,0,0x30,9,0,0x15};
    const auto decoded=ps2::lzr::decode(in,6);
    assert(decoded==std::vector<std::uint8_t>(6,9));
    const auto rejects=[&](unsigned limit) {
        try { (void)ps2::lzr::decode(in,limit); } catch(const std::runtime_error &) { return true; }
        return false;
    };
    assert(rejects(5));
    in.back()=0x25;
    assert(rejects(6));
    std::array<std::uint8_t,8> bytes{};
    at1::source_ui::WritableSourceRamView view(bytes);
    view.store_u16(6,0x1234);
    assert(view.u16(6)==0x1234 && view.u16(7)==0xffff && !view.range(0,1));
    at1::display_resources::Owner owner;
    auto held=owner.initialize(42,1,{640,448},{640,448});
    owner.bind_texture_color(0,1);
    const auto saved=owner.snapshot();
    const auto prior=owner.turn(1,{});
    owner.restore(saved,2);
    const auto next=owner.turn(2,{});
    assert(next.serial>prior.serial && held->epoch==1 && next.resources->epoch==2);
    assert(next.present_color()==prior.draw_color() && next.present_color()==owner.texture_color(0));
    using namespace at1::effect_wave;
    std::array<Strip,2> strips{};
    assert(compose({8,8,2,0,0,8,8},{Axis::horizontal_bands,0,2,0},strips));
    assert(strips[0].y1==strips[1].y0 && strips[1].y1==8);
    assert(!compose({8,8,3,0,0,8,8},{Axis::horizontal_bands,0,2,0},strips));
    constexpr auto origin=at1::hse_geometry::origin_2d(-2,3,{32,16});
    static_assert(origin.x16==0 && origin.y16==64);
}

#include <at1/texture_sampling.hpp>

#include <cstdio>

using namespace at1::texture_sampling;

// Reference by scattering each source texel into its destination bin.
// Include one-pixel strips and the extra tap at each odd edge.
static bool check(unsigned width, unsigned height) {
    std::vector<std::uint32_t> pixels(width*height);
    std::uint32_t seed=1234567;
    for (auto &pixel : pixels) pixel=seed=1664525u*seed+1013904223u;

    RgbaMips chain(width,height,full_levels(width,height));
    std::vector<std::vector<std::uint32_t>> levels;
    if (!chain.generate(pixels,levels)) return false;
    for (const auto &level : levels) {
        const auto w=std::max(1u,width/2), h=std::max(1u,height/2);
        std::vector<std::array<unsigned,4>> sums(w*h);
        std::vector<unsigned> counts(w*h);
        for (unsigned y=0;y<height;++y) for (unsigned x=0;x<width;++x) {
            const auto i=std::min(y/2,h-1)*w+std::min(x/2,w-1);
            ++counts[i];
            for (unsigned c=0;c<4;++c)
                sums[i][c]+=(pixels[y*width+x]>>(8*c))&255u;
        }
        pixels.assign(w*h,0);
        for (unsigned i=0;i<w*h;++i) for (unsigned c=0;c<4;++c)
            pixels[i]|=((sums[i][c]+counts[i]/2)/counts[i])<<(8*c);
        if (pixels!=level) return false;
        width=w;
        height=h;
    }
    return width==1 && height==1;
}

int main() {
    // Halfway values round up once, with no carry between saturated lanes.
    constexpr std::array<std::uint32_t,4> tie{0xffffffffu,0xff00ff00u,0xff00ff00u,0xffffffffu};
    if (downsample(tie,2,2)!=std::vector<std::uint32_t>{0xff80ff80u}) return 1;
    for (unsigned h=1;h<=33;++h) for (unsigned w=1;w<=33;++w) {
        if (!check(w,h)) {
            std::fprintf(stderr,"RGBA mip mismatch for %ux%u\n",w,h);
            return 2;
        }
    }
    return 0;
}

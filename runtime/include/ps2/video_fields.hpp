#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <vector>

namespace ps2::native_video {

// Reconstruct one RGBA frame per field. A source key identifies the same
// lattice and pixel interpretation, including alpha, across adjacent fields.
// The producer separately validates the freshness of the underlying storage.
template<std::size_t Width,std::size_t Rows>
class MotionAdaptiveFields {
    using Color=std::uint32_t;
    static_assert(Width && Rows && Rows<=SIZE_MAX/sizeof(Color)/2/Width);
    struct Field {
        std::vector<Color> pixels;
        std::vector<std::uint8_t> moving;
    };
    static bool changed(Color a,Color b) {
        for(unsigned shift:{0,8,16})
            if(std::abs(int(a>>shift&255)-int(b>>shift&255))>10)return true;
        return false;
    }
public:
    struct Key {
        unsigned epoch;
        bool odd;
        std::uint64_t source;
        bool operator==(const Key &) const = default;
    };
private:
    std::array<Field,2> history_;
    Key last_{};
    unsigned count_{};

public:
    bool current(Key key) const { return count_ && last_==key; }

    template<class Read>
    void decode(Key key,Read read,std::vector<Color> &output) {
        const unsigned odd=key.odd;
        auto &now=history_[odd];
        const auto &prior=history_[1-odd];
        now.pixels.resize(Width*Rows);
        now.moving.resize(Width*Rows);
        output.resize(2*Width*Rows);
        const auto age=key.epoch==last_.epoch+1 && key.odd!=last_.odd && key.source==last_.source ? count_ : 0u;
        count_=0; // A failed reader cannot leave a partially updated field reusable.
        // Compare like parities. Stationary horizontal lines can differ
        // sharply from their vertical neighbours even on a static frame.
        for(std::size_t y=0;y<Rows;++y)for(std::size_t x=0;x<Width;++x) {
            const auto i=y*Width+x;
            const Color pixel=read(x,y);
            now.moving[i]=age<2 || changed(now.pixels[i],pixel);
            now.pixels[i]=pixel;
        }
        for(std::size_t y=0;y<Rows;++y) {
            const auto upper=(odd && y ? y-1 : y)*Width;
            const auto lower=(!odd && y+1<Rows ? y+1 : y)*Width;
            auto *dst=output.data()+(2*y+1-odd)*Width;
            std::copy_n(now.pixels.data()+y*Width,Width,output.data()+(2*y+odd)*Width);
            for(std::size_t x=0;x<Width;++x) {
                // Both parities must have a still comparison before weaving.
                // Otherwise interpolate each channel in the current field.
                const auto i=y*Width+x;
                if(age>=3 && !prior.moving[i] && !now.moving[upper+x] && !now.moving[lower+x])
                    dst[x]=prior.pixels[i];
                else {
                    const auto a=now.pixels[upper+x],b=now.pixels[lower+x];
                    dst[x]=(a&b)+(((a^b)&0xfefefefeu)>>1);
                }
            }
        }
        last_=key;
        count_=std::min(age+1,3u);
    }
};
} // namespace ps2::native_video

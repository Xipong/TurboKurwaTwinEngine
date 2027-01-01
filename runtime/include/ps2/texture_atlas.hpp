#pragma once
#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <vector>

namespace ps2::texture_atlas {

// Inclusive texel endpoints, with UV end at last+1 even on a reversed axis.
// A sprite supplies one diagonal, a strip two. Do not change their winding.
template<class UV>
std::optional<std::array<std::int32_t,4>> bounds(std::array<std::int32_t,4> cell,unsigned count,UV uv) {
    if(count!=2 && count!=4)return {};
    const auto [left,top,right,bottom]=cell;
    const float u=left,v=top,end_u=float(right)+1,end_v=float(bottom)+1;
    const auto diagonal=[&](const auto &a,const auto &b) {
        return ((a[0]==u && b[0]==end_u) || (a[0]==end_u && b[0]==u)) &&
               ((a[1]==v && b[1]==end_v) || (a[1]==end_v && b[1]==v));
    };
    const auto first=uv(0);
    if(!diagonal(first,uv(count-1)))return {};
    if(count==4) {
        const auto second=uv(1);
        if(!diagonal(second,uv(2)))return {};
        // A two-texel reversed axis collapses to a single UV. Otherwise
        // equal diagonals would admit a folded strip.
        if(u!=end_u && v!=end_v && (first[0]==second[0])==(first[1]==second[1]))return {};
    }
    return std::array{std::min(left,right),std::min(top,bottom),
                      std::max(left,right),std::max(top,bottom)};
}

// Retain nonzero row extents, including RGB under transparent pixels. Expand
// to the exact little-endian CT32 plane with a zero sampling border on demand.
class SparseRgba {
    unsigned width{},height{},scale{};
    struct Row { unsigned offset,size; }; // in bytes of the padded texture
    std::vector<Row> rows;
    std::vector<std::uint8_t> pixels;
public:
    unsigned texture_width() const { return width; }
    unsigned texture_height() const { return height; }
    unsigned raster_scale() const { return scale; }

    static SparseRgba prepare(unsigned columns,unsigned lines,unsigned scale,std::span<const std::uint32_t> rgba) {
        if(!scale || !columns || !lines || columns>1023/scale || lines>1023/scale)
            throw std::runtime_error("Invalid bordered GS texture extent");
        const auto w=columns*scale,h=lines*scale;
        if(rgba.size()!=w*h)throw std::runtime_error("Invalid RGBA texture payload");
        SparseRgba out;
        out.width=std::bit_ceil(w+1);out.height=std::bit_ceil(h+1);out.scale=scale;
        std::size_t bytes=0;
        out.rows.reserve(h);
        for(unsigned y=0;y<h;++y) {
            const auto row=rgba.subspan(y*w,w);
            const auto left=std::find_if(row.begin(),row.end(),[](auto p){return p!=0;});
            if(left==row.end())continue;
            const auto right=std::find_if(row.rbegin(),row.rend(),[](auto p){return p!=0;}).base();
            const auto offset=unsigned(left-row.begin());
            const auto size=unsigned(right-left)*4;
            out.rows.push_back({(y*out.width+offset)*4,size});bytes+=size;
        }
        out.pixels.resize(bytes);
        std::size_t offset=0;
        for(const auto &row:out.rows) {
            const auto y=row.offset/(out.width*4),x=row.offset/4%out.width;
            for(unsigned i=0;i<row.size/4;++i) {
                const auto color=rgba[y*w+x+i];
                for(unsigned c=0;c<4;++c)out.pixels[offset++]=std::uint8_t(color>>(c*8));
            }
        }
        return out;
    }
    std::vector<std::uint8_t> expand() const {
        std::vector<std::uint8_t> out(std::size_t(width)*height*4);
        std::size_t offset=0;
        for(const auto &row:rows) {
            std::copy_n(pixels.data()+offset,row.size,out.data()+row.offset);
            offset+=row.size;
        }
        return out;
    }
};

} // namespace ps2::texture_atlas

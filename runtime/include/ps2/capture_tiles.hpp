#pragma once
#include <algorithm>
#include <cstdint>
#include <span>

namespace ps2::capture_tiles {

// CaptureRgb shader ABI: one workgroup emits one 16x16 RGB24 tile. Physical
// source size and projection are independent of this fixed output grid.
inline constexpr unsigned width=640,height=448,tile=16;
inline constexpr unsigned band_height=2*tile;
inline constexpr unsigned pixel_bytes=3,tile_bytes=tile*tile*pixel_bytes,rgb_bytes=width*height*pixel_bytes;
inline constexpr unsigned columns=width/tile,rows=height/tile,tile_count=columns*rows;

// The capture and every visual reader of its guest grid use these exact
// integer texel coordinates, including sample zero at supersampled densities.
struct CaptureChart {
    unsigned physical_width{},physical_height{},scale{};
    float x_scale{};
    bool operator==(const CaptureChart &) const = default;
    unsigned sample_x(unsigned x) const {
        const float px=(float(x*scale)+.5f)/float(scale);
        const float projected=x_scale*px+.5f*(1.f-x_scale)*float(width);
        return std::min(unsigned(projected*float(physical_width)/float(width)),physical_width-1);
    }
    unsigned sample_y(unsigned y) const {
        const float py=(float(y*scale)+.5f)/float(scale);
        return std::min(unsigned(py*float(physical_height)/float(height)),physical_height-1);
    }
};

// A GPU receipt can travel with its mapped pixels. Consumers that only
// retain the raster never need to join that receipt.
struct CapturePixels {
    virtual ~CapturePixels()=default;
    virtual bool readable() const {return true;}
    virtual std::span<const std::uint8_t> read() const=0;
};
} // namespace ps2::capture_tiles

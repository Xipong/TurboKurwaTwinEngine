#pragma once

#include "native_readback.hpp"
#include <algorithm>
#include <cstring>
#include <mutex>
#include <vector>

namespace ps2::renderer::gpu {

struct AttachmentPixels {
    std::vector<std::uint32_t> color;
    std::vector<float> depth;
};

// Copy the requested physical region without resampling or changing depth.
// Only submission and device failure reporting belong to the queue owner.
class AttachmentReadback {
    using Submit=At1VkSubmissionIndex (*)(At1VkDevice,At1VkEncoder);
    Submit submit_;
    std::mutex mapping_;
    native_readback::Pool outputs_;

    native_readback::Buffer output(At1VkDevice device, std::uint64_t bytes) {
        std::lock_guard lock(mapping_);
        return outputs_.acquire(bytes, [device](std::uint64_t size) {
            return native_readback::Buffer(native_readback::allocate(device,size,At1VkBufferUsage_CopyDst));
        });
    }

public:
    explicit AttachmentReadback(Submit submit):submit_(submit) {
        if (!submit) throw std::invalid_argument("Missing native capture submitter");
    }
    AttachmentPixels read(At1VkDevice device, const std::atomic<bool> &failed, const At1VkLimits &limits,
                          unsigned width, unsigned height, At1VkTexture color, At1VkTexture depth,unsigned x=0,unsigned y=0) {
        static_assert(sizeof(float) == 4);
        const auto readable = [&](At1VkTexture texture, At1VkTextureFormat format) {
            return texture && at1VkTextureGetFormat(texture) == format &&
                   (at1VkTextureGetUsage(texture) & At1VkTextureUsage_CopySrc) &&
                   x <= at1VkTextureGetWidth(texture) && y <= at1VkTextureGetHeight(texture) &&
                   width <= at1VkTextureGetWidth(texture)-x && height <= at1VkTextureGetHeight(texture)-y;
        };
        const auto stride = (std::uint64_t{width} * 4 + 255) & ~std::uint64_t{255};
        constexpr std::uint64_t max_plane = 128ull << 20;
        const unsigned planes = depth ? 2 : 1;
        if (!(width && height && stride <= std::min(max_plane, limits.maxBufferSize / planes) / height &&
                readable(color, At1VkTextureFormat_RGBA8Unorm) &&
                (!depth || readable(depth, At1VkTextureFormat_Depth32Float))))
            throw std::runtime_error("Invalid native capture attachments");
        const auto plane = stride * height;
        const auto bytes = plane * planes;
        const auto buffer = output(device, bytes);
        std::unique_ptr<std::remove_pointer_t<At1VkEncoder>,decltype(&at1VkEncoderRelease)>
            encoder(at1VkBeginEncoding(device),at1VkEncoderRelease);
        if (!encoder) throw std::runtime_error("Cannot begin native capture");
        const At1VkExtent3D extent{width, height, 1};
        auto from = AT1_VK_TEXEL_COPY_TEXTURE_INFO_INIT;
        from.texture = color;
        from.origin = {x,y,0};
        auto to = AT1_VK_TEXEL_COPY_BUFFER_INFO_INIT;
        to.buffer = buffer.get();
        to.layout.bytesPerRow = static_cast<std::uint32_t>(stride);
        to.layout.rowsPerImage = height;
        at1VkEncoderCopyTextureToBuffer(encoder.get(), &from, &to, &extent);
        if (depth) {
            from.texture = depth;
            from.aspect = At1VkTextureAspect_DepthOnly;
            to.layout.offset = plane;
            at1VkEncoderCopyTextureToBuffer(encoder.get(), &from, &to, &extent);
        }
        native_readback::wait(device,submit_(device,encoder.get()),failed);
        native_readback::invalidate(buffer.get(),bytes);
        const auto *pixels=native_readback::pixels(buffer.get());
        const auto unpack = [&](auto &out, const std::uint8_t *src) {
            out.resize(std::size_t(width) * height);
            for (unsigned y = 0; y < height; ++y)
                std::memcpy(out.data() + std::size_t(y) * width, src + y * stride, width * 4);
        };
        AttachmentPixels result;
        unpack(result.color, pixels);
        if (depth) unpack(result.depth, pixels + plane);
        return result;
    }
};

} // namespace ps2::renderer::gpu

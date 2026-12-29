//! Translation of the renderer's compact descriptors into native Vulkan values.
use crate::ffi;
use ash::vk;

pub(crate) fn aspects(format: vk::Format) -> vk::ImageAspectFlags {
    match format {
        vk::Format::D16_UNORM | vk::Format::D32_SFLOAT => vk::ImageAspectFlags::DEPTH,
        vk::Format::D24_UNORM_S8_UINT | vk::Format::D32_SFLOAT_S8_UINT => {
            vk::ImageAspectFlags::DEPTH | vk::ImageAspectFlags::STENCIL
        }
        _ => vk::ImageAspectFlags::COLOR,
    }
}

pub(crate) fn unsigned_color(format: vk::Format) -> bool {
    matches!(format, vk::Format::R8_UINT | vk::Format::R16_UINT | vk::Format::R32_UINT |
        vk::Format::R8G8B8A8_UINT | vk::Format::R32G32_UINT | vk::Format::R32G32B32A32_UINT)
}

/// Width, height and byte size of one storage block. Depth/stencil copies select
/// their aspect separately; D32S8's depth plane is a four-byte float.
pub(crate) fn block_info(format: vk::Format) -> Option<(u32, u32, u32)> {
    Some(match format {
        vk::Format::BC1_RGBA_UNORM_BLOCK => (4, 4, 8),
        vk::Format::BC2_UNORM_BLOCK | vk::Format::BC3_UNORM_BLOCK => (4, 4, 16),
        vk::Format::R8_UNORM | vk::Format::R8_UINT => (1, 1, 1),
        vk::Format::R16_UINT
        | vk::Format::R16_SFLOAT
        | vk::Format::R8G8_UNORM
        | vk::Format::D16_UNORM => (1, 1, 2),
        vk::Format::R32G32_SFLOAT | vk::Format::R32G32_UINT | vk::Format::R16G16B16A16_SFLOAT => {
            (1, 1, 8)
        }
        vk::Format::R32G32B32A32_SFLOAT | vk::Format::R32G32B32A32_UINT => (1, 1, 16),
        vk::Format::R32_UINT | vk::Format::R32_SFLOAT
        | vk::Format::R8G8B8A8_UINT | vk::Format::R8G8B8A8_UNORM | vk::Format::R8G8B8A8_SRGB
        | vk::Format::B8G8R8A8_UNORM | vk::Format::B8G8R8A8_SRGB
        | vk::Format::D24_UNORM_S8_UINT | vk::Format::D32_SFLOAT
        | vk::Format::D32_SFLOAT_S8_UINT => (1, 1, 4),
        vk::Format::R32G32B32_SFLOAT => (1, 1, 12),
        _ => return None,
    })
}

pub(crate) fn compare(value: u32) -> vk::CompareOp {
    if value == ffi::At1VkCompareFunction_Undefined {
        vk::CompareOp::ALWAYS
    } else {
        vk::CompareOp::from_raw(value as i32)
    }
}

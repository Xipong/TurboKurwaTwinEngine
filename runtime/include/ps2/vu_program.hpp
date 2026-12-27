#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>

namespace ps2::vu {

// MPG can specify exactly which 512-byte microcode pages it replaced.
// Other writers (including savestate restore) invalidate the whole unit.
constexpr std::uint32_t code_page_mask(std::uint32_t offset, std::uint32_t size) {
    if (!size) return 0;
    const auto first = offset / 512u, last = (offset + size - 1) / 512u;
    return (UINT32_MAX >> (31u - last)) & (UINT32_MAX << first);
}

// Returns the dirty-page mask. The caller invalidates just this unit and
// only after the complete MPG has been received and committed.
inline std::uint32_t upload_program(std::uint8_t *code, std::uint32_t size,
                                    std::uint32_t cmd, const std::uint32_t *data) {
    const auto imm = cmd & 0xFFFFu, num = (cmd >> 16) & 0xFFu;
    const std::uint32_t count = num ? num : 256u;
    const std::uint32_t at = (imm * 8u) & (size - 1);
    const std::uint32_t bytes = count * 8u;
    const std::uint32_t head = std::min(bytes, size - at);
    const auto *src = reinterpret_cast<const std::uint8_t *>(data);
    // A MPG upload spans at most one wrap. Compare and copy whole
    // contiguous runs, avoiding a branch per instruction pair.
    const auto upload = [code](std::uint32_t offset, const std::uint8_t *in, std::uint32_t n) {
        std::uint32_t dirty=0;
        auto *dst=code+offset;
        if (std::memcmp(dst,in,n)==0) return dirty;
        // Changed uploads often include unchanged neighbouring
        // programs. Compare by page only on the mixed-page miss;
        // the common identical bulk upload already returned above.
        if((offset&511u)+n<=512u) {
            std::memcpy(dst,in,n);
            return code_page_mask(offset,n);
        }
        while(n) {
            const auto take=std::min(n,512u-(offset&511u));
            if(std::memcmp(dst,in,take)!=0) {
                std::memcpy(dst,in,take);
                dirty|=code_page_mask(offset,take);
            }
            dst+=take;in+=take;offset+=take;n-=take;
        }
        return dirty;
    };
    std::uint32_t pages = 0;
    const auto src_address = reinterpret_cast<std::uintptr_t>(src);
    const auto code_address = reinterpret_cast<std::uintptr_t>(code);
    if (src_address < code_address + size && code_address < src_address + bytes) [[unlikely]] {
        // Keep instruction order when an unusual DMA source aliases code.
        for (std::uint32_t i = 0; i < bytes; i += 8) {
            const auto dst = (at + i) & (size - 1);
            if (std::memcmp(code + dst, src + i, 8) == 0) continue;
            std::memmove(code + dst, src + i, 8);
            pages |= code_page_mask(dst, 8);
        }
    } else {
        pages|=upload(at,src,head);
        if(bytes!=head) pages|=upload(0,src+head,bytes-head);
    }
    return pages;
}

} // namespace ps2::vu

#pragma once

#include "iop/iop.hpp"
#include "iop/sif.hpp"
#include "ps2/memory.hpp"

#include <cstdint>
#include <cstring>

namespace file_rpc {
constexpr std::uint32_t kXor = 0xACACACACu;
constexpr std::uint32_t kArgs = 0x1E00200, kRecv = 0x1E00400, kList = 0x1E00000, kPacket = 0x1E00100;

// The open request can exceed 256 bytes. Writing the reply sentinel must
// not change the path at the end of the argument buffer.
static_assert(kArgs + 276 <= kRecv);

// A call from the EE to the endpoint `endpoint`, as the EE kernel sends it: the arguments' address (sceSifSetDma to the RPC receive
// address), then the call packet to the command buffer.
inline void ee_call(std::uint32_t endpoint, std::uint32_t method, std::uint32_t send_size,
                    std::uint32_t recv_size, std::uint32_t args = kArgs) {
    std::uint32_t packet[14] = {56, 0, 0x8000000Au, 0, 0, 0, 0, 0, method, send_size, kRecv, recv_size, 0, endpoint};
    std::memcpy(ps2::g_ram + kPacket, packet, sizeof packet);
    const std::uint32_t list[8] = {args, 0xDEADBEF0u, send_size, 0, kPacket, 0x0001E000u, sizeof packet, 0};
    std::memcpy(ps2::g_ram + kList, list, sizeof list);
    ps2::sif::set_dma(kList, 2);
}

constexpr std::uint32_t kSentinel = 0xFEEDFEEDu;

inline std::uint32_t call_word(std::uint32_t server, std::uint32_t method, const void *args,
                               std::uint32_t size, std::uint32_t reply_cycles) {
    std::memcpy(ps2::g_ram + kArgs, args, size);
    ps2::st32(kRecv, kSentinel);
    ee_call(server ^ kXor, method, size, sizeof(std::uint32_t));
    if (reply_cycles) ps2::iop::run(reply_cycles);
    return ps2::ld32(kRecv);
}
} // namespace file_rpc

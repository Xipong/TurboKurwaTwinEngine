#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

namespace ps2::sif {

constexpr std::uint32_t kRpcRecvAddr = 0xDEADBEF0u;
constexpr std::uint32_t kServerXor = 0xACACACACu;
constexpr std::uint32_t kCmdBuffer = 0x0001E000u;
constexpr std::uint32_t kCmdRend = 0x80000008u;
constexpr std::uint32_t kCmdSetSreg = 0x80000001u;
constexpr std::uint32_t kIopRpcPacketSize = 64u;
constexpr std::uint32_t kIopRpcPacketCount = 32u;

struct Header {
    std::uint32_t size_word, dest, cid, opt;
    std::uint32_t packet_size() const { return size_word & 0xFFu; }
};

struct Bind {
    Header header;
    std::uint32_t record_id, packet_addr, rpc_id, client_data, server;
};

struct Call {
    Header header;
    std::uint32_t record_id, packet_addr, rpc_id, client_data, rpc_number, send_size, recv, recv_size, recv_mode, server_data;
};

struct OtherData {
    Header header;
    std::uint32_t record_id, packet_addr, rpc_id, client_data, src, dst, size;
};

struct Rend {
    Header header;
    std::uint32_t record_id, packet_addr, rpc_id, client_data, command, server_data, buffer, cbuffer;
};

static_assert(sizeof(Bind) == 36 && sizeof(Call) == 56 && sizeof(OtherData) == 44 && sizeof(Rend) == 48);

struct Server {
    std::uint32_t sd = 0, sid = 0, func = 0, buf = 0, cfunc = 0, cbuf = 0, queue = 0;
};

struct Request {
    Call call;
    std::vector<std::uint8_t> data;
};

// SIF1 transfers include the final quadword. Use a wide intermediate so
// malformed packet sizes cannot wrap to an empty request before validation.
constexpr std::uint64_t quadword_bytes(std::uint32_t size) {
    return (std::uint64_t{size} + 15u) & ~std::uint64_t{15};
}

struct DmaTiming {
    std::uint32_t setup_cycles = 0, cycles_per_byte = 0;

    constexpr bool timed() const { return setup_cycles != 0 || cycles_per_byte != 0; }

    constexpr std::uint64_t completion(std::uint64_t last, std::uint64_t now, std::uint64_t bytes) const {
        if (!timed()) return 0;
        return std::max(last, now) + setup_cycles + cycles_per_byte * bytes;
    }
};

// The transfer id is returned after admission. Only the most recently
// submitted list is polled, even when it waits for an earlier list to drain.
constexpr int dma_status(std::uint32_t id, std::uint32_t next, std::uint64_t now, std::uint64_t done) {
    return id + 1 == next && now < done ? 0 : -1;
}

struct Timing {
    DmaTiming dma;
    std::uint32_t callback_cycles = 0;
    std::uint32_t reply_usec = 0;
    std::uint32_t boot_usec = 0;
    bool reschedule_on_wake = false;
};

// A queued request owns the bytes admitted at submission. Another DMA can
// reuse the buffer before the IOP runs, including the last quadword's padding.
inline bool restore_request(std::span<std::uint8_t> buffer, std::span<const std::uint8_t> data) {
    if (buffer.size() < data.size()) return false;
    if (!data.empty() && std::memcmp(buffer.data(), data.data(), data.size()) != 0)
        std::memcpy(buffer.data(), data.data(), data.size());
    return true;
}

}

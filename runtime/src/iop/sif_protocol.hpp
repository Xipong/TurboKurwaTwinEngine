#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string_view>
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

// ROM services accept both packet layouts. A pre-2.0 FILEIO in a
// replacement image can only receive the direct (synchronous) layout.
struct ModuleVersions {
    std::array<char, 4> loadfile{'3', '0', '0', '0'};
    bool async_fileio = true;
};

constexpr std::optional<ModuleVersions> module_versions(std::string_view image) {
    const auto version = [image](std::string_view tag) {
        const auto at = image.find(tag);
        if (at == image.npos) return std::string_view{};
        const auto digits = image.substr(at + tag.size(), 4);
        if (digits.size() != 4 || digits.find_first_not_of("0123456789") != digits.npos)
            return std::string_view{};
        return digits;
    };
    const auto loadfile = version("PsIIloadfile");
    if (loadfile.empty()) return std::nullopt;
    const auto fileio = version("PsIIfileio  ");
    ModuleVersions modules;
    for (std::size_t i = 0; i < loadfile.size(); ++i) modules.loadfile[i] = loadfile[i];
    modules.async_fileio = fileio.empty() || fileio >= "2000";
    return modules;
}

// A queued request owns the bytes admitted at submission. Another DMA can
// reuse the buffer before the IOP runs, including the last quadword's padding.
inline bool restore_request(std::span<std::uint8_t> buffer, std::span<const std::uint8_t> data) {
    if (buffer.size() < data.size()) return false;
    if (!data.empty() && std::memcmp(buffer.data(), data.data(), data.size()) != 0)
        std::memcpy(buffer.data(), data.data(), data.size());
    return true;
}

}

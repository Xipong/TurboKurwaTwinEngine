#pragma once

// Synthetic EE packets as sent by FILEIO clients. Method 255 registers the
// asynchronous reply buffer. Direct replies must not overwrite that buffer.
#include "file_rpc.hpp"

#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

namespace fileio {
namespace iop = ps2::iop;
namespace sif = ps2::sif;
using file_rpc::kSentinel;

inline int failed = 0;
inline void check(bool ok, const char *message) {
    if (!ok) { ++failed; std::printf("FAIL: %s\n", message); }
}

constexpr std::uint32_t kResult = 0x1E00800, kDest = 0x1E01000;
inline std::uint32_t word(std::uint32_t at) { return ps2::ld32(at); }
inline std::string dest_text(std::size_t n) { return std::string(reinterpret_cast<const char *>(ps2::g_ram + kDest), n); }

struct Packet {
    std::vector<std::uint8_t> bytes;
    explicit Packet(std::size_t size) : bytes(size, 0) {}
    Packet &u32(std::size_t at, std::uint32_t v) { std::memcpy(bytes.data() + at, &v, 4); return *this; }
    Packet &text(std::size_t at, const std::string &s) { std::memcpy(bytes.data() + at, s.c_str(), s.size()); return *this; }
};

template<std::size_t N>
inline void reboot_with_image(const char (&arg)[N]) {
    static_assert(N - 1 <= 104 - 24);
    constexpr std::uint32_t kReboot = 0x00120000, kRebootList = 0x00121000, kBootEnd = 0x40000;
    std::memset(ps2::g_ram + kReboot, 0, 104);
    ps2::st32(kReboot, 104); ps2::st32(kReboot + 8, 0x80000003u); ps2::st32(kReboot + 16, sizeof arg - 1);
    std::memcpy(ps2::g_ram + kReboot + 24, arg, sizeof arg - 1);
    sif::set_reg(0x80000000u, 0);
    const std::uint32_t to = sif::get_reg(0x80000000u);
    sif::set_reg(4, kBootEnd);
    ps2::st32(kRebootList, kReboot); ps2::st32(kRebootList + 4, to); ps2::st32(kRebootList + 8, 104); ps2::st32(kRebootList + 12, 0);
    sif::set_dma(kRebootList, 1);
    iop::run(4096);
}

struct Client {
    // A zero wait requires the reply during the DMA call itself.
    std::uint32_t reply_cycles;

    std::uint32_t ee_call(std::uint32_t method, const std::vector<std::uint8_t> &args) const {
        return file_rpc::call_word(0x80000001u, method, args.data(),
                                   static_cast<std::uint32_t>(args.size()), reply_cycles);
    }

    std::uint32_t register_buffer() const {
        return ee_call(255, Packet(16).u32(0, kResult).bytes);
    }

    // The newer layout (FILEIO 2.05): word 0 is the result buffer, the three words before the fields.
    std::uint32_t new_call(std::uint32_t method, const Packet &p) const {
        for (int i = 0; i < 12; ++i) ps2::st32(kResult + 4 * i, kSentinel);
        ee_call(method, p.bytes);
        return word(kResult + 16);   // the answer after the 16-byte header
    }
    bool result_untouched() const { return word(kResult + 16) == kSentinel; }

    void async_rom(std::string_view romver) const {
        std::uint32_t fd = new_call(0, Packet(276).u32(0, kResult).u32(12, 1).text(20, "rom0:ROMVER"));
        check(fd >= 3 && fd < 64, "newer layout: open rom0:ROMVER gives a descriptor");
        check(word(kResult + 4) == 0, "newer layout: the answer names the open call");
        std::memset(ps2::g_ram + kDest, 0, 32);
        check(new_call(2, Packet(24).u32(0, kResult).u32(12, fd).u32(16, kDest).u32(20, 8)) == 8, "newer layout: read of 8 bytes");
        check(dest_text(8) == romver, "newer layout: ROMVER reads back");
        check(new_call(4, Packet(24).u32(0, kResult).u32(12, fd).u32(16, 4).u32(20, 0)) == 4, "newer layout: lseek");
        check(new_call(1, Packet(16).u32(0, kResult).u32(12, fd)) == 0, "newer layout: close");
        check(new_call(0, Packet(276).u32(0, kResult).u32(12, 1).text(20, "rom0:NOSUCH")) == 0xFFFFFFFEu, "newer layout: a missing file is -2");
        const char hello[] = "";
        std::memcpy(ps2::g_ram + kDest, hello, 1);
        check(new_call(3, Packet(24).u32(0, kResult).u32(12, 5).u32(16, kDest).u32(20, 7)) == 7, "newer layout: write returns the size");
        check(new_call(12, Packet(272).u32(0, kResult).u32(12, kDest).text(16, "cdrom0:\\NOSUCH")) == 0xFFFFFFFEu, "newer layout: stat of a missing file");
    }

    void direct_rom(std::string_view romver) const {
        for (int i = 0; i < 12; ++i) ps2::st32(kResult + 4 * i, kSentinel);
        auto fd = ee_call(0, Packet(260).u32(0, 1).text(4, "rom0:ROMVER").bytes);
        check(fd >= 3 && fd < 64, "old layout: open rom0:ROMVER gives a descriptor (this failed with -2 before)");
        check(result_untouched(), "old layout: nothing is written to the newer protocol's buffer");
        std::memset(ps2::g_ram + kDest, 0, 32);
        check(ee_call(2, Packet(16).u32(0, fd).u32(4, kDest).u32(8, 8).bytes) == 8, "old layout: read of 8 bytes");
        check(dest_text(8) == romver, "old layout: ROMVER reads back");
        check(ee_call(4, Packet(12).u32(0, fd).u32(4, 0).u32(8, 2).bytes) == 15, "old layout: lseek to the end gives the size");
        check(ee_call(1, Packet(4).u32(0, fd).bytes) == 0, "old layout: close");
        check(ee_call(1, Packet(4).u32(0, fd).bytes) == 0xFFFFFFF7u, "old layout: a second close is -9");
        check(ee_call(3, Packet(28).u32(0, 1).u32(4, kDest).u32(8, 3).bytes) == 3, "old layout: write returns the size");
        check(ee_call(0, Packet(260).u32(0, 1).text(4, "cdrom0:\\A\\B\\C\\D\\E\\FILE.BIN;1").bytes) == 0xFFFFFFFEu, "old layout: a long name is read from +4 too");
        check(ee_call(12, Packet(260).u32(0, kDest).text(4, "cdrom0:\\NOSUCH").bytes) == 0xFFFFFFFEu, "old layout: stat of a missing file");
        check(result_untouched(), "old layout: still nothing in the newer protocol's buffer");
    }

    void direct_disc(std::string_view romver) const {
        auto fd = ee_call(0, Packet(260).u32(0, 1).text(4, "rom0:ROMVER").bytes);
        std::memset(ps2::g_ram + kDest, 0, 32);
        check(ee_call(2, Packet(16).u32(0, fd).u32(4, kDest).u32(8, 8).bytes) == 8, "old layout: region read");
        check(dest_text(8) == romver, "the region letter of ROMVER follows the disc ID");
        check(ee_call(1, Packet(4).u32(0, fd).bytes) == 0, "old layout: close");
        fd = ee_call(0, Packet(260).u32(0, 1).text(4, "cdrom0:\\SYSTEM.CNF;1").bytes);
        check(fd >= 3 && fd < 64, "old layout: a long disc path opens");
        std::memset(ps2::g_ram + kDest, 0, 32);
        check(ee_call(2, Packet(16).u32(0, fd).u32(4, kDest).u32(8, 5).bytes) == 5, "old layout: read from the disc");
        check(dest_text(5) == "BOOT2", "old layout: the disc file's bytes arrive");
        check(ee_call(1, Packet(4).u32(0, fd).bytes) == 0, "old layout: close");
    }

    void async_disc() const {
        auto fd = new_call(0, Packet(276).u32(0, kResult).u32(12, 1).text(20, "cdrom0:\\SYSTEM.CNF;1"));
        check(fd >= 3 && fd < 64, "the same file opens");
        std::memset(ps2::g_ram + kDest, 0, 32);
        check(new_call(2, Packet(24).u32(0, kResult).u32(12, fd).u32(16, kDest).u32(20, 5)) == 5,
              "disc file read returns its byte count");
        check(dest_text(5) == "BOOT2", "disc file payload reaches EE RAM");
        check(new_call(1, Packet(16).u32(0, kResult).u32(12, fd)) == 0, "newer layout closes the disc file");
    }
};

inline int result(const char *suite) {
    std::printf("%s: %d failed\n", suite, failed);
    return failed ? 1 : 0;
}
} // namespace fileio

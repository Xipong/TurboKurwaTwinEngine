#pragma once

// A scratchpad transfer list at 0x700031C0 must not alias zero-filled
// main RAM at 0x31C0. A zero-length transfer there would request a reset.
#include "iop/kernel.hpp"
#include "iop/sif.hpp"
#include "ps2/memory.hpp"
#include "ps2/state.hpp"

#include <cstdio>
#include <cstring>

namespace {
namespace iop = ps2::iop;
namespace sif = ps2::sif;

int failed = 0;
void check(bool ok, const char *message) {
    if (!ok) { ++failed; std::fprintf(stderr, "FAIL: %s\n", message); }
}

constexpr std::uint32_t kRamPacket = 0x00120000, kRamList = 0x00121000;  // main RAM: a command packet, a transfer list
constexpr std::uint32_t kSprPacket = 0x70000200, kSprList = 0x700031C0;  // scratchpad: the same two things

void send(std::uint32_t list, std::uint32_t packet, std::uint32_t size) {
    ps2::st32(list, packet);
    ps2::st32(list + 4, sif::get_reg(2));
    ps2::st32(list + 8, size);
    ps2::st32(list + 12, 0x44);
    check(sif::set_dma(list, 1) != 0, "sceSifSetDma takes the transfer list");
}

void check_command(std::uint32_t list, std::uint32_t packet, std::uint32_t cid) {
    const auto before = sif::unhandled_commands(cid);
    ps2::st32(packet, 16u);
    ps2::st32(packet + 4, 0);
    ps2::st32(packet + 8, cid);
    ps2::st32(packet + 12, 0);
    send(list, packet, 16);
    check(sif::unhandled_commands(cid) == before + 1, "the command reaches the IOP exactly once");
}

void check_replies(unsigned reply_wait_cycles) {
    constexpr auto receive = 0x00123000u, result = 0x00122000u, heap = 0x80000003u;
    ps2::st32(kRamPacket, 32);
    ps2::st32(kRamPacket + 8, 0x80000002u);
    ps2::st32(kRamPacket + 16, receive);
    send(kRamList, kRamPacket, 32);

    const auto request = [](std::uint32_t list, std::uint32_t packet, std::uint32_t server, std::uint32_t id) {
        const std::uint32_t data[] = {56, 0, 0x8000000Au, 0, 0, 0, id, 0, 5, 0, result, 4, 0, server ^ 0xACACACACu};
        for (unsigned i = 0; i < 14; ++i) ps2::st32(packet + i * 4, data[i]);
        ps2::st32(result, 0);
        send(list, packet, sizeof data);
    };

    // sceSifQueryMemSize writes the result immediately. Only RPC_END can be delayed.
    request(kSprList, kRamPacket, heap, 1);
    check(ps2::ld32(result) == iop::kRamSize, "heap query with scratchpad list");
    if (reply_wait_cycles) {
        check(!ps2::ld32(receive + 8), "heap result is available before the timed RPC_END");
        iop::run(reply_wait_cycles);
    }
    check(ps2::ld32(receive + 8) == 0x80000008u && ps2::ld32(receive + 24) == 1, "first reply reached SIF0");
    request(kRamList, kSprPacket, heap, 2);
    check(ps2::ld32(result) == iop::kRamSize, "heap query with scratchpad packet");
    if (reply_wait_cycles) iop::run(reply_wait_cycles);
    check(ps2::ld32(receive + 24) == 1, "an unread reply cannot be overwritten");
    request(kSprList, kSprPacket, heap, 3);
    check(ps2::ld32(result) == iop::kRamSize, "heap query with both packet and list in scratchpad");
    if (reply_wait_cycles) iop::run(reply_wait_cycles);
    check(ps2::ld32(receive + 24) == 1, "later replies still wait for acknowledgement");

    ps2::state::Writer saved;
    saved.set_version(ps2::state::current_version);
    sif::state(saved);
    sif::packet_processed();
    check(ps2::ld32(receive + 24) == 2, "SIF0 acknowledgement releases the next reply");
    sif::packet_processed();
    check(ps2::ld32(receive + 24) == 3, "SIF0 drains the queue in order");
    sif::packet_processed();

    ps2::state::Reader restored(saved.out.data(), saved.out.size());
    restored.set_version(ps2::state::current_version);
    sif::state(restored);
    restored.require_end();
    sif::packet_processed();
    check(ps2::ld32(receive + 24) == 2, "SIF0 acknowledgement releases the restored queued reply");
    sif::packet_processed();
    check(ps2::ld32(receive + 24) == 3, "the restored queue retains its order");
    sif::packet_processed();

    constexpr auto inline_server = 0x80007777u;
    sif::register_hle_server(inline_server, [](auto, auto, auto, auto, auto) {
        sif::complete_call(inline_server);
        return true;
    });
    request(kSprList, kSprPacket, inline_server, 4);
    check(ps2::ld32(receive + 24) == 4, "server completed during invocation");
    sif::packet_processed();
    ps2::st32(receive + 24, 0);
    iop::run(32000);
    check(!ps2::ld32(receive + 24), "inline completion cannot queue a duplicate timed reply");
}

int run_sif_spr_dma(unsigned reply_wait_cycles) {
    iop::reset();
    iop::run(8192);

    // Bytes that main RAM holds at the scratchpad offsets (what the old mask read): zeros, so the old code saw a transfer to address 0.
    std::memset(ps2::g_ram + (kSprList & 0x3FFFu), 0, 16);
    std::memset(ps2::g_ram + (kSprPacket & 0x3FFFu), 0, 56);

    check_command(kSprList, kRamPacket, 7);
    check_command(kRamList, kSprPacket, 9);
    check_command(kSprList, kSprPacket, 11);
    check_replies(reply_wait_cycles);
    iop::run(8192);
    if (failed) { std::fprintf(stderr, "%d check(s) failed\n", failed); return 1; }
    std::puts("sif scratchpad transfers: all checks passed");
    return 0;
}

} // namespace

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
    const auto id = sif::set_dma(list, 1);
    check(id != 0, "sceSifSetDma takes the transfer list");
    check(sif::dma_stat(id) == -1, "an admitted transfer has already completed");
}

void check_list_completion() {
    constexpr auto dst = 0x30000u;
    std::memset(ps2::g_ram + kRamPacket, 0x5A, 32);
    std::memset(iop::g_ram + dst, 0xCD, 33);
    ps2::st32(kRamList, kRamPacket);
    ps2::st32(kRamList + 4, dst);
    ps2::st32(kRamList + 8, 17);
    ps2::st32(kRamList + 12, 0);
    const auto start = iop::kernel::now();
    const auto first = sif::set_dma(kRamList, 1);
    check(first && sif::dma_stat(first) == -1, "17 bytes complete at submission");
    check(iop::g_ram[dst + 31] == 0x5A && iop::g_ram[dst + 32] == 0xCD, "exact final quadword");
    ps2::st32(kRamList + 8, 0);
    ps2::st32(kRamPacket, 0);
    const auto empty = sif::set_dma(kRamList, 1);
    check(empty == first + 1 && sif::dma_stat(empty) == -1 && sif::dma_stat(first) == -1,
          "an empty list has its own completed ID and leaves its predecessor complete");
    check(iop::g_ram[dst] == 0x5A && iop::kernel::now() == start, "no spurious copy or virtual wait");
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

void check_replies() {
    constexpr auto receive = 0x00123000u, result = 0x00122000u, heap = 0x80000003u;
    std::memset(ps2::g_ram + kRamPacket, 0, 32);
    ps2::st32(kRamPacket, 32);
    ps2::st32(kRamPacket + 8, 0x80000002u);
    ps2::st32(kRamPacket + 16, receive);
    send(kRamList, kRamPacket, 32);

    const auto request = [](std::uint32_t list, std::uint32_t packet, std::uint32_t server, std::uint32_t id,
                            std::uint32_t client = 0, std::uint32_t method = 5) {
        const std::uint32_t data[] = {56, 0, 0x8000000Au, 0, 0, 0, id, client, method, 0, result, 4, 0, server ^ 0xACACACACu};
        for (unsigned i = 0; i < 14; ++i) ps2::st32(packet + i * 4, data[i]);
        ps2::st32(result, 0);
        send(list, packet, sizeof data);
    };

    // The heap service publishes its result and RPC_END in the same submission.
    request(kSprList, kRamPacket, heap, 1);
    check(ps2::ld32(result) == iop::kRamSize, "heap query with scratchpad list");
    check(ps2::ld32(receive + 8) == 0x80000008u && ps2::ld32(receive + 24) == 1, "first reply reached SIF0");
    request(kRamList, kSprPacket, heap, 2);
    check(ps2::ld32(result) == iop::kRamSize, "heap query with scratchpad packet");
    check(ps2::ld32(receive + 24) == 1, "an unread reply cannot be overwritten");
    request(kSprList, kSprPacket, heap, 3);
    check(ps2::ld32(result) == iop::kRamSize, "heap query with both packet and list in scratchpad");
    check(ps2::ld32(receive + 24) == 1, "later replies still wait for acknowledgement");

    ps2::state::Writer saved;
    sif::state(saved);
    sif::packet_processed();
    check(ps2::ld32(receive + 24) == 2, "SIF0 acknowledgement releases the next reply");
    sif::packet_processed();
    check(ps2::ld32(receive + 24) == 3, "SIF0 drains the queue in order");
    sif::packet_processed();

    ps2::state::Reader restored(saved.out.data(), saved.out.size());
    sif::state(restored);
    restored.require_end();
    sif::packet_processed();
    check(ps2::ld32(receive + 24) == 2, "SIF0 acknowledgement releases the restored queued reply");
    sif::packet_processed();
    check(ps2::ld32(receive + 24) == 3, "the restored queue retains its order");
    sif::packet_processed();

    constexpr auto inline_server = 0x80007777u;
    sif::register_hle_server(inline_server, [](auto, auto, auto, auto, auto, auto rpc) {
        sif::complete_call(rpc);
        return true;
    });
    request(kSprList, kSprPacket, inline_server, 4);
    check(ps2::ld32(receive + 24) == 4, "server completed during invocation");
    sif::packet_processed();
    ps2::st32(receive + 24, 0);
    iop::run(32000);
    check(!ps2::ld32(receive + 24), "inline completion cannot queue a duplicate reply");

    // Same SID, same client-supplied rpc_id. An immediate status query
    // overtakes a read, then two deferred reads finish in reverse order.
    constexpr auto server = 0x80007778u, first = 0x140000u, second = 0x140100u;
    const auto bind = [](std::uint32_t client) {
        const std::uint32_t data[] = {36, 0, 0x80000009u, 0, 0, 0, 7, client, server};
        ps2::copy_to_ram(kRamPacket, data, sizeof data);
        send(kRamList, kRamPacket, sizeof data);
    };
    bind(first);
    bind(second);
    ps2::state::Writer waiting;
    sif::state(waiting);
    ps2::state::Reader restore_binds(waiting.out.data(), waiting.out.size());
    sif::state(restore_binds);
    restore_binds.require_end();
    check(!ps2::ld32(receive + 24), "both clients wait for registration");

    static std::uint32_t last;
    sif::register_hle_server(server, [](auto method, auto, auto, auto, auto, auto rpc) {
        last = rpc;
        return method == 9;
    });
    const auto expect = [](std::uint32_t client) {
        check(ps2::ld32(receive + 8) == 0x80000008u && ps2::ld32(receive + 24) == 7 &&
              ps2::ld32(receive + 28) == client, "RPC_END reaches its own client");
        ps2::st32(receive + 24, 0);
        sif::packet_processed();
    };
    for (const auto client : {first, second}) {
        check(ps2::ld32(receive + 32) == 0x80000009u && ps2::ld32(receive + 36) == (server ^ 0xACACACACu),
              "registration replies to each pending bind");
        expect(client);
    }
    request(kRamList, kRamPacket, server, 7, first, 1);
    const auto a = last;
    request(kRamList, kRamPacket, server, 7, second, 9);
    expect(second);
    ps2::state::Writer pending;
    sif::state(pending);
    sif::complete_call(a);
    expect(first);
    request(kRamList, kRamPacket, server, 7, second, 1);
    const auto b = last;
    check(a && b && a != b, "deferred calls have distinct handles");

    ps2::state::Reader rewind(pending.out.data(), pending.out.size());
    sif::state(rewind);
    rewind.require_end();
    sif::complete_call(b);
    request(kRamList, kRamPacket, server, 7, second, 1);
    check(last == b && !ps2::ld32(receive + 24), "restore drops later calls and resumes handle allocation");
    sif::complete_call(b);
    expect(second);
    sif::complete_call(b);
    sif::complete_call(a);
    expect(first);
    check(!ps2::ld32(receive + 24), "deferred completion replies exactly once");

    request(kRamList, kRamPacket, server, 7, first, 1);
    iop::soft_reset();
    ps2::state::Writer reset, after;
    sif::state(reset);
    sif::complete_call(last);
    sif::state(after);
    check(reset.out == after.out, "IOP reboot discards pending replies");
}

} // namespace

int main() {
    iop::reset();
    iop::run(8192);

    // Bytes that main RAM holds at the scratchpad offsets (what the old mask read): zeros, so the old code saw a transfer to address 0.
    std::memset(ps2::g_ram + (kSprList & 0x3FFFu), 0, 16);
    std::memset(ps2::g_ram + (kSprPacket & 0x3FFFu), 0, 56);

    check_command(kSprList, kRamPacket, 7);
    check_command(kRamList, kSprPacket, 9);
    check_command(kSprList, kSprPacket, 11);
    check_list_completion();
    check_replies();
    iop::run(8192);
    if (failed) { std::fprintf(stderr, "%d check(s) failed\n", failed); return 1; }
    std::puts("sif scratchpad transfers: all checks passed");
    return 0;
}

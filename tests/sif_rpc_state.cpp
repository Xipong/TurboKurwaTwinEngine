// Exercise a guest-owned RPC loop through the actual IOP imports and SIF DMA.
// The queued, claimed, executing and completed phases have distinct owners.
#include "iop/kernel.hpp"
#include "iop/sif.hpp"
#include "iop/sif_protocol.hpp"
#include "ps2/memory.hpp"
#include "ps2/state.hpp"

#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace {
namespace iop = ps2::iop;
namespace kernel = ps2::iop::kernel;
namespace sif = ps2::sif;
using Bytes = std::vector<std::uint8_t>;

constexpr unsigned server = 0x30000, queue = 0x30100, function = 0x30200, buffer = 0x30300;
constexpr unsigned packet = 0x120000, list = 0x120100, answer = 0x120200;

void check(bool ok, const char *why) {
    if (!ok) throw std::runtime_error(why);
}

void invoke(iop::Cpu &cpu, unsigned ordinal) {
    iop::call_hle(cpu, kernel::def("sifcmd", ordinal, nullptr, nullptr));
}

Bytes save() {
    ps2::state::Writer writer;
    sif::state(writer);
    kernel::state(writer);  // the running thread owns the reply handle
    return std::move(writer.out);
}

void restore(const Bytes &saved) {
    ps2::state::Reader reader(saved.data(), saved.size());
    sif::state(reader);
    kernel::state(reader);
    reader.require_end();
}

// Exercise the IOP client imports with real EE RPC_END packets. Releasing
// a wait leaves its packet in flight while the thread can issue another RPC.
void check_client_waits(int tid) {
    constexpr unsigned a = 0x32000, b = 0x32100, stack = 0x32200;
    constexpr unsigned bind = 0x80000009u, call = 0x8000000au;
    const auto issue = [tid](unsigned client, unsigned command, unsigned mode = 0) {
        iop::Cpu cpu = kernel::thread(tid)->context;
        cpu.r[4] = client;
        cpu.r[5] = 42;
        cpu.r[6] = mode;
        cpu.r[7] = 0;
        cpu.r[29] = stack;
        for (unsigned i = 4; i <= 8; ++i) iop::set_ram32(stack + 4 * i, 0);
        invoke(cpu, command == bind ? 15 : 16);
        return cpu.r[2];
    };
    const auto reply = [](unsigned client, unsigned command, unsigned rpc, unsigned address = 0, unsigned sd = 0) {
        const sif::Rend end{{sizeof(sif::Rend), 0, sif::kCmdRend, 0}, 0, address, rpc, client, command, sd, 0x124000, 0};
        ps2::copy_to_ram(packet, &end, sizeof end);
        const unsigned transfer[]{packet, sif::get_reg(2), sizeof end, 0x44};
        ps2::copy_to_ram(list, transfer, sizeof transfer);
        sif::set_dma(list, 1);
    };
    const auto waiting = [tid] { return kernel::thread(tid)->waiting(kernel::kWaitRpc); };
    const auto release = [tid](unsigned ordinal) {
        iop::Cpu cpu{};
        cpu.r[4] = tid;
        iop::call_hle(cpu, kernel::def("thbase", ordinal, nullptr, nullptr));
        check(cpu.r[2] == 0 && kernel::thread(tid)->context.r[2] == static_cast<unsigned>(-418), "RPC wait not released");
        iop::run(16 * iop::kClockDivider);
        check(kernel::current() == kernel::thread(tid), "released thread not running");
    };

    check(!issue(a, call) && waiting(), "first blocking call");
    const auto old = iop::ram32(a + 4), reserved = iop::ram32(a);
    release(18);
    check(issue(a, bind) != 0 && iop::ram32(a) == reserved, "released RPC must retain its packet");
    check(!issue(b, call) && waiting(), "same thread waits on another client");
    const auto active = iop::ram32(b);
    restore(save());
    reply(a, call, old);
    check(waiting() && !iop::ram32(a) && iop::ram32(b) == active, "late reply woke a reused tid");
    reply(b, call, old, active);
    check(waiting() && iop::ram32(b) == active, "stale RPC ID consumed a newer packet");
    reply(b, call, 0);
    check(!waiting() && !iop::ram32(b), "SDK CALL response without packet address or ID was lost");
    iop::run(16 * iop::kClockDivider);

    check(!issue(a, bind) && waiting(), "blocking bind");
    const auto failed = iop::ram32(a + 4);
    reply(a, bind, failed, iop::ram32(a));
    check(waiting(), "bind did not wait for retry");
    release(19);
    check(!issue(a, bind) && waiting(), "new bind on the same client and SID");
    const auto fresh = iop::ram32(a), rpc = iop::ram32(a + 4);
    iop::run((kernel::usec_to_cycles(1000) + 1) * iop::kClockDivider);
    check(iop::ram32(a) == fresh && iop::ram32(a + 4) == rpc, "old retry reissued a new bind");
    reply(a, bind, failed, fresh, 0x1111);
    check(waiting() && !iop::ram32(a + 36) && !iop::ram32(a + 20), "stale bind overwrote the new endpoint");
    reply(a, bind, 0, fresh, 0x2222);
    check(!waiting() && iop::ram32(a + 36) == 0x2222, "fresh bind lost");
    iop::run(16 * iop::kClockDivider);

    check(!issue(a, bind, 1) && !waiting(), "NOWAIT bind blocked");
    check(!issue(b, call) && waiting(), "blocking call alongside NOWAIT");
    reply(a, bind, 0, iop::ram32(a), 0x3333);
    check(waiting() && iop::ram32(a + 36) == 0x3333, "NOWAIT bind failed or woke a different wait");
    reply(b, call, iop::ram32(b + 4));
    check(!waiting() && !iop::ram32(b), "later blocking call did not complete");
}

void submit() {
    sif::Call call{};
    call.header = {sizeof(call), 0, 0x8000000a, 0};
    call.server_data = server;
    call.rpc_number = 42;
    call.send_size = 4;
    call.recv = answer;
    call.recv_size = 4;
    ps2::copy_to_ram(packet, &call, sizeof(call));
    const unsigned transfer[]{packet, sif::get_reg(2), sizeof(call), 0x44};
    ps2::copy_to_ram(list, transfer, sizeof(transfer));
    iop::set_ram32(buffer, 0x11223344);
    sif::set_dma(list, 1);
    iop::set_ram32(buffer, 0);
}

unsigned take() {
    iop::Cpu cpu{};
    cpu.r[4] = queue;
    invoke(cpu, 20);
    return cpu.r[2];
}

iop::Cpu execute(unsigned handle, unsigned caller) {
    iop::Cpu cpu{};
    cpu.r[4] = handle;
    cpu.r[31] = caller;
    iop::set_ram32(buffer, 0);
    invoke(cpu, 21);
    check(cpu.pc == function && cpu.r[4] == 42 && cpu.r[5] == buffer, "request lost before execution");
    check(iop::ram32(buffer) == 0x11223344, "server did not receive the claimed bytes");
    return cpu;
}

void finish(iop::Cpu cpu, unsigned caller) {
    ps2::st32(answer, 0);
    cpu.r[2] = buffer;
    const auto stub = iop::ram32(cpu.r[31]);
    check(stub >> 26 == iop::kHleOpcode, "missing RPC completion stub");
    iop::call_hle(cpu, stub & 0x03ffffff);
    check(cpu.pc == caller && cpu.npc == caller + 4, "wrong return address after restore");
    check(ps2::ld32(answer) == 0x11223344, "reply lost after restore");
}
}

int main() try {
    iop::reset();
    constexpr unsigned entry = 0x20000, caller = 0x20100;
    iop::set_ram32(entry, 0x08000000 | (entry >> 2));
    iop::set_ram32(entry + 4, 0);
    const int id = kernel::create_thread(entry, 0x400, 8, 0, 0, 0);
    kernel::start_thread(id, 0);
    iop::run(16 * iop::kClockDivider);
    check(kernel::current() && kernel::current()->id == id, "no running server thread");

    iop::Cpu cpu{};
    cpu.r[4] = server;
    cpu.r[5] = 0x1234;
    cpu.r[6] = function;
    cpu.r[7] = buffer;
    cpu.r[29] = 0x30400;
    iop::set_ram32(cpu.r[29] + 24, queue);
    invoke(cpu, 17);
    submit();
    const auto queued = save();
    check(queued.size() >= 8 && std::memcmp(queued.data(), "sif\0\0\0\0", 8) == 0, "missing SIF section tag");
    const auto handle = take();
    check(handle != 0, "no request to claim");
    const auto claimed = save();
    finish(execute(handle, caller), caller);

    restore(claimed);
    check(take() == 0, "claimed request was also queued");
    const auto running = execute(handle, caller);
    const auto active = save();
    finish(running, caller);
    const auto completed = save();
    submit();
    const auto next = take();
    check(next && next != handle, "handle did not advance");
    execute(next, caller + 0x80);
    restore(active);
    finish(running, caller);
    check(save() == completed, "completion left stale RPC state");
    restore(completed);
    submit();
    check(take() == next, "completed state lost the next handle");
    restore(queued);
    check(save() == queued && take() == handle, "ordinary state inherited a later request");
    check_client_waits(id);
    std::puts("PASS SIF manual RPC checkpoints");
} catch (const std::exception &error) {
    std::fprintf(stderr, "FAIL: %s\n", error.what());
    return 1;
}

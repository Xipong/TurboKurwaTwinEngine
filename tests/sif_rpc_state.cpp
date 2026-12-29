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
    std::puts("PASS SIF manual RPC checkpoints");
} catch (const std::exception &error) {
    std::fprintf(stderr, "FAIL: %s\n", error.what());
    return 1;
}

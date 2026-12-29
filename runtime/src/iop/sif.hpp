#pragma once

#include <cstdint>

namespace ps2::state {
class Stream;
}

namespace ps2::sif {

void state(ps2::state::Stream &s);

// rpc is a nonzero, per-invocation reply handle. Return true to finish
// now, or retain it and call complete_call(rpc) when the operation finishes.
using HleServer = bool (*)(std::uint32_t method, std::uint32_t args, std::uint32_t args_size,
                           std::uint32_t ret, std::uint32_t ret_size, std::uint32_t rpc);

void reset();
std::uint32_t get_reg(std::uint32_t reg);
void set_reg(std::uint32_t reg, std::uint32_t value);
std::uint32_t set_dma(std::uint32_t transfers, std::uint32_t count);
int dma_stat(std::uint32_t id);
void packet_processed();
// ReleaseWaitThread cancels a wait, not a transfer already sent to the EE.
void unlink_waiter(int tid);
void pump();
void dump();
bool guest_server_ready(std::uint32_t sid);
std::uint64_t unhandled_commands(std::uint32_t cid);

void register_hle_server(std::uint32_t id, HleServer server);
void complete_call(std::uint32_t rpc);

}

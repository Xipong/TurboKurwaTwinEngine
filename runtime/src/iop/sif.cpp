#include "iop/sif.hpp"
#include "iop/sif_protocol.hpp"
#include "ee/kernel.hpp"
#include "ee/hw.hpp"
#include "iop/iop.hpp"
#include "iop/io.hpp"
#include "iop/kernel.hpp"
#include "ps2/disc.hpp"
#include "ps2/memory.hpp"
#include "ps2/system.hpp"

#include "ps2/state.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <deque>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <map>
#include <set>
#include <span>
#include <utility>
#include <vector>

namespace ps2::sif {

namespace {

// A copy between the two memories with a size the game chose, cut so it neither reads nor writes past either one (EE 32 MiB at
// `ee`, IOP 2 MiB at `iop_address`). Real games never reach the end, so for them the size comes back unchanged.
std::uint32_t fit_copy(const char *what, std::uint32_t ee, std::uint32_t iop_address, std::uint64_t size) {
    const std::uint64_t room = std::min<std::uint64_t>(kRamSize - (ee & (kRamSize - 1)),
                                                       iop::kRamSize - iop::ram_offset(iop_address));
    if (size <= room) return static_cast<std::uint32_t>(size);
    iop::bad_span(what, ee, size, "cut to fit");
    return static_cast<std::uint32_t>(room);
}

// The same for a copy into EE memory only (a file read the EE asked for): cut at the end of the 32 MiB.
std::uint32_t fit_ee(const char *what, std::uint32_t ee, std::uint32_t size) {
    const std::uint32_t room = kRamSize - (ee & (kRamSize - 1));
    if (size <= room) return size;
    iop::bad_span(what, ee, size, "cut at the end of EE memory");
    return room;
}

// Text and bytes the EE hands over in its memory, read round the 32 MiB: a name without its 0 at the end of memory (or a size
// past it) cannot read past g_ram. `limit` is far above any real name, so real games read exactly what they did before.
std::string ee_text(std::uint32_t a, std::size_t limit = 4096) {
    std::string s;
    for (std::size_t i = 0; i < limit; ++i) {
        const char ch = static_cast<char>(ld8(static_cast<std::uint32_t>((a + i) & (kRamSize - 1))));
        if (!ch) break;
        s += ch;
    }
    return s;
}

std::string ee_bytes(std::uint32_t a, std::size_t n) {
    std::string s(n, '\0');
    for(std::size_t copied=0;copied<n;) {
        const auto first=static_cast<std::uint32_t>((a+copied)&(kRamSize-1));
        const auto count=std::min(n-copied,std::size_t(kRamSize-first));
        std::memcpy(s.data()+copied,ram_access_range(first,count),count);
        copied+=count;
    }
    return s;
}

struct PendingBind {
    Rend reply;
    std::uint32_t sid;
    std::uint64_t deadline;
};

// An EE server can register after the first IOP bind. Retries keep the
// original deadline across checkpoints.
struct IopBind {
    std::uint32_t server;  // the SID bound to
    std::uint64_t deadline;
    bool reported;
};
std::map<std::uint32_t, IopBind> g_iop_binds;  // by client
constexpr std::uint64_t kIopBindRetryUsec = 1000;
constexpr std::uint64_t kIopBindTimeoutUsec = 4000000;

// The installed module image and SIF endpoints are ready together.
constexpr std::uint32_t kSmflagUp = 0x70000u;
std::uint32_t g_mainaddr = 0, g_msflag = 0, g_smflag = kSmflagUp;
std::uint32_t g_ee_recv = 0;
std::uint32_t g_data_addr = 0;
bool g_processed = true;
// What the IOP sends the EE over SIF0, in order: command packets, and empty entries for an IOP sceSifSetDma with SIF_DMA_INT_O (see
// pump). g_processed is false while the EE's SIF0 channel is stopped after an interrupt, until its handler calls isceSifSetDChain.
std::deque<std::vector<std::uint8_t>> g_outgoing;
// SifDmaTransfer_t.attr (ps2sdk sifman.h, AFL-2.0). INT_I (0x2) sets the IRQ bit of the IOP's own DMA tag (the IOP's SIF0 interrupt,
// which here runs the sceSifSetDmaIntr callbacks anyway); INT_O sets the IRQ bit of the EE's tag (ps2sdk sifman.c sif_dma_setup_tag:
// 0x80000000 in the tag's count word): the EE's channel 5 stops after that transfer and raises its interrupt (CIS5), the same as for
// every command packet, which sceSifSendCmd sends with INT_O. ERT, SPR, BSN and TAG only mean something on the EE side.
constexpr std::uint32_t kSifDmaIntO = 0x4u;
// Guest registration can retire a boot endpoint. Keep its callback available
// for a checkpoint taken before that registration, including a failed load's rollback.
struct HostEndpoint {
    HleServer invoke;
    bool active = true;
};
std::map<std::uint32_t, HostEndpoint> g_hle_servers;
HostEndpoint *active_host(std::uint32_t id) {
    auto it = g_hle_servers.find(id);
    return it != g_hle_servers.end() && it->second.active ? &it->second : nullptr;
}
// Store each endpoint once, in first-registration order per SID.
std::vector<Server> g_guest_servers;
std::vector<PendingBind> g_binds;
// Two EE clients may share a server and complete in either order. The
// guest's packet identifiers are echoed unchanged, never used as host keys.
std::uint32_t g_next_rpc = 0;
std::map<std::uint32_t, Call> g_held_calls;

std::uint32_t hold_call(const Call &call) {
    for (;;) {
        const auto rpc = ++g_next_rpc;
        if (rpc && g_held_calls.try_emplace(rpc, call).second) return rpc;
    }
}

std::map<std::uint32_t, std::deque<Request>> g_requests;
std::map<std::uint32_t, int> g_queue_threads;
struct CmdHandler {
    std::uint32_t handler, data;
};
std::map<std::uint32_t, CmdHandler> g_cmd_handlers;
// What the EE sent the IOP during the run, for the summary in dump(): SIF commands by id, those no IOP handler took, and binds by
// server id. Only for the log: not in save states, and an IOP reset does not clear them (the summary covers the whole run).
std::map<std::uint32_t, std::uint64_t> g_ee_commands;
std::map<std::uint32_t, std::uint64_t> g_unhandled_commands;
std::map<std::uint32_t, std::uint64_t> g_ee_binds;
std::map<std::uint32_t, std::uint64_t> g_ee_calls;  // RPC calls by server id (the server of an endpoint the EE called)
std::uint32_t g_sreg[32] = {};
// Blocking requests only. A zero tid keeps the client reserved until
// its outstanding reply arrives without waking the released thread.
std::map<std::uint32_t, int> g_iop_clients;
// A packet stays reserved until its command or result DMA completes.
struct IopPackets {
    std::uint32_t id = 1, base = 0, next = 0;
    std::array<std::uint8_t, kIopRpcPacketCount> busy{};
    std::array<std::uint32_t, kIopRpcPacketCount> reply{};

    std::uint32_t address(unsigned slot) const { return base + slot * kIopRpcPacketSize; }
    unsigned index(std::uint32_t packet) const {
        const auto offset = packet - base;
        return offset % kIopRpcPacketSize ? kIopRpcPacketCount : offset / kIopRpcPacketSize;
    }

    std::uint32_t begin(std::uint32_t client, std::uint32_t result, std::uint32_t &record_id) {
        for (unsigned n = 0; n < busy.size(); ++n) {
            const unsigned slot = (next + n) % kIopRpcPacketCount;
            if (busy[slot]) continue;
            next = (slot + 1) % kIopRpcPacketCount;
            busy[slot] = 1;
            reply[slot] = result;
            const auto packet = address(slot);
            std::memset(iop::ram_ptr(packet), 0, kIopRpcPacketSize);
            record_id = (slot << 16u) | 5u;
            if (!id) ++id;  // zero is reserved for a missing ID in RPC_END
            const auto rpc = id++;
            iop::write32(packet + 16, record_id);
            iop::write32(packet + 24, rpc);
            iop::write32(client, packet);
            iop::write32(client + 4, rpc);
            return packet;
        }
        std::fprintf(stderr, "[sif:iop-rpc] no free IOP request packet\n");
        return 0;
    }

    void release(unsigned slot) {
        busy[slot] = 0;
        reply[slot] = 0;
    }

    void complete(std::uint32_t destination) {
        if (!base) return;
        if (const auto slot = index(destination); slot < busy.size()) return release(slot);
        if (!destination) return;
        // An rmode=0 result only writes recvbuf. Mark its packet complete
        // too so sceSifCheckStatRpc sees the cleared record and RPC ids.
        for (unsigned slot = 0; slot < busy.size(); ++slot) {
            if (!busy[slot] || reply[slot] != destination) continue;
            release(slot);
            iop::write32(address(slot) + 16, 0);
            iop::write32(address(slot) + 24, 0);
            return;
        }
    }

    unsigned client_slot(std::uint32_t client) const {
        if (!base) return kIopRpcPacketCount;
        const auto packet = iop::phys(iop::read32(client));
        const auto slot = index(packet);
        if (slot >= busy.size() || !busy[slot] || iop::read32(packet + 24) != iop::read32(client + 4))
            return kIopRpcPacketCount;
        return slot;
    }

    bool complete_client(std::uint32_t client, std::uint32_t rpc = 0, std::uint32_t bind_packet = 0) {
        // PS2SDK resolves CALL via cd->hdr.pkt_addr. Its RPC_END may omit
        // rpc_id and does not populate pkt_addr. BIND echoes the packet.
        const auto slot = client_slot(client);
        if (slot == kIopRpcPacketCount || (rpc && rpc != iop::read32(client + 4)) ||
            (bind_packet && iop::phys(bind_packet) != address(slot))) return false;
        release(slot);
        return true;
    }
};
IopPackets g_packets;

void enqueue(const auto &packet) {
    const auto *bytes = reinterpret_cast<const std::uint8_t *>(&packet);
    g_outgoing.emplace_back(bytes, bytes + sizeof packet);
}

// Empty entries are DMA interrupts. Both stop EE channel 5 until the
// consumer acknowledges delivery, even when no command accompanied the DMA.
void publish(std::span<const std::uint8_t> packet) {
    if (g_options.trace_iop_modules) {
        if (packet.empty()) std::fprintf(stderr, "[sif] to EE: SIF0 interrupt of an IOP sceSifSetDma\n");
        else if (packet.size() >= sizeof(Header)) {
            Header header;
            std::memcpy(&header, packet.data(), sizeof header);
            if (header.cid != kCmdRend) {
                std::fprintf(stderr, "[sif] to EE: command 0x%08X:", header.cid);
                for (std::size_t i = 0; i < packet.size() / 4 && i < 16; ++i) {
                    std::uint32_t w;
                    std::memcpy(&w, packet.data() + i * 4, 4);
                    std::fprintf(stderr, " %08X", w);
                }
                std::fprintf(stderr, "\n");
            }
        }
    }
    if (!packet.empty()) {
        const auto at = g_ee_recv & (kRamSize - 1);
        copy_to_ram(at, packet.data(), fit_ee("SIF packet to EE", at, static_cast<std::uint32_t>(packet.size())));
    }
    g_processed = false;
    hw::dmac_raise(5);
}

void send(const auto &packet) {
    if (g_processed && g_ee_recv && g_outgoing.empty() && g_binds.empty()) {
        publish({reinterpret_cast<const std::uint8_t *>(&packet), sizeof packet});
        return;
    }
    enqueue(packet);
    pump();
}

bool client_busy(std::uint32_t client) {
    return g_iop_binds.contains(client) || g_iop_clients.contains(client) ||
           g_packets.client_slot(client) != kIopRpcPacketCount;
}

void wait_for_reply(iop::Cpu &c, std::uint32_t client, std::uint32_t mode) {
    c.r[2] = 0;
    auto *t = iop::kernel::current();
    if (!(mode & 1u) && t && !iop::kernel::in_interrupt()) {
        iop::kernel::block(c, iop::kernel::kWaitRpc, 0);
        if (t->waiting(iop::kernel::kWaitRpc)) g_iop_clients[client] = t->id;
    }
}

void finish_client(std::uint32_t client) {
    iop::write32(client, 0);
    if (auto entry = g_iop_clients.extract(client)) {
        if (auto *t = iop::kernel::waiter(entry.mapped(), iop::kernel::kWaitRpc, 0)) iop::kernel::wake(*t, 0);
    }
}

void finish_iop_bind(std::uint32_t client, std::uint32_t server_data, std::uint32_t buff, std::uint32_t cbuff) {
    iop::write32(client + 36, server_data);
    iop::write32(client + 20, buff);
    iop::write32(client + 24, cbuff);
    finish_client(client);
}

// The bind request of an IOP client, as sceSifBindRpc sends it (and sends again, see IopBind).
bool send_iop_bind(std::uint32_t client, std::uint32_t server) {
    std::uint32_t record_id = 0;
    const std::uint32_t packet_addr = g_packets.begin(client, 0, record_id);
    if (!packet_addr) return false;
    iop::write32(client + 36, 0);
    iop::write32(client + 8, 0xFFFFFFFFu);
    const std::uint32_t packet[9] = {0x24u, 0, 0x80000009u, 0, record_id, packet_addr, iop::read32(client + 4), client, server};
    send(packet);
    return true;
}

std::uint32_t g_loop_stub = 0, g_finish_stub = 0, g_exec_stub = 0;
// A server thread that runs its own loop (sceSifGetNextRequest, then sceSifExecRequest, then SleepThread) instead of sceSifRpcLoop: the
// requests it has taken but not run yet (by handle), and where each thread goes on after the request it runs.
std::map<std::uint32_t, Request> g_taken;
std::map<int, std::uint32_t> g_exec_return;
std::uint32_t g_next_handle = 0;
std::uint32_t g_iop_dma_id = 1, g_ee_dma_id = 1;

// Where the EE address `a` lives on the host: the scratchpad (0x70000000..0x70003FFF) or main RAM, whatever segment the address
// names. Both the sceSifSetDma list and its packet can live in scratchpad. Masking the address into
// main RAM can read a zero destination and misidentify the command as an IOP reset.
const std::uint8_t *ee_ptr(std::uint32_t a, std::size_t bytes) {
    if ((a >> 14) == (kScratchpadBase >> 14)) return g_spr + (a & (kScratchpadSize - 1));
    return ram_access_range(a & (kRamSize - 1), bytes);
}

std::uint32_t ee_room(std::uint32_t address) {
    const auto bank = (address >> 14) == (kScratchpadBase >> 14) ? kScratchpadSize : kRamSize;
    return bank - (address & (bank - 1));
}

template <typename T>
T ee_read(std::uint32_t a) {
    T v{};
    const auto n = std::min<std::size_t>(sizeof v, ee_room(a));
    std::memcpy(&v, ee_ptr(a, n), n);
    return v;
}

// sceSifLoadIopHeap publishes each completed read independently. Keep the
// original 64 KiB staging boundary: a later read failure leaves earlier chunks
// in guest memory, but never publishes bytes from the failing read.
std::int32_t load_iop_heap_file(std::uint32_t args) {
    std::uint32_t address = ee_read<std::uint32_t>(args);
    const int fd = iop::io::open(ee_text(args + 4), 1);
    if (fd < 0) return fd;
    struct CloseFile {
        int fd;
        ~CloseFile() { iop::io::close(fd); }
    } close_file{fd};
    std::vector<std::uint8_t> buffer(64u << 10);
    for (int got; (got = iop::io::read(fd, buffer.data(), static_cast<std::uint32_t>(buffer.size()))) > 0;
         address += static_cast<std::uint32_t>(got)) {
        // Reuse the existing RAM publication owner: memcpy for contiguous
        // chunks, original mirrored semantics if the chunk crosses RAM's end.
        iop::put_ram("IOPHEAP load", address, buffer.data(), static_cast<std::size_t>(got));
    }
    return 0;
}

Rend make_rend(const auto &p, std::uint32_t command) {
    return {{sizeof(Rend), p.header.dest, kCmdRend, 0}, p.record_id, p.packet_addr, p.rpc_id, p.client_data, command, 0, 0, 0};
}

void reply_call(const Call &call) {
    send(make_rend(call, 0x8000000Au));
}

void deliver_request(std::uint32_t queue) {
    auto t = g_queue_threads.find(queue);
    if (t == g_queue_threads.end()) return;
    iop::kernel::Thread *th = iop::kernel::thread(t->second);
    if (!th) return;
    if (th->waiting(iop::kernel::kWaitRpc, static_cast<int>(queue))) {
        iop::kernel::wake(*th, 0);
    } else if (th->rpc_queue != queue) {
        // The thread does not run sceSifRpcLoop: the library wakes it the way WakeupThread would (a thread that is not asleep yet
        // finds the wake-up when it goes to sleep), and it fetches the request with sceSifGetNextRequest.
        if (th->waiting(iop::kernel::kWaitSleep)) {
            iop::kernel::wake(*th, 0);
        } else {
            ++th->wakeups;
        }
    }
}

const Server *first_guest_server(std::uint32_t sid) {
    const auto it = std::ranges::find(g_guest_servers, sid, &Server::sid);
    return it == g_guest_servers.end() ? nullptr : &*it;
}

auto endpoint_at(std::uint32_t sd) {
    return std::ranges::find(g_guest_servers, sd, &Server::sd);
}

void register_endpoint(const Server &server) {
    const auto prev = endpoint_at(server.sd);
    if (prev != g_guest_servers.end()) {
        if (prev->sid == server.sid) {
            *prev = server;
            return;
        }
        g_guest_servers.erase(prev);
    }
    g_guest_servers.push_back(server);
}

// The server id behind a call's endpoint: a module's own server has the address of its struct as endpoint, a built-in one sid ^ kServerXor
// (0x2CACACAF is 0x80000003, the IOP heap). 0 when no server of ours has it. A log that shows the endpoint only has to be decoded by hand.
std::uint32_t server_id_of_endpoint(std::uint32_t endpoint) {
    if (const auto guest = endpoint_at(endpoint); guest != g_guest_servers.end()) return guest->sid;
    if (active_host(endpoint ^ kServerXor)) return endpoint ^ kServerXor;
    return 0;
}

bool fill_bind_endpoint(Rend &reply, std::uint32_t sid) {
    if (const Server *server = first_guest_server(sid)) {
        reply.server_data = server->sd;
        reply.buffer = server->buf;
        reply.cbuffer = server->cbuf;
        return true;
    }
    if (active_host(sid)) {
        reply.server_data = sid ^ kServerXor;
        reply.buffer = kRpcRecvAddr;
        reply.cbuffer = 0xDEADCAFEu;
        return true;
    }
    return false;
}

void complete_pending_bind(std::uint32_t sid) {
    // Every client waiting on this server owns a separate BIND reply.
    // Pump after removal: pump() can itself expire other pending binds.
    const auto ready = std::erase_if(g_binds, [sid](const PendingBind &bind) {
        if (bind.sid != sid) return false;
        Rend reply = bind.reply;
        if (!fill_bind_endpoint(reply, sid)) return false;
        enqueue(reply);
        return true;
    });
    if (ready) pump();
}

void bind(const Bind &packet) {
    ++g_ee_binds[packet.server];
    Rend r = make_rend(packet, 0x80000009u);
    if (fill_bind_endpoint(r, packet.server)) return send(r);
    std::fprintf(stderr, "[sif] bind to 0x%08X waits for the server\n", packet.server);
    g_binds.push_back({r, packet.server, now() + kEeClock * 4});
}

void call(const Call &c) {
    const auto guest = endpoint_at(c.server_data);
    if (guest == g_guest_servers.end()) {
        const std::uint32_t sid = c.server_data ^ kServerXor;
        auto *host = active_host(sid);
        if (!host) {
            std::fprintf(stderr, "[sif] call %u to unknown endpoint 0x%08X\n", c.rpc_number, c.server_data);
            reply_call(c);
            return;
        }
        // Observe earlier IOP work before invoking the host service. LOADFILE
        // can complete inside invoke(), so publish the pending call first.
        ++g_ee_calls[sid];
        sync_iop();
        const auto rpc = hold_call(c);
        if (host->invoke(c.rpc_number, g_data_addr, c.send_size, c.recv & (kRamSize - 1), c.recv_size, rpc))
            complete_call(rpc);
        return;
    }
    const Server &s = *guest;
    ++g_ee_calls[s.sid];
    Request request{c, {}};
    if (s.buf) {
        if (quadword_bytes(c.send_size) > std::numeric_limits<std::uint32_t>::max()) {
            std::fprintf(stderr, "[sif] reject RPC fn %u: send size 0x%08X overflows alignment\n", c.rpc_number, c.send_size);
            return;
        }
        const std::uint32_t size = static_cast<std::uint32_t>(quadword_bytes(c.send_size));
        if (!iop::ram_fits(s.buf, size)) {
            std::fprintf(stderr,
                         "[sif] reject RPC fn %u: guest server 0x%08X buffer 0x%08X size 0x%X exceeds IOP RAM\n",
                         c.rpc_number, s.sd, s.buf, size);
            return;
        }
        const std::uint8_t *source = iop::ram_ptr(s.buf);
        request.data.assign(source, source + size);
    }
    g_requests[s.queue].push_back(std::move(request));
    deliver_request(s.queue);
}

void other_data(const OtherData &packet) {
    const auto size = fit_copy("SIF other data", packet.dst, packet.src, packet.size);
    copy_to_ram(packet.dst & (kRamSize - 1), iop::ram_ptr(packet.src), size);
    send(make_rend(packet, 0x8000000Cu));
}

void command(std::uint32_t src, std::uint32_t size) {
    size = std::min(size, ee_room(src));
    if (size < sizeof(Header)) return;
    const auto h = ee_read<Header>(src);
    ++g_ee_commands[h.cid];
    if (g_options.trace_iop_modules) {
        std::uint32_t words[14]{};
        const auto preview = std::min<std::size_t>(size, sizeof words);
        std::memcpy(words, ee_ptr(src, preview), preview);
        if (h.cid == 0x8000000Au) {
            const auto endpoint = endpoint_at(words[13]);
            const std::uint32_t iop_buffer = endpoint == g_guest_servers.end() ? 0u : endpoint->buf;
            const bool guest_buffer = iop_buffer != 0;
            const std::uint32_t sid = server_id_of_endpoint(words[13]);
            char server[32] = "unknown server";
            if (sid) std::snprintf(server, sizeof server, "server 0x%08X", sid);
            std::fprintf(stderr, "[sif] call endpoint 0x%08X (%s) fn %u send %u recv %u mode %u %s buffer 0x%08X args",
                         words[13], server, words[8], words[9], words[11], words[12],
                         guest_buffer ? "IOP" : "EE", guest_buffer ? iop_buffer : g_data_addr);
            for (std::uint32_t i = 0; i < 8u && i * 4u < words[9]; ++i) {
                const std::uint32_t value = guest_buffer ? iop::read32(iop_buffer + i * 4u)
                                                         : ee_read<std::uint32_t>(g_data_addr + i * 4u);
                std::fprintf(stderr, " %08X", value);
            }
            std::fprintf(stderr, "\n");
        }
        else if (h.cid == 0x80000009u) std::fprintf(stderr, "[sif] bind 0x%08X\n", words[8]);
        else {
            std::fprintf(stderr, "[sif] command 0x%08X:", h.cid);
            for (int i = 0; i < 14; ++i) std::fprintf(stderr, " %08X", words[i]);
            std::fprintf(stderr, "\n");
        }
    }
    switch (h.cid) {
    case 0x80000001u: {
        const auto index = ee_read<std::uint32_t>(src + 16);
        g_sreg[index & 31u] = ee_read<std::uint32_t>(src + 20);
        break;
    }
    case 0x80000002u: {
        const auto address = ee_read<std::uint32_t>(src + 16);
        if (h.opt == 0) {
            g_ee_recv = address & (kRamSize - 1);
        } else {
            const std::uint32_t sreg[] = {24, 0, kCmdSetSreg, 0, 0, 1};
            send(sreg);
        }
        break;
    }
    case 0x80000008u: {
        if (size < offsetof(Rend, server_data)) break;
        const auto reply = ee_read<Rend>(src);
        const auto client = reply.client_data;
        const bool binding = reply.command == 0x80000009u;
        if (binding ? size < sizeof(Rend) : reply.command != 0x8000000Au) break;
        if (binding != g_iop_binds.contains(client)) break;
        if (!g_packets.complete_client(client, reply.rpc_id, binding ? reply.packet_addr : 0)) break;
        if (auto waiter = g_iop_clients.find(client); waiter != g_iop_clients.end() && !waiter->second) {
            g_iop_binds.erase(client);
            finish_client(client);
            break;
        }
        if (binding) {
            auto pending = g_iop_binds.find(client);
            if (pending != g_iop_binds.end()) {
                const std::uint32_t server = pending->second.server;
                if (!reply.server_data && iop::kernel::now() < pending->second.deadline) {
                    if (!pending->second.reported) {
                        pending->second.reported = true;
                        std::fprintf(stderr, "[sif] IOP bind to EE server 0x%08X (client 0x%08X) waits for the server\n", server, client);
                    }
                    // The client keeps its packet pointer (the released packet still reports the call as running to
                    // sceSifCheckStatRpc) and its thread stays blocked; the next request takes a packet again.
                    // A job, not a lambda: an IOP event that is a lambda cannot be saved, so a save state taken while the bind
                    // waits would fail (kernel.cpp).
                    iop::kernel::schedule(iop::kernel::now() + iop::kernel::usec_to_cycles(kIopBindRetryUsec),
                                          iop::kernel::Job{iop::kernel::kJobSifBindRetry, client, server, iop::read32(client + 4)});
                    break;
                }
                if (!reply.server_data) std::fprintf(stderr, "[sif] IOP bind to EE server 0x%08X (client 0x%08X) timed out\n", server, client);
                else if (pending->second.reported)
                    std::fprintf(stderr, "[sif] IOP bind to EE server 0x%08X (client 0x%08X) bound to 0x%08X\n", server, client, reply.server_data);
                g_iop_binds.erase(pending);
            }
            finish_iop_bind(client, reply.server_data, reply.buffer, reply.cbuffer);
            break;
        }
        const auto rpc = iop::read32(client + 4);
        const std::uint32_t end = iop::read32(client + 28);
        if (end) iop::kernel::call_guest(end, iop::read32(client + 32));
        // A NOWAIT callback can start another call on this client.
        if (iop::read32(client + 4) == rpc) finish_client(client);
        break;
    }
    case 0x80000009u: bind(ee_read<Bind>(src)); break;
    case 0x8000000Au: call(ee_read<Call>(src)); break;
    case 0x8000000Cu: other_data(ee_read<OtherData>(src)); break;
    default: {
        // Extra data precedes the command in its DMA list and has already reached IOP memory.
        if (const auto it = g_cmd_handlers.find(h.cid); it != g_cmd_handlers.end()) {
            const auto bytes = std::min(size, 0x400u);
            std::memcpy(iop::ram_ptr(kCmdBuffer), ee_ptr(src, bytes), bytes);
            iop::kernel::call_guest(it->second.handler, kCmdBuffer, it->second.data);
            break;
        }
        if (g_unhandled_commands[h.cid]++ == 0) {
            std::uint32_t words[8] = {};
            const auto preview = std::min<std::size_t>(size, sizeof words);
            std::memcpy(words, ee_ptr(src, preview), preview);
            std::fprintf(stderr,
                         "[sif] command 0x%08X from the EE has no handler on the IOP: dropped as on the console (packet %u bytes, "
                         "%u bytes of data with it to IOP 0x%08X, opt 0x%X, words %08X %08X %08X %08X, ee buffer 0x%08X); "
                         "shown once\n",
                         h.cid, h.packet_size(), h.size_word >> 8, h.dest, h.opt, words[4], words[5], words[6], words[7], src);
        }
        break;
    }
    }
}

ModuleVersions g_services;
std::uint32_t g_fileio_result = 0;

std::optional<ModuleVersions> read_reboot_image(const std::string &path) {
    std::vector<std::uint8_t> image;
    if (!disc::read_file(path, 16u << 20, image) || image.empty()) return {};
    return module_versions({reinterpret_cast<const char *>(image.data()), image.size()});
}

void reboot(std::uint32_t src, std::uint32_t size) {
    const auto available = std::min(size, ee_room(src));
    if (available < 24 || ee_read<std::uint32_t>(src + 8) != 0x80000003u) return;
    const auto length = ee_read<std::uint32_t>(src + 16);
    if (length > available - 24 || length > 80)
        throw std::runtime_error("Invalid IOP reboot command length");
    const auto *text = reinterpret_cast<const char *>(ee_ptr(src, 24 + length) + 24);
    std::string_view command(text, length);
    command = command.substr(0, command.find('\0'));
    constexpr std::string_view loader = "rom0:UDNL";
    if (command == loader) command = {};
    else if (command.starts_with("rom0:UDNL ")) command.remove_prefix(loader.size() + 1);
    else if (!command.empty()) throw std::runtime_error("Invalid IOP reboot command");

    // Validate the replacement before changing the live module table,
    // descriptors or queues. An empty reset boots the ROM services.
    ModuleVersions modules;
    if (const auto start = command.find_first_not_of(' '); start != command.npos) {
        const std::string path(command.substr(start));
        const auto image = read_reboot_image(path);
        if (!image) throw std::runtime_error("Cannot initialize IOP module image: " + path);
        modules = *image;
        std::fprintf(stderr, "[sif] LOADFILE from %s reports %.4s, FILEIO %s\n", path.c_str(),
                     modules.loadfile.data(), modules.async_fileio ? "asynchronous" : "synchronous");
    }

    // Only the EE registers survive a reboot. Both CPUs observe SIFINIT,
    // CMDINIT and BOOTEND as soon as the new services are installed.
    const auto mainaddr = g_mainaddr, msflag = g_msflag, ee_recv = g_ee_recv;
    iop::soft_reset();
    g_mainaddr = mainaddr;
    g_msflag = msflag;
    g_ee_recv = ee_recv;
    g_services = modules;
}

#include "sif_rpc.inl"
#include "sif_services.inl"

// The machine restores the IOP queue before SIF. Only the CDVDFSV N server
// owns these jobs. Guest servers and other deferred calls have their own owners.
void validate_cdvd_calls() {
    using namespace iop::kernel;
    constexpr auto endpoint = 0x80000595u ^ kServerXor;
    std::set<std::uint32_t> seen;
    for (const auto &job : scheduled_cdvd_calls()) {
        const auto held = g_held_calls.find(job.rpc);
        if (!job.rpc || !seen.insert(job.rpc).second || held == g_held_calls.end() || held->second.server_data != endpoint)
            throw std::runtime_error("invalid CDVD reply handle");
        const auto method = held->second.rpc_number;
        if ((job.kind == kJobFsvRead && method != 1 && method != 9) ||
            (job.kind == kJobFsvIopRead && method != 0x0D) ||
            (job.kind == kJobFsvComplete && method != 8))
            throw std::runtime_error("CDVD job and SIF method disagree");
    }
}

void state_servers(ps2::state::Stream &s) {
    if (s.count(g_hle_servers.size()) != g_hle_servers.size())
        throw std::runtime_error("HLE RPC server count mismatch");
    for (auto &[id, host] : g_hle_servers) {
        auto saved_id = id;
        s.pod(saved_id);
        if (saved_id != id) throw std::runtime_error("HLE RPC server mismatch");
        s.pod(host.active);
    }
    s.vec(g_guest_servers);
    if (s.loading()) {
        std::set<std::uint32_t> endpoints;
        for (const auto &server : g_guest_servers)
            if (!endpoints.insert(server.sd).second) throw std::runtime_error("duplicate SIF endpoint");
    }
}

} // namespace

void state(ps2::state::Stream &s) {
    s.tag("sif");
    s.fields(g_mainaddr, g_msflag, g_smflag, g_services.loadfile, g_services.async_fileio);
    s.map(g_iop_binds, [&s](IopBind &bind) { s.fields(bind.server, bind.deadline, bind.reported); });
    s.fields(g_ee_recv, g_data_addr, g_processed);
    s.deque(g_outgoing, [&s](std::vector<std::uint8_t> &packet) { s.vec(packet); });
    state_servers(s);
    s.vec(g_binds, [&s](PendingBind &bind) { s.fields(bind.reply, bind.sid, bind.deadline); });
    s.pod(g_next_rpc);
    s.keyed_map(g_held_calls, [&s](std::uint32_t rpc, Call &call) {
        if (!rpc) throw std::runtime_error("invalid SIF reply handle");
        s.pod(call);
    });
    if (s.loading()) validate_cdvd_calls();
    const auto request = [&s](Request &r) {
        s.pod(r.call);
        s.bounded_vec(r.data, iop::kRamSize);
        // Servers without an input buffer don't receive a data copy.
        if (!r.data.empty() && r.data.size() != quadword_bytes(r.call.send_size))
            throw std::runtime_error("inconsistent SIF request size");
    };
    s.map(g_requests, [&](std::deque<Request> &queue) { s.deque(queue, request); });
    s.map(g_queue_threads);
    s.map(g_cmd_handlers);
    s.pod(g_sreg);
    s.map(g_iop_clients);
    s.fields(g_packets.id, g_packets.base, g_packets.next, g_packets.busy, g_packets.reply);
    // Return stubs are installed by the current boot. A manual RPC loop
    // can checkpoint after claiming a request or while executing one.
    s.fields(g_iop_dma_id, g_ee_dma_id, g_fileio_result, g_next_handle);
    s.map(g_taken, request);
    s.map(g_exec_return);
}

void reset() {
    g_mainaddr = g_msflag = 0;
    g_smflag = kSmflagUp;
    g_ee_recv = g_data_addr = 0;
    g_processed = true;
    g_taken.clear();
    g_exec_return.clear();
    g_next_handle = 0;
    g_cmd_handlers.clear();
    g_outgoing.clear();
    g_hle_servers.clear();
    g_guest_servers.clear();
    g_binds.clear();
    g_iop_binds.clear();
    g_next_rpc = 0;
    g_held_calls.clear();
    g_requests.clear();
    g_queue_threads.clear();
    g_iop_clients.clear();
    std::memset(g_sreg, 0, sizeof g_sreg);
    g_iop_dma_id = g_ee_dma_id = 1;
    g_packets = {};
    g_services = {};
    g_fileio_result = 0;
}

std::uint32_t get_reg(std::uint32_t reg) {
    switch (reg) {
    case 1: return g_mainaddr;
    case 2: return kCmdBuffer;
    case 3: return g_msflag;
    case 4: return g_smflag;
    case 0x80000000u: return 0;
    case 0x80000002u: return 1;
    default: return 0;
    }
}

void set_reg(std::uint32_t reg, std::uint32_t value) {
    if (reg == 1) g_mainaddr = value;
    else if (reg == 3) g_msflag |= value;
}

std::uint32_t set_dma(std::uint32_t transfers, std::uint32_t count) {
    if (!count) count = 1;
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::uint32_t base = transfers + i * 16;
        const std::uint32_t src_address = ee_read<std::uint32_t>(base);
        const std::uint32_t src = src_address & (kRamSize - 1);
        const bool src_in_spr = (src_address >> 14) == (kScratchpadBase >> 14);
        const std::uint32_t dst = ee_read<std::uint32_t>(base + 4);
        const std::uint32_t size = ee_read<std::uint32_t>(base + 8) & 0x7FFFFFFFu;
        if (dst == kRpcRecvAddr) g_data_addr = src;
        else if (dst == 0) reboot(src_address, size);
        else if (dst == kCmdBuffer) command(src_address, size);
        else {
            iop::watch_copy("EE DMA (sceSifSetDma)", dst, src, size, 0);
            // The final quadword includes the sound driver's ready flag.
            const auto aligned = quadword_bytes(size);
            auto moved = fit_copy("EE sceSifSetDma", src, dst, aligned);
            // A source in the scratchpad ends with its 16 KiB, not with main RAM
            if (src_in_spr) moved = std::min<std::uint32_t>(moved, kScratchpadSize - (src_address & (kScratchpadSize - 1)));
            std::memcpy(iop::ram_ptr(dst), ee_ptr(src_address, moved), moved);
            g_packets.complete(dst);
        }
    }
    return g_ee_dma_id++;
}

// The list has been copied before sceSifSetDma returns its ID. Pending
// server replies and unread SIF0 packets do not keep that transfer busy.
int dma_stat(std::uint32_t) { return -1; }

void unlink_waiter(int tid) {
    for (auto &[client, waiter] : g_iop_clients) {
        if (waiter != tid) continue;
        waiter = 0;
        // A failed BIND has no packet in flight while awaiting its retry.
        // The retry job carries the old ID and cannot claim a new request.
        if (g_iop_binds.contains(client) && g_packets.client_slot(client) == kIopRpcPacketCount) {
            g_iop_binds.erase(client);
            finish_client(client);
        }
        return;
    }
}

void packet_processed() {
    g_processed = true;
    pump();
}

void pump() {
    const std::uint64_t t = now();
    std::erase_if(g_binds, [t](const PendingBind &bind) {
        if (t <= bind.deadline) return false;
        std::fprintf(stderr, "[sif] bind to 0x%08X timed out\n", bind.sid);
        enqueue(bind.reply);
        return true;
    });
    if (g_options.trace_iop_hle && !g_outgoing.empty() && !g_processed) std::fprintf(stderr, "[sif] %zu packets wait for the EE\n", g_outgoing.size());
    if (!g_processed || g_outgoing.empty() || !g_ee_recv) return;
    const auto packet = std::move(g_outgoing.front());
    g_outgoing.pop_front();
    publish(packet);
}

void register_hle_server(std::uint32_t id, HleServer server) {
    g_hle_servers[id] = {server};
    complete_pending_bind(id);
}

bool guest_server_ready(std::uint32_t sid) { return first_guest_server(sid) != nullptr; }

void dump() {
    for (const auto &[rpc, c] : g_held_calls)
        std::fprintf(stderr, "[sif] RPC %u endpoint 0x%08X fn %u is waiting for its reply\n", rpc, c.server_data, c.rpc_number);
    for (const auto &[queue, list] : g_requests)
        if (!list.empty()) std::fprintf(stderr, "[sif] queue 0x%08X has %zu requests\n", queue, list.size());
    for (const auto &bind : g_binds) std::fprintf(stderr, "[sif] bind to 0x%08X is waiting\n", bind.sid);
    std::fprintf(stderr, "[sif] %zu packets wait for the EE (processed %d)\n", g_outgoing.size(), g_processed ? 1 : 0);
    // Report EE traffic across IOP resets alongside the currently installed endpoints.
    const auto counts = [](const char *title, const std::map<std::uint32_t, std::uint64_t> &m) {
        if (m.empty()) return;
        std::string line;
        char item[40];
        for (const auto &[id, n] : m) {
            std::snprintf(item, sizeof item, " 0x%08X x%llu", id, static_cast<unsigned long long>(n));
            line += item;
        }
        std::fprintf(stderr, "[sif] %s:%s\n", title, line.c_str());
    };
    counts("commands from the EE", g_ee_commands);
    counts("of them with no IOP handler (dropped)", g_unhandled_commands);
    counts("EE binds by server id", g_ee_binds);
    counts("EE calls by server id", g_ee_calls);
    std::string line;
    char item[100];
    for (const auto &[cid, h] : g_cmd_handlers) {
        std::snprintf(item, sizeof item, " 0x%08X at 0x%08X", cid, h.handler);
        line += item;
    }
    if (!line.empty()) std::fprintf(stderr, "[sif] command handlers of IOP modules:%s\n", line.c_str());
    line.clear();
    for (const auto &s : g_guest_servers) {
        const auto calls = g_ee_calls.find(s.sid);
        std::snprintf(item, sizeof item, " 0x%08X (endpoint 0x%08X, function 0x%08X, %llu EE calls)", s.sid, s.sd, s.func,
                      static_cast<unsigned long long>(calls == g_ee_calls.end() ? 0 : calls->second));
        line += item;
    }
    if (!line.empty()) std::fprintf(stderr, "[sif] RPC servers of IOP modules:%s\n", line.c_str());
}

std::uint64_t unhandled_commands(std::uint32_t cid) {
    const auto it = g_unhandled_commands.find(cid);
    return it == g_unhandled_commands.end() ? 0 : it->second;
}

void complete_call(std::uint32_t rpc) {
    if (auto held = g_held_calls.extract(rpc)) reply_call(held.mapped());
}

}

namespace ps2::iop::kernel {

void install_sif() {
    sif::reset();
    sif::install_iop_side();
    sif::install_servers();
    install_cdvdfsv();
}

}

// IOP RPC dispatch and SIFMAN/SIFCMD exports. The export order determines
// the guest stub addresses used by checkpoints of the installed libraries.
using iop::kernel::arg;
using iop::kernel::def;
using iop::kernel::fixed_result;

// Copy the request into the server buffer and return through the RPC completion stub.
void start_request(iop::Cpu &c, iop::kernel::Thread &t, const Request &request, std::uint32_t ret) {
    const std::uint32_t server = request.call.server_data;
    const auto endpoint = endpoint_at(server);
    if (endpoint == g_guest_servers.end()) {
        std::fprintf(stderr, "[sif] queued call %u lost endpoint 0x%08X\n", request.call.rpc_number, server);
        reply_call(request.call);
        return;
    }
    const Server &s = *endpoint;
    if (s.buf && !request.data.empty()) {
        iop::watch_copy("RPC data", s.buf, 0, static_cast<std::uint32_t>(request.data.size()), 0);
        const auto room = iop::kRamSize - iop::ram_offset(s.buf);
        if (!restore_request({iop::ram_ptr(s.buf), room}, request.data))
            throw std::runtime_error("SIF request exceeds server RAM");
    }
    t.rpc_server = server;
    g_held_calls[server] = request.call;
    c.r[4] = request.call.rpc_number;
    c.r[5] = s.buf;
    c.r[6] = request.call.send_size;
    // A removed endpoint replies immediately and has no continuation.
    if (ret == g_exec_stub) g_exec_return[t.id] = c.r[31];
    c.r[31] = ret;
    c.pc = s.func;
    c.npc = c.pc + 4;
}

// The server's function returned (v0 points at its answer): the answer goes to the EE, and the call is finished.
void finish_request(iop::Cpu &c, iop::kernel::Thread &t) {
    auto held = g_held_calls.extract(t.rpc_server);
    if (!held) return;
    const Call &call = held.mapped();
    const std::uint32_t result = c.r[2];
    if (iop::kernel::g_trace_modules && result && call.recv_size >= 4) {
        // --trace-iop: the first words the server answers with (the memory card's results are what a save is judged by)
        std::fprintf(stderr, "[sif] reply server 0x%08X fn %u:", server_id_of_endpoint(call.server_data), call.rpc_number);
        for (std::uint32_t i = 0; i < std::min<std::uint32_t>(4, call.recv_size / 4); ++i)
            std::fprintf(stderr, " %08X", iop::read32(result + 4 * i));
        std::fprintf(stderr, "\n");
    } else if (iop::kernel::g_trace_modules && !result && call.recv_size) {
        // A function that returns 0 gives the EE nothing back (the receive buffer keeps what the EE had in it): shown, because the other
        // way round, a long list of replies with no line for one call, reads like a call that was never answered.
        std::fprintf(stderr, "[sif] reply server 0x%08X fn %u: the function returned 0, no data goes back (recv %u bytes)\n",
                     server_id_of_endpoint(call.server_data), call.rpc_number, call.recv_size);
    }
    if (call.recv && result && call.recv_size) {
        const std::uint32_t n = fit_copy("SIF RPC reply", call.recv, result, (std::uint64_t{call.recv_size} + 3u) & ~std::uint64_t{3});
        copy_to_ram((call.recv & (kRamSize - 1)), iop::ram_ptr(result), n);
    }
    reply_call(call);
}

void rpc_loop(iop::Cpu &c) {
    iop::kernel::Thread *t = iop::kernel::current();
    if (!t) return;
    auto &queue = g_requests[t->rpc_queue];
    if (queue.empty()) {
        c.pc = g_loop_stub;
        c.npc = c.pc + 4;
        iop::kernel::block(c, iop::kernel::kWaitRpc, static_cast<int>(t->rpc_queue));
        return;
    }
    const Request request = std::move(queue.front());
    queue.pop_front();
    start_request(c, *t, request, g_finish_stub);
}

void rpc_finish(iop::Cpu &c) {
    iop::kernel::Thread *t = iop::kernel::current();
    if (!t) return;
    finish_request(c, *t);
    c.pc = g_loop_stub;
    c.npc = c.pc + 4;
}

[[maybe_unused]] void exec_finish(iop::Cpu &c) {
    iop::kernel::Thread *t = iop::kernel::current();
    if (!t) return;
    auto caller = g_exec_return.extract(t->id);
    if (!caller) {
        iop::kernel::fault("missing sceSifExecRequest continuation");
        return;
    }
    finish_request(c, *t);
    c.r[2] = 0;
    c.pc = caller.mapped();
    c.npc = c.pc + 4;
}

void retry_bind(std::uint32_t client, std::uint32_t server) {
    const auto pending = g_iop_binds.find(client);
    if (pending == g_iop_binds.end() || pending->second.server != server) return;
    if (!send_iop_bind(client, server)) {
        std::fprintf(stderr, "[sif] IOP bind to EE server 0x%08X (client 0x%08X) has no request packet\n", server, client);
        g_iop_binds.erase(client);
        finish_iop_bind(client, 0, 0, 0);
    }
}

void install_iop_side() {
    iop::kernel::register_job(iop::kernel::kJobSifDmaCallback, [](const iop::kernel::Job &j) { iop::kernel::call_guest(j.a, j.b); });
    iop::kernel::register_job(iop::kernel::kJobSifBindRetry, [](const iop::kernel::Job &j) {
        // Only a restored retry without a saved deadline may recreate a bind.
        // A stale event in a live session must not resurrect a finished call.
        if (j.c)
            g_iop_binds.try_emplace(j.a, IopBind{j.b, iop::kernel::now() + iop::kernel::usec_to_cycles(kIopBindTimeoutUsec), true});
        retry_bind(j.a, j.b);
    });
    if constexpr (kTiming.reply_usec) {
        iop::kernel::register_job(iop::kernel::kJobSifReply, [](const iop::kernel::Job &) {
            if (g_hle_replies.empty()) return;
            const Call c = g_hle_replies.front();
            g_hle_replies.pop_front();
            reply_call(c);
        });
    }
    g_loop_stub = iop::kernel::hle_stub(rpc_loop);
    g_finish_stub = iop::kernel::hle_stub(rpc_finish);
    if constexpr (kSifLibraryVersion) {
        g_exec_stub = iop::kernel::hle_stub(exec_finish);
        g_boot_loop_stub = g_loop_stub;
        g_stubs_shifted = false;
    } else {
        iop::kernel::kernel_alloc(8);  // preserve the packet addresses of the resident RPC library
    }
    // The EE sends completion DMA to the request packet's pkt_addr. It must
    // never alias the caller's SifRpcClientData_t, whose buf field lives at +20.
    g_packets.base = iop::kernel::kernel_alloc(kIopRpcPacketCount * kIopRpcPacketSize);

    if constexpr (kSifLibraryVersion) iop::kernel::register_hle_library("sifman", kSifLibraryVersion);
    def("sifman", 4, "sceSifDma2Init", fixed_result<0>);
    def("sifman", 5, "sceSifInit", fixed_result<0>);
    def("sifman", 6, "sceSifSetDChain", fixed_result<0>);
    static constexpr auto set_dma = [](iop::Cpu &c, std::uint32_t callback, std::uint32_t data) {
        const std::uint32_t list = arg(c, 0), count = arg(c, 1);
        bool interrupt = false;
        for (std::uint32_t i = 0; i < count; ++i) {
            const std::uint32_t src = iop::read32(list + i * 16), dst = iop::read32(list + i * 16 + 4), size = iop::read32(list + i * 16 + 8);
            const std::uint32_t attr = iop::read32(list + i * 16 + 12);
            if (g_options.trace_iop_hle) {
                std::uint32_t nonzero = 0;
                for (std::uint32_t k = 0; k < std::min(size, iop::kRamSize); ++k) nonzero += *iop::ram_ptr(src + k) != 0;
                std::fprintf(stderr, "[sif] iop dma 0x%08X -> ee 0x%08X size 0x%X attr 0x%X nonzero %u words %08X %08X %08X %08X\n", src, dst, size, attr,
                             nonzero, iop::read32(src), iop::read32(src + 4), iop::read32(src + 8), iop::read32(src + 12));
            }
            const std::uint32_t n = fit_copy("sceSifSetDma", dst, src, size);
            copy_to_ram((dst & (kRamSize - 1)), iop::ram_ptr(src), n);
            if (attr & kSifDmaIntO) {
                // The data is in EE memory now (as before); the EE's channel 5 interrupt follows in order behind the command packets
                // already on their way, when the EE's channel runs (pump).
                static bool said = false;
                if (!said) {
                    said = true;
                    std::fprintf(stderr, "[sif] an IOP sceSifSetDma asks for the EE's SIF0 interrupt (attr 0x%X, to EE 0x%08X, ra 0x%08X), shown once\n",
                                 attr, dst, c.r[31]);
                }
                g_outgoing.emplace_back();
                interrupt = true;
            }
        }
        c.r[2] = g_iop_dma_id++;
        if (callback) iop::kernel::schedule(iop::kernel::now() + kTiming.callback_cycles, iop::kernel::Job{iop::kernel::kJobSifDmaCallback, callback, data});
        if (interrupt) pump();
    };
    def("sifman", 7, "sceSifSetDma", [](iop::Cpu &c) { set_dma(c, 0, 0); });
    def("sifman", 8, "sceSifDmaStat", [](iop::Cpu &c) { c.r[2] = static_cast<std::uint32_t>(-1); });
    def("sifman", 29, "sceSifCheckInit", fixed_result<1>);
    def("sifman", 32, "sceSifSetDmaIntr", [](iop::Cpu &c) { set_dma(c, arg(c, 2), arg(c, 3)); });
    def("sifman", 23, "sceSifGetSMFlag", [](iop::Cpu &c) { c.r[2] = smflag(); });
    def("sifman", 24, "sceSifSetSMFlag", [](iop::Cpu &c) { g_smflag |= arg(c, 0); c.r[2] = 0; });

    if constexpr (kSifLibraryVersion) {
        iop::kernel::register_hle_library("sifcmd", kSifLibraryVersion);
        def("sifcmd", 4, "sceSifInitCmd", [](iop::Cpu &c) { c.r[2] = 0; });
        def("sifcmd", 6, "sceSifGetSreg", [](iop::Cpu &c) { c.r[2] = g_sreg[arg(c, 0) & 31u]; });
        def("sifcmd", 7, "sceSifSetSreg", [](iop::Cpu &c) { g_sreg[arg(c, 0) & 31u] = arg(c, 1); c.r[2] = 0; });
        def("sifcmd", 8, "sceSifSetCmdBuffer", [](iop::Cpu &c) { c.r[2] = 0; });
        def("sifcmd", 10, "sceSifAddCmdHandler", [](iop::Cpu &c) {
            g_cmd_handlers[arg(c, 0)] = CmdHandler{arg(c, 1), arg(c, 2)};
            c.r[2] = 0;
        });
        def("sifcmd", 11, "sceSifRemoveCmdHandler", [](iop::Cpu &c) { g_cmd_handlers.erase(arg(c, 0)); c.r[2] = 0; });
    }
    static constexpr auto send_cmd = [](iop::Cpu &c) {
        const std::uint32_t cid = arg(c, 0), packet = arg(c, 1);
        const std::uint32_t src = arg(c, 3), dst = arg(c, 4), extra = arg(c, 5);
        const auto size = fit_copy("sceSifSendCmd packet", 0, packet, arg(c, 2));
        if (size < sizeof(Header)) {
            iop::bad_span("sceSifSendCmd packet", packet, size, "refused (shorter than its header)");
            c.r[2] = 0;
            return;
        }
        const auto n = fit_copy("sceSifSendCmd data", dst, src, extra);
        if (n) copy_to_ram(dst & (kRamSize - 1), iop::ram_ptr(src), n);
        const auto *data = iop::ram_ptr(packet);
        auto &bytes = g_outgoing.emplace_back(data, data + size);
        const std::uint32_t words[] = {(size & 0xFFu) | (n << 8), dst, cid};
        std::memcpy(bytes.data(), words, sizeof words);
        pump();
        c.r[2] = 1;
    };
    def("sifcmd", 12, "sceSifSendCmd", send_cmd);
    if constexpr (kSifLibraryVersion) def("sifcmd", 13, "isceSifSendCmd", send_cmd);
    def("sifcmd", 14, "sceSifInitRpc", fixed_result<0>);
    def("sifcmd", 15, "sceSifBindRpc", [](iop::Cpu &c) {
        const std::uint32_t client = arg(c, 0), server = arg(c, 1), mode = arg(c, 2);
        if (!send_iop_bind(client, server)) { c.r[2] = static_cast<std::uint32_t>(-1); return; }
        g_iop_binds[client] = IopBind{server, iop::kernel::now() + iop::kernel::usec_to_cycles(kIopBindTimeoutUsec), false};
        wait_for_reply(c, client, mode);
    });
    def("sifcmd", 16, "sceSifCallRpc", [](iop::Cpu &c) {
        const std::uint32_t client = arg(c, 0), fn = arg(c, 1), mode = arg(c, 2);
        const std::uint32_t send_ptr = arg(c, 3), send_size = arg(c, 4), recv = arg(c, 5), recv_size = arg(c, 6);
        const std::uint32_t end_function = arg(c, 7);
        iop::write32(client + 28, end_function);
        iop::write32(client + 32, arg(c, 8));
        const bool nowait = (mode & 1u) != 0;
        if (nowait) iop::write32(client + 8, 0xFFFFFFFFu); // PS2SDK stores sema_id=-1 for NOWAIT.
        const std::uint32_t rmode = nowait ? static_cast<std::uint32_t>(end_function != 0) : 1u;
        const std::uint32_t destination = iop::read32(client + 20);
        const std::uint32_t ee_destination = destination & (kRamSize - 1u);
        if (send_size) {
            if (!destination || fit_copy("sceSifCallRpc", destination, send_ptr, send_size) != send_size) {
                std::fprintf(stderr,
                             "[sif:iop-rpc] reject fn %u client 0x%08X EE buffer 0x%08X send 0x%08X from IOP 0x%08X\n",
                             fn, client, destination, send_size, send_ptr);
                c.r[2] = static_cast<std::uint32_t>(-1);
                return;
            }
            if (g_options.trace_iop_modules) {
                std::uint32_t words[4] = {};
                for (std::uint32_t i = 0; i < std::min<std::uint32_t>(4u, send_size / 4u); ++i)
                    words[i] = iop::read32(send_ptr + i * 4u);
                std::fprintf(stderr,
                             "[sif:iop-rpc] fn %u ra 0x%08X client 0x%08X sd 0x%08X send 0x%08X -> EE 0x%08X size 0x%X data %08X %08X %08X %08X\n",
                             fn, c.r[31], client, iop::read32(client + 36), send_ptr, destination, send_size,
                             words[0], words[1], words[2], words[3]);
            }
            copy_to_ram(ee_destination, iop::ram_ptr(send_ptr), send_size);
        }
        std::uint32_t record_id = 0;
        const std::uint32_t packet_addr = g_packets.begin(client, !rmode && recv_size ? recv : 0, record_id);
        if (!packet_addr) { c.r[2] = static_cast<std::uint32_t>(-1); return; }
        // sceSifSendCmd carries send_size in the upper header bits and the EE
        // destination in header.dest, in addition to the payload transfer.
        const std::uint32_t packet[14] = {(0x38u & 0xFFu) | (send_size << 8), destination, 0x8000000Au,
                                          0, record_id, packet_addr, iop::read32(client + 4), client, fn, send_size, recv, recv_size, rmode,
                                          iop::read32(client + 36)};
        send(packet);
        wait_for_reply(c, client, mode);
    });
    def("sifcmd", 18, "sceSifCheckStatRpc", [](iop::Cpu &c) {
        const std::uint32_t client = arg(c, 0);
        const std::uint32_t packet = iop::read32(client);
        if (!packet || iop::phys(packet) > iop::kRamSize - kIopRpcPacketSize) {
            c.r[2] = 0;
            return;
        }
        c.r[2] = iop::read32(client + 4u) == iop::read32(packet + 24u) &&
                 (iop::read32(packet + 16u) & 1u) ? 1u : 0u;
    });
    def("sifcmd", 17, "sceSifRegisterRpc", [](iop::Cpu &c) {
        const std::uint32_t sd = arg(c, 0), id = arg(c, 1);
        const Server s{sd, id, arg(c, 2), arg(c, 3), arg(c, 4), arg(c, 5), arg(c, 6)};
        // PS2SDK's SifRpcServerData_t is 68 bytes. Its trailing fields are
        // rid (+52), link (+56), next (+60), and base (+64).
        iop::write32(sd + 56, 0);
        iop::write32(sd + 60, 0);
        iop::write32(sd + 0, id);
        iop::write32(sd + 4, s.func);
        iop::write32(sd + 8, s.buf);
        iop::write32(sd + 16, s.cfunc);
        iop::write32(sd + 20, s.cbuf);
        iop::write32(sd + 64, s.queue);
        std::uint32_t tail = iop::read32(s.queue + 8);
        if (!tail) {
            iop::write32(s.queue + 8, sd);
        } else {
            for (std::uint32_t traversed = 0; traversed < 256; ++traversed) {
                if (tail == sd) break;
                const std::uint32_t next = iop::read32(tail + 56);
                if (!next) {
                    iop::write32(tail + 56, sd);
                    break;
                }
                tail = next;
            }
        }
        register_endpoint(s);
        if (auto *host = active_host(id)) host->active = false;
        if (iop::kernel::g_trace_modules) std::fprintf(stderr, "[sif] server 0x%08X registered (func 0x%08X buf 0x%08X)\n", id, s.func, s.buf);
        complete_pending_bind(id);
        on_registered(id);
        c.r[2] = 0;
    });
    def("sifcmd", 19, "sceSifSetRpcQueue", [](iop::Cpu &c) {
        const std::uint32_t qd = arg(c, 0), thread_id = arg(c, 1);
        iop::write32(qd + 0, thread_id);
        iop::write32(qd + 4, 0);
        iop::write32(qd + 8, 0);
        iop::write32(qd + 12, 0);
        iop::write32(qd + 16, 0);
        iop::write32(qd + 20, 0);
        g_queue_threads[qd] = static_cast<int>(thread_id);
        c.r[2] = 0;
    });
    if constexpr (kSifLibraryVersion) {
        // A server with its own event loop takes a request by handle
        // and returns to the caller of sceSifExecRequest.
        def("sifcmd", 20, "sceSifGetNextRequest", [](iop::Cpu &c) {
            auto &queue = g_requests[arg(c, 0)];
            if (queue.empty()) { c.r[2] = 0; return; }
            const std::uint32_t handle = 0x00100000u + 0x40u * ++g_next_handle;
            g_taken[handle] = std::move(queue.front());
            queue.pop_front();
            c.r[2] = handle;
        });
        def("sifcmd", 21, "sceSifExecRequest", [](iop::Cpu &c) {
            iop::kernel::Thread *t = iop::kernel::current();
            const auto it = g_taken.find(arg(c, 0));
            if (!t || it == g_taken.end()) { c.r[2] = 0; return; }
            const Request request = std::move(it->second);
            g_taken.erase(it);
            start_request(c, *t, request, g_exec_stub);
        });
    }
    def("sifcmd", 22, "sceSifRpcLoop", [](iop::Cpu &c) {
        iop::kernel::Thread *t = iop::kernel::current();
        if (t) t->rpc_queue = arg(c, 0);
        rpc_loop(c);
    });
    def("sifcmd", 23, "sceSifGetOtherData", [](iop::Cpu &c) {
        const std::uint32_t src = arg(c, 1), dst = arg(c, 2), size = arg(c, 3);
        iop::watch_copy("sceSifGetOtherData", dst, src, size, c.r[31]);
        const auto copied = fit_copy("sceSifGetOtherData", src, dst, size);
        std::memcpy(iop::ram_ptr(dst), ram_access_range(src & (kRamSize - 1), copied), copied);
        c.r[2] = 0;
    });
    def("sifcmd", 24, "sceSifRemoveRpc", [](iop::Cpu &c) {
        if (auto it = endpoint_at(arg(c, 0)); it != g_guest_servers.end()) g_guest_servers.erase(it);
        c.r[2] = 0;
    });
    def("sifcmd", 25, "sceSifRemoveRpcQueue", [](iop::Cpu &c) { g_queue_threads.erase(arg(c, 0)); c.r[2] = 0; });
    if constexpr (kSifLibraryVersion) {
        auto send_cmd_intr = [](iop::Cpu &c) {
            const std::uint32_t callback = arg(c, 6), data = arg(c, 7);
            send_cmd(c);
            // PADMAN waits on a semaphore signalled by this DMA completion before
            // it starts another poll. Use the same deferred interrupt-context job
            // as sceSifSetDmaIntr; the packet and its extra data are already copied.
            if (c.r[2] && callback)
                iop::kernel::schedule(iop::kernel::now() + kTiming.callback_cycles, iop::kernel::Job{iop::kernel::kJobSifDmaCallback, callback, data});
        };
        def("sifcmd", 28, "sceSifSendCmdIntr", send_cmd_intr);
        def("sifcmd", 29, "isceSifSendCmdIntr", send_cmd_intr);
    }
}

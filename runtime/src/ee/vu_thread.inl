// Optional EE -> VU -> graphics path. Only the VU owner touches VIF1,
// microprograms and held GIF packets while this queue is active.
namespace {
std::atomic<std::uint32_t> g_vu_fence{0};

void sync_vu_thread() {
    if (!graphics::queue::vu_active()) return;
    const std::uint32_t seen = g_vu_fence.load();
    graphics::queue::vu().post(graphics::queue::kVuFence, 0, 0, nullptr, 0);
    while (g_vu_fence.load() == seen) graphics::queue::wait(g_vu_fence, seen);
}

std::atomic<double> g_vu_idle_ms{0.0};

void run_vu_thread() {
    graphics::queue::role() = graphics::queue::Role::Vu;
    graphics::queue::Ring &in = graphics::queue::vu();
    crash::enter_thread(crash::Thread::VectorUnit);
    thread_tune(Who::Vu);
    // PS2_VU_SPIN=<microseconds>: look for new work this long before going to sleep (a sleep and a wake-up cost a system call each)
    static const long spin_us = std::atol(os::env("PS2_VU_SPIN").c_str());
    // What this thread hands to the drawing thread goes in batches: the packets of the vector programs and of
    // PATH2/3 are published together when the batch reaches Ring::kBatchBytes or this thread runs out of work, every other message
    // (present, download, state, reset, ...) at once with what came before it. The order of the messages stays as it was.
    graphics::queue::Ring &out = graphics::queue::render();
    static const int batch = [] { const std::string v = os::env("PS2_HANDOVER_BATCH"); return v.empty() ? 2 : std::atoi(v.c_str()); }();
    for (;;) {
        graphics::queue::Header h;
        const std::uint8_t *payload = nullptr;
        core_sample(Who::Vu);
        if (batch) out.hold();
        while (in.peek(h, payload)) {
            switch (h.type) {
            case graphics::queue::kVif1: vif::transfer_words(1, reinterpret_cast<const std::uint32_t *>(payload), h.arg0); break;
            case graphics::queue::kVif1Write: vif::write(1, h.arg0, h.arg1); break;
            case graphics::queue::kGif: gif::transfer(static_cast<int>(h.arg0), payload, h.arg1); break;
            case graphics::queue::kPath3Idle: gif::vif1_idle(); break;
            case graphics::queue::kGifReset:
                gif::drop_held();
                out.post(graphics::queue::kGifReset, h.arg0, h.arg1, payload, h.bytes);
                break;
            case graphics::queue::kVuStart: vu::start_cmsar1(h.arg0); break;
            case graphics::queue::kVuReset:
                vif::reset_vu_side();
                vu::reset();
                break;
            case graphics::queue::kVuFence:
                out.flush(); // Publish every prior output BEFORE acknowledging the fence.
                g_vu_fence.fetch_add(1);
                graphics::queue::notify(g_vu_fence);
                break;
            default: out.post(static_cast<graphics::queue::Type>(h.type), h.arg0, h.arg1, payload, h.bytes); break;
            }
            in.pop(h);
            if (batch == 1 || (h.type != graphics::queue::kVif1 && h.type != graphics::queue::kVif1Write && h.type != graphics::queue::kGif && h.type != graphics::queue::kPath3Idle)) {
                out.flush();
                if (batch) out.hold();
            }
        }
        out.flush();
        const auto start = std::chrono::steady_clock::now();
        bool found = false;
        if (spin_us > 0) {
            const auto until = start + std::chrono::microseconds(spin_us);
            while (!(found = in.peek(h, payload)) && std::chrono::steady_clock::now() < until) {
#if defined(__x86_64__) || defined(_M_X64)
                __builtin_ia32_pause();
#endif
            }
        }
        if (!found) in.wait_for_work(50);
        g_vu_idle_ms.store(g_vu_idle_ms.load() + std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    }
}
} // namespace

void start_vu_thread() {
    if (std::getenv("PS2_NO_VU_THREAD")) return;
    graphics::queue::vu().start(32u << 20);
    std::thread(run_vu_thread).detach();
}

void wait_for_vu_memory() {
    // The consumer pops a command only after its VU memory writes complete.
    if (graphics::queue::role() == graphics::queue::Role::Emulation &&
        graphics::queue::vu_active() && !graphics::queue::vu().empty()) sync_vu_thread();
}

void drain_vu_thread() {
    // An empty input ring says nothing about unpublished render output.
    // Always post a fence for the final picture, even without a snapshot.
    if (graphics::queue::role() == graphics::queue::Role::Emulation) sync_vu_thread();
}

double vu_thread_idle_ms() { return g_vu_idle_ms.load(); }
std::uint64_t vu1_interpreted_calls() { return vu::interpreted_calls(); }

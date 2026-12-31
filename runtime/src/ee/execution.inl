// Compiled once inside namespace ps2 by the runtime owner. Memory publication,
// input mapping, and scene hooks are supplied by the adapter.
Cpu g_cpu;
Options g_options;

namespace quick {
// Called by vblank with the pad state the host asked for; a recording notes it, a replay replaces it by the recorded one. `apply` is the
// set of ports (bit 0 = port 1) that must be given to the game: the ones the host changed, and all of them at the first frame.
void pads_hook(PadSample (&pads)[2], unsigned &apply);
// every frame: the checkpoints of a recording or a replay
void frame_check();
bool vblank_tick();
void service();
bool finish();
std::string card_note(const std::filesystem::path &state_file);
}

namespace {
void tune_render_owner() {
    static thread_local bool tuned = false;
    if (!tuned) {
        tuned = true;
        crash::enter_thread(crash::Thread::Gpu);
        thread_tune(Who::Render);
    }
}

// What the game's controller port gets: the pad state of one port as the host tells it. The host (window thread) writes g_pad_in at any
// time; the emulation takes it over once per frame (latch_pads), so a run is the same however the host's timing falls. The recording
// (quick_replay.inl) notes what was taken over.
std::mutex g_pad_lock;
PadSample g_pad_in[2]{PadSample{.connected = true}, PadSample{}};
unsigned g_pad_dirty = 0;  // ports whose state the host changed since the last frame

// Producers and the frame latch hold g_pad_lock. Compare against the live
// mailbox, never an SDL-side cache that cannot observe an EE reset.
bool publish_pad_locked(int port, const PadSample &sample, bool force = false) {
    if (!force && g_pad_in[port] == sample) return false;
    g_pad_in[port] = sample;
    g_pad_dirty |= 1u << port;
    return true;
}

void neutralize_input_locked() {
    for (auto &pad : g_pad_in) pad = PadSample{.connected = pad.connected};
    g_pad_dirty = 3;
}

void set_axis_locked(int port, int axis, std::uint8_t value) {
    auto &previous = g_pad_in[port].axes[axis];
    if (previous != value) g_pad_dirty |= 1u << port;
    previous = value;
}

// Detach a consistent pair under the host lock. Recording, replay and
// publication must happen outside the lock and only once per latch.
template<class Ports>
void latch_ports(Ports ports) {
    PadSample pads[2];
    unsigned apply;
    {
        std::lock_guard hold(g_pad_lock);
        if constexpr (requires { ports.before_snapshot(); }) ports.before_snapshot();
        pads[0] = g_pad_in[0];
        pads[1] = g_pad_in[1];
        apply = g_pad_dirty;
        g_pad_dirty = 0;
        if constexpr (requires { ports.adjust(pads, apply); }) ports.adjust(pads, apply);
    }
    quick::pads_hook(pads, apply);
    if constexpr (requires { ports.recorded(pads, apply); }) ports.recorded(pads, apply);
    for (int port = 0; port < 2; ++port)
        if (apply & (1u << port)) ports.publish(port, pads[port]);
}

using ee::kMaxSlice;

std::uint64_t g_base = 0;
std::int64_t g_given = 0;
ee::Events g_events;
ee::HaltSignal g_halt;
std::uint64_t g_frames = 0; // EE owner and save-state stream
std::atomic<std::uint64_t> g_observed_frame{0}; // diagnostic and input observers on host threads
std::uint64_t g_iop_synced = 0;
bool g_state_request = false;
bool g_file_state_request = false;  // the request is for --save-state, not (only) for a key
bool g_resumed = false;
bool g_restart_pending = false;
std::atomic<std::uint32_t> g_video_options{0};

std::uint64_t run_due_events() {
    const cost::EeScope events_time(cost::kEeEvents);
    sync_iop();
    return g_events.run_due(now);
}

void refill(Cpu &c, std::uint64_t next) {
    set_budget(c, ee::slice_cycles(now(), next));
}

std::uint64_t frame_cycles() { return kEeClock / (g_options.pal ? 50u : 60u); }

// Adapters bind scripted controller actions to their own input mailbox.
void apply_controls(bool buttons_active, std::uint16_t buttons, int first_axis,
                    const std::uint8_t (&axes)[4]);
void latch_pads();

void apply_presses() {
    // Buttons and left-stick directions release on the last hold's end frame.
    bool buttons_active = false;
    std::uint16_t buttons = 0;
    std::uint8_t stick = 0;
    for (const Press &p : g_options.presses) {
        const auto end = p.frame + p.frames;
        if (g_frames > end) continue;
        buttons_active = true;
        if (g_frames >= p.frame && g_frames < end) {
            buttons |= p.buttons;
            stick |= p.stick;
        }
    }
    const bool axes_active = !g_options.axis_presses.empty();
    if (!buttons_active && !axes_active) return;
    const auto tilt = [stick](unsigned low, unsigned high) -> std::uint8_t {
        return stick & low ? 0x00 : stick & high ? 0xFF : 0x80;
    };
    std::uint8_t axes[4] = {0x80, 0x80, tilt(4, 8), tilt(1, 2)};
    if (axes_active) {
        // Explicit axes own all four stick positions and center outside a hold.
        std::fill_n(axes, 4, std::uint8_t{0x80});
        for (const AxisPress &p : g_options.axis_presses)
            if (g_frames >= p.frame && g_frames < p.frame + p.frames) axes[p.axis] = p.value;
    }
    apply_controls(buttons_active, buttons, axes_active ? 0 : 2, axes);
}

void timing_boundary(std::uint64_t from, std::uint64_t frame);
void time_frames() {
    static const char *spec = std::getenv("PS2_TIME");
    if (!spec) return;
    static const std::uint64_t from = std::strtoull(spec, nullptr, 10);
    static const std::uint64_t count = std::strchr(spec, ',') ? std::strtoull(std::strchr(spec, ',') + 1, nullptr, 10) : 500;
    if(count && (g_frames==from || (g_frames>from && g_frames-from==count)))
        timing_boundary(from,g_frames);
}

// PS2_TRACK=address,length (hex, bytes of main memory): at every frame print the words of that range that changed since the
// last frame ("[track] frame N addr value"), the first frame prints them all. For finding what a game keeps in a state variable.
void track_words() {
    static const char *spec = std::getenv("PS2_TRACK");
    static const bool small_only = std::getenv("PS2_TRACK_SMALL") != nullptr;  // only changes between two values below 256 (state numbers, flags)
    static std::uint32_t base = 0, len = 0;
    static std::vector<std::uint32_t> last;
    static bool first = true;
    if (!spec) return;
    if (first) {
        first = false;
        if (std::sscanf(spec, "%x,%x", &base, &len) != 2) len = 0;
        len &= ~3u;
        last.assign(len / 4, 0);
    }
    for (std::uint32_t i = 0; i < len / 4; ++i) {
        const std::uint32_t v = ld32(base + i * 4);
        if (v != last[i] || g_frames == 0) {
            if (small_only && (v >= 256 || last[i] >= 256)) { last[i] = v; continue; }
            std::fprintf(stderr, "[track] frame %llu %08X %08X\n", static_cast<unsigned long long>(g_frames), base + i * 4, v);
            last[i] = v;
        }
    }
}

// PS2_IOP_LOAD=1: every 100 frames, the real time per frame the emulation thread spent on the IOP side (see load_stats.hpp)
void report_load() {
    if (!cost::g_on || g_frames % 100 != 0) return;
    static std::uint64_t last_ns[cost::kParts] = {}, last_count[cost::kParts] = {}, last_cycles = 0, last_bytes = 0, last_frame = 0;
    static cost::EeSample last_ee{};
    const auto ee = cost::ee_snapshot();
    if (g_frames < last_frame) {
        for (int p = 0; p < cost::kParts; ++p) { last_ns[p] = cost::g_ns[p]; last_count[p] = cost::g_count[p]; }
        last_cycles = cost::g_exec_cycles; last_bytes = cost::g_disc_bytes;
        last_frame = g_frames; last_ee = ee; return;
    }
    const double frames = static_cast<double>(g_frames - last_frame);
    if (frames <= 0) return;
    auto ms = [&](int p) { return static_cast<double>(cost::g_ns[p] - last_ns[p]) / 1e6 / frames; };
    auto calls = [&](int p) { return static_cast<double>(cost::g_count[p] - last_count[p]) / frames; };
    std::fprintf(stderr,
                 "[load] frames %llu-%llu, ms per frame: sync_iop %.2f (%.0f calls) = iop run %.2f [interpreter %.2f for %.0f k cycles, jobs %.2f of which sound chip %.2f (%.0f ticks)] + sif pump %.2f; disc %.3f (%.2f reads, %.1f KB)\n",
                 static_cast<unsigned long long>(last_frame), static_cast<unsigned long long>(g_frames), ms(cost::kSync), calls(cost::kSync), ms(cost::kIopRun), ms(cost::kIopExec),
                 static_cast<double>(cost::g_exec_cycles - last_cycles) / 1000.0 / frames, ms(cost::kIopJobs), ms(cost::kSpuTick), calls(cost::kSpuTick), ms(cost::kSifPump), ms(cost::kDisc),
                 calls(cost::kDisc), static_cast<double>(cost::g_disc_bytes - last_bytes) / 1024.0 / frames);
    const auto ee_ms = [&](int p) { return static_cast<double>(ee.ns[p] - last_ee.ns[p]) / 1e6 / frames; };
    std::fprintf(stderr,
                 "[load-ee] frames %llu-%llu, exclusive ms per frame: dispatch %.3f, syscall %.3f, events %.3f, outside %.3f; syscall includes native guest callbacks, events includes nested IOP/window/audio\n",
                 static_cast<unsigned long long>(last_frame), static_cast<unsigned long long>(g_frames),
                 ee_ms(cost::kEeDispatch), ee_ms(cost::kEeSyscall), ee_ms(cost::kEeEvents), ee_ms(cost::kEeOutside));
    for (int p = 0; p < cost::kParts; ++p) {
        last_ns[p] = cost::g_ns[p];
        last_count[p] = cost::g_count[p];
    }
    last_cycles = cost::g_exec_cycles;
    last_bytes = cost::g_disc_bytes;
    last_frame = g_frames;
    last_ee = ee;
}

// Use one event order for simulation, input, playback, devices and capture.
void vblank();
template<class Hooks>
void publish_vblank() {
    g_observed_frame.store(++g_frames, std::memory_order_relaxed);
    report_load();
    time_frames();
    apply_presses();
    if constexpr (requires { Hooks::before_latch(); }) Hooks::before_latch();
    latch_pads();
    quick::frame_check();
    if constexpr (requires { Hooks::frame_patches(); }) Hooks::frame_patches();
    track_words();
    if (g_options.on_vblank) g_options.on_vblank();
    iop::sio2::flush_cards();
    if constexpr (requires { Hooks::frame_output(); }) Hooks::frame_output();
    hw::vblank_start();
    iop::vblank(true);
    schedule(hw::kEventIopVblankEnd, now() + hblank_cycles() * 22u, [] { iop::vblank(false); });
    kernel::on_vblank_start();
    if constexpr (requires { Hooks::publish_cadence(); }) Hooks::publish_cadence();
    if (!halted()) ee::finish_frame(g_frames, g_options.max_frames, replay_status() == 0, Hooks{}, halt);
    if (g_options.save_state_frame && g_frames == g_options.save_state_frame) g_state_request = g_file_state_request = true;
    if (quick::vblank_tick()) g_state_request = true;  // F5, F8 or F9 was pressed: served at the same safe point
    schedule(hw::kEventVblank, now() + frame_cycles(), vblank);
}

void idle(Cpu &c) {
    std::uint64_t next = g_events.next();
    if (next == UINT64_MAX && iop::idle()) {
        halt("deadlock: every thread waits and no event is pending");
        return;
    }
    next = std::min(next, now() + kEeClock / 2000);
    g_base = std::max(now(), next);
    g_given = 0;
    c.budget = 0;
    run_due_events();
}

}

void save_context(const Cpu &c, ThreadContext &t) {
    std::memcpy(t.r, c.r, sizeof t.r);
    t.hi = c.hi;
    t.lo = c.lo;
    t.sa = c.sa;
    t.pc = c.pc & ~kUnwind;
    std::memcpy(t.f, c.f, sizeof t.f);
    t.facc = c.facc;
    t.fcr31 = c.fcr31;
}

void load_context(Cpu &c, const ThreadContext &t) {
    std::memcpy(c.r, t.r, sizeof t.r);
    c.hi = t.hi;
    c.lo = t.lo;
    c.sa = t.sa;
    c.pc = t.pc;
    std::memcpy(c.f, t.f, sizeof t.f);
    c.facc = t.facc;
    c.fcr31 = t.fcr31;
}

std::uint64_t now() { return g_base + static_cast<std::uint64_t>(g_given - g_cpu.budget); }

std::uint64_t rtc_seconds() {
    if (g_options.rtc_epoch) return g_options.rtc_epoch + now() / kEeClock;
    return static_cast<std::uint64_t>(std::time(nullptr));
}

std::uint64_t hblank_cycles() { return frame_cycles() * 2u / (g_options.pal ? 625u : 525u); }

void set_budget(Cpu &c, std::int64_t cycles) {
    g_base = now();
    g_given = cycles;
    c.budget = static_cast<std::int32_t>(cycles);
}

void advance_parked(Cpu &c) {
    g_base = ee::parked_until(now(), g_events.next(), c.budget);
    g_given = 0;
    c.budget = 0;
}

void schedule(int event, std::uint64_t at, std::function<void()> action) {
    g_events.schedule(event, at, std::move(action));
}

void cancel_event(int event) { g_events.cancel(event); }
std::uint64_t scheduled_at(int event) { return g_events.scheduled_at(event); }

void halt(const std::string &reason) {
    if (g_halt.request(reason)) std::fprintf(stderr, "[ee] halted: %s\n", reason.c_str());
}

bool halted() { return g_halt.pending(); }
const std::string &halt_reason() { return g_halt.reason(); }

void set_video_options(std::uint32_t options) { g_video_options.store(options, std::memory_order_relaxed); }
std::uint32_t video_options() { return g_video_options.load(std::memory_order_relaxed); }

void sync_iop() {
    const cost::Timer whole(cost::kSync);
    const std::uint64_t t = now();
    if (t > g_iop_synced) {
        iop::run(t - g_iop_synced);
        g_iop_synced = t;
    }
    const cost::Timer pump_time(cost::kSifPump);
    sif::pump();
}

void request_iop_sync() {
    if (g_cpu.budget > 64) set_budget(g_cpu, 64);
}

void latch_pads_now() { latch_pads(); }

std::uint64_t frame_count() { return g_frames; }
std::uint64_t frames_run() { return g_observed_frame.load(std::memory_order_relaxed); }

namespace {
std::function<void()> event_action(int id, std::uint64_t at) {
    if (id == hw::kEventVblank) return vblank;
    if (id == hw::kEventIopVblankEnd) return [] { iop::vblank(false); };
    if (id >= hw::kEventCount) return kernel::alarm_action(id - hw::kEventCount);
    return hw::event_action(id, at);
}

void scheduling_state(state::Stream &s) {
    s.fields(g_base, g_given, g_frames, g_iop_synced);
    const bool forced_rate = g_options.rate_forced, forced_pal = g_options.pal;
    s.pod(g_options.pal);
    if (forced_rate) g_options.pal = forced_pal;
    g_events.state(s, event_action);
}

template<class Boot>
bool install_program(const auto &data, std::uint32_t &entry, Boot boot) {
    if constexpr (requires { boot.admit_image(); })
        if (!boot.admit_image()) return false;
    return ee::load_image(data, entry, {g_spr, kScratchpadSize},
        [&](std::span<const ee::Region> segments) {
            if constexpr (requires { boot.prepare_image(segments); }) boot.prepare_image(segments);
        },
        [](auto at, auto bytes) { fill_ram(at, 0, bytes); },
        [](auto at, auto source, auto bytes) { copy_to_ram(at, source, bytes, "boot:load_exec"); });
}

template<class Boot>
void start_process(std::uint32_t entry, const std::vector<std::string> &args, Boot boot) {
    boot.prepare();
    hw::reset();
    if constexpr (requires { boot.before_kernel(); }) boot.before_kernel();
    kernel::reset();
    iop::set_trace(g_options.trace_iop_modules, g_options.trace_iop_hle);
    iop::reset();
    std::vector<std::string> guest_args = args;
    std::size_t device = guest_args.empty() ? 0 : guest_args[0].find(':');
#ifdef _WIN32
    if (device == 1) device = std::string::npos;
#endif
    if (!guest_args.empty() && device == std::string::npos) {
        std::string name = guest_args[0].substr(guest_args[0].find_last_of("/\\") + 1);
        for (char &ch : name) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        guest_args[0] = "cdrom0:\\" + name + ";1";
    }
    std::uint32_t argv = 0x00000800u, payload = argv + 4u * static_cast<std::uint32_t>(guest_args.size() + 1);
    for (std::size_t i = 0; i < guest_args.size(); ++i) {
        store_ram<std::uint32_t>(argv + 4 * i, payload);
        copy_to_ram(payload, guest_args[i].c_str(), guest_args[i].size() + 1);
        payload += static_cast<std::uint32_t>(guest_args[i].size() + 1);
    }
    store_ram<std::uint32_t>(argv + 4 * guest_args.size(), 0);
    kernel::start_main_thread(entry, 0, static_cast<std::uint32_t>(guest_args.size()), argv);
    boot.started();
    schedule(hw::kEventVblank, frame_cycles(), vblank);
}

// Replace guest time and RAM, retaining the outer host frame stream and
// attached recorder, input and window. The adapter authenticates the image.
template<class Boot>
void replace_process(ee::Program image, const std::vector<std::string> &args, Boot boot) {
    if (!flush_memory_card())
        throw std::runtime_error("installed restart could not persist the memory card");
    std::uint32_t entry = 0;
    if (!install_program(image, entry, boot))
        throw std::runtime_error("installed restart rejected its program regions");
    boot.retire_heap();
    g_events.clear();
    g_base = g_iop_synced = 0;
    g_given = g_cpu.budget = 0;
    g_resumed = g_state_request = g_file_state_request = false;
    std::memset(g_vu0_code, 0, sizeof g_vu0_code);
    std::memset(g_vu0_mem, 0, sizeof g_vu0_mem);
    std::memset(iop::ram_ptr(0), 0, iop::kRamSize);
    start_process(entry, args, boot);
    set_budget(g_cpu, kMaxSlice);
    std::fprintf(stderr, "[ee] restarted installed program at host frame %llu\n",
                 static_cast<unsigned long long>(g_frames));
}

template<class Hooks>
int run_ee() {
    crash::enter_thread(crash::Thread::Game);
    thread_tune(Who::Emulation);
    Cpu &c = g_cpu;
    std::uint64_t started_at = now();
    if (!g_resumed) set_budget(c, kMaxSlice);
    time_frames();
    while (!halted()) {
        if constexpr (requires { Hooks::restart(); }) {
            if (Hooks::restart()) {
                started_at = now();
                continue;
            }
        }
        core_sample(Who::Emulation);
        if (g_state_request) {
            g_state_request = false;
            if (g_file_state_request) {
                g_file_state_request = false;
                save_state(g_options.save_state_path);
            }
            if constexpr (requires { Hooks::state_operation(); }) Hooks::state_operation();
            quick::service();
        }
        c.pc &= ~kUnwind;
        run_due_events();
        kernel::service(c);
        if (halted()) break;
        if constexpr (requires { Hooks::parked(c, g_state_request); }) {
            if (Hooks::parked(c, g_state_request)) {
                // A just-requested checkpoint owns this boundary, even if
                // the event that requested it also released the wait.
                if (!g_state_request) advance_parked(c);
                continue;
            }
        }
        if (c.pc == kIdle) {
            idle(c);
            continue;
        }
        if (c.budget <= 0) refill(c, g_events.next());
        const cost::EeScope dispatch_time(cost::kEeDispatch);
        if constexpr (requires { Hooks::before_dispatch(c); }) Hooks::before_dispatch(c);
        dispatch(c, 0, 0);
        if constexpr (requires { Hooks::after_dispatch(c); }) Hooks::after_dispatch(c);
    }
    if constexpr (requires { Hooks::cancel(); }) Hooks::cancel();
    const bool quick_files_ok = quick::finish();
    kernel::dump();
    iop::dump();
    sif::dump();
    if (const char *peek = std::getenv("PS2_PEEK")) {
        std::uint32_t at = 0, len = 0;
        if (std::sscanf(peek, "%x,%x", &at, &len) == 2)
            for (std::uint32_t i = 0; i < len; i += 16) {
                std::fprintf(stderr, "[peek] %08X:", at + i);
                for (std::uint32_t j = 0; j < 16 && i + j < len; j += 4) std::fprintf(stderr, " %08X", ld32(at + i + j));
                std::fprintf(stderr, "\n");
            }
    }
    if (const std::string path = os::env("PS2_DUMP"); !path.empty()) {
        if (std::FILE *f = os::open(path, "wb")) {
            std::fwrite(ram_access_all(), 1, kRamSize, f);
            std::fwrite(iop::ram_ptr(0), 1, iop::kRamSize, f);
            std::fwrite(iop::spu2::ram(), 2, 1u << 20, f);
            std::fclose(f);
        }
    }
    Hooks::report_render();
    kernel::pace_report();
    ipu::stats();
    iop::spu2::finish_audio_capture();
    if (std::getenv("PS2_TRACE_SPU2")) iop::spu2::dump_voices();
    dmac::stats();
    if constexpr (requires { Hooks::report_units(); }) Hooks::report_units();
    if (const std::uint64_t skipped = hw::spin_skipped_cycles())
        std::fprintf(stderr, "[spin] %llu cycles of waiting loops skipped (%.1f %% of the time since this run started)\n", static_cast<unsigned long long>(skipped),
                     100.0 * static_cast<double>(skipped) / static_cast<double>(std::max<std::uint64_t>(now() - started_at, 1)));
    std::fprintf(stderr, "[ee] stopped after %llu frames, %llu cycles: %s\n",
                 static_cast<unsigned long long>(g_frames), static_cast<unsigned long long>(now()), halt_reason().c_str());
    // Explicit dumps and recordings now own their bytes. Retire remaining
    // writes before the terminal host stops pumping the graphics queue.
    ram_overwrite(0, kRamSize);
    return quick_files_ok ? 0 : 2;
}

} // namespace

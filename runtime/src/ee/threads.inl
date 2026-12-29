// Include once from the system owner inside namespace ps2. The adapter's
// ordered thread roles determine the PS2_IDEAL, PS2_AFFINITY and PS2_PRIO
// indices. Crash reports use the same named roles on every host.
#ifdef _WIN32
extern "C" {
void *__stdcall GetCurrentThread(void);
void *__stdcall GetCurrentProcess(void);
unsigned long __stdcall SetThreadIdealProcessor(void *, unsigned long);
unsigned long long __stdcall SetThreadAffinityMask(void *, unsigned long long);
int __stdcall SetThreadPriority(void *, int);
int __stdcall SetThreadInformation(void *, int, void *, unsigned long);
int __stdcall SetProcessInformation(void *, int, void *, unsigned long);
unsigned long __stdcall GetCurrentProcessorNumber(void);
}
#endif

namespace {


#ifdef _WIN32
struct CoreLog {
    std::atomic<std::uint32_t> seen[std::size(kCoreNames)][64];
    std::uint64_t last_print = 0;
};
CoreLog g_core_log;
std::string tune_item(const char *name, int index) {
    std::string text = os::env(name);
    for (int i = 0; i < index && !text.empty(); ++i) {
        const auto comma = text.find(',');
        text = comma == std::string::npos ? std::string() : text.substr(comma + 1);
    }
    const auto comma = text.find(',');
    return comma == std::string::npos ? text : text.substr(0, comma);
}
#endif

void thread_tune(Who who) {
#ifdef _WIN32
    struct Throttling {
        unsigned long version, control, state;
    };
    if (!os::env("PS2_QOS").empty()) {
        Throttling t{1, 1, 0};  // control EXECUTION_SPEED, state 0: never throttle
        static const bool process = SetProcessInformation(GetCurrentProcess(), 4, &t, sizeof t) != 0;  // ProcessPowerThrottling
        (void)process;
        SetThreadInformation(GetCurrentThread(), 4, &t, sizeof t);  // ThreadPowerThrottling
    }
    const std::string ideal = tune_item("PS2_IDEAL", static_cast<int>(who));
    if (!ideal.empty() && ideal != "-") SetThreadIdealProcessor(GetCurrentThread(), static_cast<unsigned long>(std::atoi(ideal.c_str())));
    const std::string mask = tune_item("PS2_AFFINITY", static_cast<int>(who));
    if (!mask.empty() && mask != "-") SetThreadAffinityMask(GetCurrentThread(), std::strtoull(mask.c_str(), nullptr, 16));
    const std::string prio = tune_item("PS2_PRIO", static_cast<int>(who));
    if (!prio.empty() && prio != "-") SetThreadPriority(GetCurrentThread(), std::atoi(prio.c_str()));
#else
    (void)who;
#endif
}

// Called once per emulated frame or render loop.
void core_sample(Who who) {
#ifdef _WIN32
    static const bool on = !os::env("PS2_CORES").empty();
    if (!on) return;
    const unsigned long cpu = GetCurrentProcessorNumber();
    g_core_log.seen[static_cast<int>(who)][cpu & 63u].fetch_add(1, std::memory_order_relaxed);
    if (who != Who::Emulation) return;
    const std::uint64_t t = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    if (t - g_core_log.last_print < 3000) return;
    if (g_core_log.last_print) {
        for (std::size_t w = 0; w < std::size(kCoreNames); ++w) {
            std::uint32_t total = 0, n[64];
            for (int i = 0; i < 64; ++i) total += n[i] = g_core_log.seen[w][i].exchange(0);
            if (!total) continue;
            std::string line;
            for (int i = 0; i < 64; ++i)
                if (n[i] * 50 >= total) line += " #" + std::to_string(i) + ":" + std::to_string(n[i] * 100 / total) + "%";
            std::fprintf(stderr, "[cores] %-12s%s\n", kCoreNames[w], line.c_str());
        }
    }
    g_core_log.last_print = t;
#else
    (void)who;
#endif
}

}

void set_audio_sink(std::function<void(const std::int16_t *, std::size_t)> sink) { iop::spu2::set_sink(std::move(sink)); }
void set_audio_discontinuity_sink(std::function<void()> sink) { iop::spu2::set_output_discontinuity_sink(std::move(sink)); }


// ---------------------------------------------------------------------------------------------------------------- crash information

#ifdef _WIN32
extern "C" {
void *__stdcall GetModuleHandleW(const wchar_t *);
void *__stdcall GetProcAddress(void *, const char *);
void *__stdcall GetCurrentThread();
unsigned long __stdcall TlsAlloc();
void *__stdcall TlsGetValue(unsigned long);
int __stdcall TlsSetValue(unsigned long, void *);
}
#endif
namespace crash {

namespace {

// the name for the crash report and the shorter one the system shows (Linux keeps 15 characters)
struct ThreadInfo {
    const char *report;
    const char *system;
};
constexpr ThreadInfo kThreads[] = {
    {"main (window)", "ps2 main"},
    {"emulation (EE)", "ps2 emulation"},
    {"scene and visual rendering (GPU)", "ps2 gpu"},
    {"sound", "ps2 sound"},
    {"log copy", "ps2 log"},
    {"watchdog", "ps2 watchdog"},
    {"scene input (VIF1)", "ps2 scene"},
};
static_assert(sizeof kThreads / sizeof kThreads[0] == static_cast<std::size_t>(Thread::Count));

#ifdef _WIN32
// A fault can arrive before Windows has installed the thread's static PE TLS.
// A Win32 TLS slot also supports that thread and returns null until we name it.
constexpr unsigned long kNoThreadNameSlot = 0xffffffffUL;
const unsigned long kThreadNameSlot = TlsAlloc();
#else
thread_local const char *t_name = nullptr;
#endif
void (*g_hook)() = nullptr;

}  // namespace

std::atomic<std::uint64_t> g_last_syscall{0};

void set_thread_hook(void (*hook)()) { g_hook = hook; }

const char *thread_name() {
#ifdef _WIN32
    return kThreadNameSlot == kNoThreadNameSlot ? nullptr : static_cast<const char *>(TlsGetValue(kThreadNameSlot));
#else
    return t_name;
#endif
}

void enter_thread(Thread thread) {
    const ThreadInfo &info = kThreads[static_cast<std::size_t>(thread)];
#ifdef _WIN32
    if (kThreadNameSlot != kNoThreadNameSlot) TlsSetValue(kThreadNameSlot, const_cast<char *>(info.report));
    // SetThreadDescription (Windows 10 1607 on) names the thread for debuggers and profilers; looked up so older systems still start
    using SetDescription = long(__stdcall *)(void *, const wchar_t *);
    if (void *kernel = GetModuleHandleW(L"kernel32.dll"))
        if (const auto set = reinterpret_cast<SetDescription>(GetProcAddress(kernel, "SetThreadDescription"))) {
            wchar_t wide[32];
            std::size_t i = 0;
            for (; info.system[i] && i < 31; ++i) wide[i] = static_cast<unsigned char>(info.system[i]);
            wide[i] = 0;
            set(GetCurrentThread(), wide);
        }
#else
    t_name = info.report;
#if defined(__linux__)
    pthread_setname_np(pthread_self(), info.system);
#elif defined(__APPLE__)
    pthread_setname_np(info.system);  // macOS names only the calling thread
#endif
#endif
    if (g_hook) g_hook();
}

Where where() {
    const std::uint64_t call = g_last_syscall.load(std::memory_order_relaxed);
    return Where{frames_run(), g_cpu.pc, g_cpu.r[31].w[0], g_cpu.r[29].w[0], kernel::current_thread(), static_cast<std::uint32_t>(call >> 32),
                 static_cast<std::uint32_t>(call), call != 0};
}

} // namespace crash

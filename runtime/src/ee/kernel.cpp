#include "kernel.hpp"
#include "kernel_events.hpp"

#include "hw.hpp"
#include "load_stats.hpp"
#include "iop/sif.hpp"
#include "ps2/generated.hpp"
#include "ps2/memory.hpp"
#include "ps2/system.hpp"

#include "ps2/state.hpp"
#include "ipu/ipu.hpp"
#include "ps2/crash.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <stdexcept>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <vector>

namespace ps2::kernel {

namespace {

enum Status { kRun = 1, kReady = 2, kWait = 4, kSuspend = 8, kWaitSuspend = 12, kDormant = 16 };
enum WaitType { kWaitNone, kWaitSleep, kWaitSema, kWaitDevice };

constexpr std::uint32_t kKernelStackTop = 0x00080000u;
constexpr std::uint32_t kSyscallTable = 0x00001800u;
constexpr std::uint32_t kContextReserve = 0x2A0u;
constexpr int kMaxPriority = 128;

struct Thread {
    int id{};
    int status{kDormant};
    int priority{};
    int init_priority{};
    std::uint32_t entry{};
    std::uint32_t stack{};
    std::uint32_t stack_size{};
    std::uint32_t gp{};
    std::uint32_t heap{};
    std::uint32_t option{};
    std::uint32_t attr{};
    int wakeups{};
    WaitType wait{kWaitNone};
    int wait_id{};
    std::uint64_t order{};
    ThreadContext context{};

    bool contains_stack(std::uint32_t first, std::uint32_t end) const {
        return !stack_size || (first >= stack && end <= std::uint64_t(stack) + stack_size);
    }
};

struct Semaphore {
    int count{};
    int max{};
    int init{};
    std::uint32_t attr{};
    std::uint32_t option{};
    std::deque<int> waiters;
};

struct Handler {
    int id{};
    std::uint32_t cause{};
    std::uint32_t address{};
    std::uint32_t arg{};
    std::uint32_t gp{};
};

struct Alarm {
    std::uint32_t callback{};
    std::uint32_t arg{};
    std::uint32_t gp{};
    std::uint64_t due{};
};

std::map<int, Thread> g_threads;
std::array<std::uint64_t,256> g_thread_incarnations{};
std::uint64_t g_machine_incarnation=1, g_thread_serial=0;
void renew_machine_incarnation() noexcept {
    if (g_machine_incarnation==UINT64_MAX) g_machine_incarnation=0;
    else if (g_machine_incarnation) ++g_machine_incarnation;
    g_thread_incarnations.fill(0);
}
void renew_thread_incarnation(int id) noexcept {
    if (id>0 && id<static_cast<int>(g_thread_incarnations.size()))
        g_thread_incarnations[id]=g_thread_serial==UINT64_MAX ? 0 : ++g_thread_serial;
}
std::map<int, Semaphore> g_semas;
// Update the affected slot at create/delete. Only a restored map needs
// a full rebuild because its nodes have new addresses.
std::array<Semaphore *, 256> g_sema_index{};

void index_semas() {
    g_sema_index.fill(nullptr);
    for (auto &[id, sema] : g_semas)
        if (id >= 0 && id < 256) g_sema_index[static_cast<std::size_t>(id)] = &sema;
}

Semaphore *find_sema(int id) {
    if (id >= 0 && id < 256) return g_sema_index[static_cast<std::size_t>(id)];
    const auto it = g_semas.find(id);
    return it == g_semas.end() ? nullptr : &it->second;
}
std::vector<Handler> g_intc_handlers;
std::vector<Handler> g_dmac_handlers;
std::map<int, Alarm> g_alarms;
int g_current = 0;
int g_next_handler = 1;
std::uint64_t g_order = 0;
bool g_in_handler = false;
std::vector<std::uint32_t> g_guest_calls;
bool g_reschedule = false;
unsigned g_device_waits = 0;
std::vector<int> g_pending_alarms;
std::uint32_t g_osd_config = 0;
VSyncFlag g_vsync;
// Display-buffer changes are diagnostic only. Native host clocks own the
// simulation rate; this counter never changes scheduling or thread state.
struct DisplayChanges {
    std::uint64_t refreshes = 0, pictures = 0, gaps[4] = {};
    bool have_seen = false;
    std::uint64_t seen = 0;

    void picture(std::uint64_t frame) {
        if (have_seen && frame == seen) return;
        if (have_seen && frame > seen) ++gaps[frame - seen >= 4 ? 3 : frame - seen - 1];
        have_seen = true;
        seen = frame;
        ++pictures;
    }
} g_picture_count;
std::uint64_t g_display_decode_commands = 0;

template <typename Map>
int lowest_free(const Map &map, int limit, int first = 1) {
    auto it = map.lower_bound(first);
    while (first < limit && it != map.end() && it->first == first) {
        ++first;
        ++it;
    }
    return first < limit ? first : -1;
}

std::uint32_t arg(const Cpu &c, int i) { return c.r[4 + i].w[0]; }
void ret(Cpu &c, std::int64_t v) { c.r[2].sd[0] = v; }

Thread *current() {
    auto it = g_threads.find(g_current);
    return it == g_threads.end() ? nullptr : &it->second;
}

Thread *thread(int id) {
    if (id == 0) return current();
    auto it = g_threads.find(id);
    return it == g_threads.end() ? nullptr : &it->second;
}

// Code reached from a host callback executes on the original thread.
// A failed check leaves its state intact for the caller's fatal report.
struct CheckedCall : GuestFrame {
    const Thread *const owner;
    const int id, wait;
    CheckedCall(Cpu &c, const Thread *t) : GuestFrame(c), owner(t), id(g_current), wait(t->wait_id) {}

    bool running() const {
        return g_current == id && current() == owner && owner->status == kRun &&
               owner->wait == kWaitNone && owner->wait_id == wait;
    }

    bool invoke(std::uint32_t address, std::uint32_t continuation, int reserve, auto set_args, auto result_valid) const {
        set_args();
        cpu.r[31].sd[0] = continuation;
        cpu.pc = address;
        dispatch(cpu, 0, 0);
        if (halted() || !returned(continuation, reserve) || !running() || !result_valid()) return false;
        resume(saved.pc);
        return true;
    }

    // Long-running calls use the kernel stack and may exhaust several
    // budgets. Let the binding check its timeout at each safe point.
    void enter_handler(std::uint32_t address) const {
        g_in_handler = true;
        g_guest_calls.push_back(address);
        cpu.r[29].sd[0] = kKernelStackTop;
        cpu.r[31].sd[0] = kHandlerReturn;
        cpu.pc = address;
        set_budget(cpu, 20000);
    }

    void leave_handler(std::uint32_t continuation) const {
        resume(continuation);
        g_guest_calls.pop_back();
        g_in_handler = false;
    }
};

// A callback can request a retry after a scheduler wait or abort on a
// failed guard. Neither case executes the next guest instruction.
template<class BeforeStep>
void dispatch_handler(Cpu &c, BeforeStep before_step) {
    while (!halted()) {
        c.pc &= ~kUnwind;
        if (c.pc == kHandlerReturn) break;
        if (!before_step()) continue;
        if (c.budget <= 0) set_budget(c, 20000);
        dispatch(c, 0, 0);
    }
}

void make_ready(Thread &t) {
    t.status = kReady;
    t.order = ++g_order;
    g_reschedule = true;
}

Thread *best_ready() {
    Thread *best = nullptr;
    for (auto &[id, t] : g_threads) {
        if (t.status != kReady && t.status != kRun) continue;
        if (!best || t.priority < best->priority || (t.priority == best->priority && t.order < best->order)) best = &t;
    }
    return best;
}

void reschedule(Cpu &c) {
    if (!begin_reschedule(g_in_handler, g_reschedule)) return;
    Thread *cur = current();
    Thread *next = best_ready();
    // Self-suspension cannot take effect without a runnable replacement.
    if (!next && cur && cur->status == kSuspend) {
        cur->status = kRun;
        return;
    }
    if (cur == next) return;
    if (cur && cur->status != kDormant) {
        save_context(c, cur->context);
        if (cur->status == kRun) cur->status = kReady;
    }
    if (next) {
        next->status = kRun;
        g_current = next->id;
        load_context(c, next->context);
        if (g_options.trace_threads) std::fprintf(stderr, "[thread] -> %d at 0x%08X\n", next->id, next->context.pc);
    } else {
        g_current = 0;
        c.pc = kIdle;
        if (g_options.trace_threads) std::fprintf(stderr, "[thread] -> idle\n");
    }
    c.pc |= kUnwind;
}

void block_current(Cpu &c, WaitType type, int id) {
    Thread *t = current();
    t->status = kWait;
    t->wait = type;
    t->wait_id = id;
    // reschedule saves the blocked context unless handler dispatch defers it.
    if (g_in_handler) save_context(c, t->context);
    reschedule(c);
}

void release(Thread &t, std::int64_t result) {
    t.wait = kWaitNone;
    t.context.r[2].sd[0] = result;
    if (t.status == kWaitSuspend) t.status = kSuspend;
    else make_ready(t);
}

} // namespace

static_assert(adapter::device_events <= 32);
void wait_for_device(Cpu &c, unsigned event) {
    if (event >= adapter::device_events) throw std::logic_error("Invalid device wait");
    g_device_waits |= 1u << event;
    block_current(c, kWaitDevice, static_cast<int>(event));
}

void wake_device(unsigned event) {
    if (event >= adapter::device_events) throw std::logic_error("Invalid device wake");
    const auto bit = 1u << event;
    if (!(g_device_waits & bit)) return;
    g_device_waits &= ~bit;
    for (auto &[id, t] : g_threads) {
        if (t.wait != kWaitDevice || t.wait_id != static_cast<int>(event)) continue;
        if (t.status != kWait && t.status != kWaitSuspend) continue;
        release(t, 0);
        g_reschedule = true;
    }
}

} // namespace ps2::kernel

// Source-bound guest calls inspect the live scheduler state in this TU.
// Their entry points, memory layouts and checkpoint extensions stay local.
#include "kernel_adapter.inc"

namespace ps2::kernel {
namespace {

std::uint32_t run_guest(Cpu &c, std::uint32_t address, std::uint32_t a0, std::uint32_t a1, std::uint32_t a2, std::uint32_t gp,
                        std::uint32_t a3 = 0) {
    ThreadContext saved;
    save_context(c, saved);
    const bool nested = g_in_handler;
    g_in_handler = true;
    const std::uint32_t status = c.cop0[12];
    c.cop0[12] = (status & ~0x10001u) | 0x2u;
    c.r[4].sd[0] = static_cast<std::int32_t>(a0);
    c.r[5].sd[0] = static_cast<std::int32_t>(a1);
    c.r[6].sd[0] = static_cast<std::int32_t>(a2);
    c.r[7].sd[0] = static_cast<std::int32_t>(a3);
    if (gp) c.r[28].sd[0] = static_cast<std::int32_t>(gp);
    c.r[29].sd[0] = static_cast<std::int32_t>(kKernelStackTop - (nested ? 0x4000u : 0u));
    c.r[31].sd[0] = static_cast<std::int32_t>(kHandlerReturn);
    c.pc = address;
    g_guest_calls.push_back(address);
    dispatch_handler(c, [&] {
        if (!adapter::advance_wait(c)) return true;
        preempt(c);
        return false;
    });
    g_guest_calls.pop_back();
    const std::uint32_t result = c.r[2].w[0];
    load_context(c, saved);
    c.cop0[12] = status;
    g_in_handler = nested;
    return result;
}

bool interrupts_enabled() {
    const std::uint32_t status = g_cpu.cop0[12];
    return (status & 0x10001u) == 0x10001u && !(status & 6u);
}

void add_handler(Cpu &c, std::vector<Handler> &list) {
    Handler h{g_next_handler++, arg(c, 0), arg(c, 1), arg(c, 3), c.r[28].w[0]};
    const auto next = static_cast<std::int32_t>(arg(c, 2));
    if (next == 0) list.insert(list.begin(), h);
    else if (next == -1) list.push_back(h);
    else {
        auto it = std::find_if(list.begin(), list.end(), [&](const Handler &x) { return x.id == next; });
        list.insert(it, h);
    }
    ret(c, h.id);
}

void remove_handler(Cpu &c, std::vector<Handler> &list) {
    const int id = static_cast<int>(arg(c, 1));
    const auto end = std::remove_if(list.begin(), list.end(), [&](const Handler &h) { return h.id == id; });
    const bool found = end != list.end();
    list.erase(end, list.end());
    // Return the removed handler ID or a negative result if absent. Callers may gate VBlank re-enabling on this result.
    ret(c, found ? id : -1);
}

void run_alarms(Cpu &c) {
    while (!g_pending_alarms.empty()) {
        const int id = g_pending_alarms.front();
        g_pending_alarms.erase(g_pending_alarms.begin());
        auto it = g_alarms.find(id);
        if (it == g_alarms.end()) continue;
        const Alarm alarm = it->second;
        g_alarms.erase(it);
        run_guest(c, alarm.callback, static_cast<std::uint32_t>(id), static_cast<std::uint32_t>(now() / hblank_cycles()), alarm.arg, alarm.gp);
        g_reschedule = true;
    }
}

int create_thread(Cpu &c) {
    const std::uint32_t p = arg(c, 0);
    Thread t;
    t.id = lowest_free(g_threads, 256);
    if (t.id < 0) return -1;
    t.status = kDormant;
    t.entry = ld32(p + 4);
    t.stack = ld32(p + 8);
    t.stack_size = ld32(p + 12);
    t.gp = ld32(p + 16);
    t.init_priority = t.priority = static_cast<int>(ld32(p + 20));
    t.attr = ld32(p + 28);
    t.option = ld32(p + 32);
    if (const auto *parent = current()) t.heap = parent->heap;
    g_threads[t.id] = t;
    if (g_options.trace_threads || g_options.trace_syscalls)
        std::fprintf(stderr, "[thread] create %d entry 0x%08X stack 0x%08X+0x%X prio %d\n", t.id, t.entry, t.stack, t.stack_size, t.priority);
    return t.id;
}

void unlink_waiter(const Thread &t) {
    if (t.wait != kWaitSema) return;
    if (auto *s = find_sema(t.wait_id)) std::erase(s->waiters, t.id);
}

// Exit, termination and StartThread on an existing slot all retire the
// previous execution, including pending semaphores and native continuations.
void make_dormant(Thread &t) {
    unlink_waiter(t);
    adapter::discard_thread(t.id);
    if (t.id > 0 && t.id < static_cast<int>(g_thread_incarnations.size())) g_thread_incarnations[t.id] = 0;
    t.status = kDormant;
    t.wait = kWaitNone;
    t.priority = t.init_priority;
}

void reset_thread(Thread &t, std::uint32_t argument) {
    make_dormant(t);
    renew_thread_incarnation(t.id);
    std::memset(&t.context, 0, sizeof t.context);
    t.context.pc = t.entry;
    t.context.r[4].sd[0] = static_cast<std::int32_t>(argument);
    t.context.r[28].sd[0] = static_cast<std::int32_t>(t.gp);
    t.context.r[29].sd[0] = static_cast<std::int32_t>(t.stack + t.stack_size - kContextReserve);
    t.context.r[31].sd[0] = static_cast<std::int32_t>(kIdle);
    t.wakeups = 0;
}

void exit_current(Cpu &c, bool remove) {
    Thread *t = current();
    if (!t) return;
    make_dormant(*t);
    if (remove) {
        g_threads.erase(t->id);
        g_current = 0;
    }
    // With no thread left that is not dormant, nothing can run again (a handler cannot start a thread), and the
    // console would idle for good. ps2sdk's startup code ends a program this way: the main thread ends with
    // ExitDeleteThread and the thread it waited for just returns.
    if (std::all_of(g_threads.begin(), g_threads.end(), [](const auto &entry) { return entry.second.status == kDormant; })) {
        halt("Exit");
        return;
    }
    reschedule(c);
    // ExitDeleteThread has erased the running thread, so reschedule() finds "no thread" before and after (nothing else is
    // ready, the others wait for an interrupt handler) and leaves everything as it is: the caller would run on after the call
    // that must never return. The console idles until a handler wakes a thread.
    if (remove && !g_in_handler && g_current == 0) {
        c.pc = kIdle | kUnwind;
        if (g_options.trace_threads) std::fprintf(stderr, "[thread] -> idle\n");
    }
}

void write_status(std::uint32_t p, auto... fields) {
    for (auto value : {static_cast<std::uint32_t>(fields)...}) {
        st32(p, value);
        p += 4;
    }
}

void semaphore_call(Cpu &c, std::uint32_t n) {
    const auto id = static_cast<int>(arg(c, 0));
    auto *s = find_sema(id);
    if (!s) return ret(c, -1);
    ret(c, id);
    const auto next_waiter = [&]() -> Thread * {
        while (!s->waiters.empty()) {
            auto *t = thread(s->waiters.front());
            s->waiters.pop_front();
            if (t && t->wait == kWaitSema && t->wait_id == id &&
                (t->status == kWait || t->status == kWaitSuspend)) return t;
        }
        return nullptr;
    };
    switch (n) {
    case 0x41:
        while (auto *t = next_waiter()) release(*t, -425);
        g_semas.erase(id);
        if (static_cast<unsigned>(id) < g_sema_index.size()) g_sema_index[id] = nullptr;
        return reschedule(c);
    case 0x42: case 0x43:
        if (auto *t = next_waiter()) {
            release(*t, id);
            if (n == 0x42) reschedule(c);
        } else {
            ++s->count;
        }
        return;
    case 0x44: case 0x45: case 0x46:
        if (s->count > 0) {
            --s->count;
        } else if (n != 0x44) {
            ret(c, -1); // PollSema never blocks.
        } else if (g_in_handler) {
            std::fprintf(stderr, "[kernel] WaitSema(%d) inside an interrupt handler (ra 0x%08X, thread %d, handler 0x%08X)\n",
                         id, c.r[31].w[0], g_current, g_guest_calls.empty() ? 0u : g_guest_calls.back());
        } else {
            s->waiters.push_back(g_current);
            block_current(c, kWaitSema, id);
        }
        return;
    case 0x47: case 0x48:
        write_status(arg(c, 1), s->count, s->max, s->init, s->waiters.size(), s->attr, s->option);
    }
}

// Four adjacent syscall slots per row, indexed by the traced guest number.
const char *syscall_name(std::uint32_t n) {
    static constexpr const char *names[][4] = {
        /* 0x00 */ {nullptr, nullptr, "GsSetCrt", nullptr},
        /* 0x04 */ {"Exit", nullptr, "LoadExecPS2", "ExecPS2"},
        /* 0x08 */ {nullptr, nullptr, nullptr, nullptr},
        /* 0x0C */ {nullptr, nullptr, nullptr, nullptr},
        /* 0x10 */ {"AddIntcHandler", "RemoveIntcHandler", "AddDmacHandler", "RemoveDmacHandler"},
        /* 0x14 */ {"EnableIntc", "DisableIntc", "EnableDmac", "DisableDmac"},
        /* 0x18 */ {"SetAlarm", "ReleaseAlarm", "iEnableIntc", "iDisableIntc"},
        /* 0x1C */ {"iEnableDmac", "iDisableDmac", "iSetAlarm", "iReleaseAlarm"},
        /* 0x20 */ {"CreateThread", "DeleteThread", "StartThread", "ExitThread"},
        /* 0x24 */ {"ExitDeleteThread", "TerminateThread", "iTerminateThread", nullptr},
        /* 0x28 */ {nullptr, "ChangeThreadPriority", "iChangeThreadPriority", "RotateThreadReadyQueue"},
        /* 0x2C */ {"iRotateThreadReadyQueue", "ReleaseWaitThread", "iReleaseWaitThread", "GetThreadId"},
        /* 0x30 */ {"ReferThreadStatus", "iReferThreadStatus", "SleepThread", "WakeupThread"},
        /* 0x34 */ {"iWakeupThread", "CancelWakeupThread", "iCancelWakeupThread", "SuspendThread"},
        /* 0x38 */ {"iSuspendThread", "ResumeThread", "iResumeThread", nullptr},
        /* 0x3C */ {"SetupThread", "SetupHeap", "EndOfHeap", nullptr},
        /* 0x40 */ {"CreateSema", "DeleteSema", "SignalSema", "iSignalSema"},
        /* 0x44 */ {"WaitSema", "PollSema", "iPollSema", "ReferSemaStatus"},
        /* 0x48 */ {"iReferSemaStatus", nullptr, "SetOsdConfigParam", "GetOsdConfigParam"},
        /* 0x4C */ {nullptr, nullptr, nullptr, nullptr},
        /* 0x50 */ {nullptr, nullptr, nullptr, nullptr},
        /* 0x54 */ {nullptr, nullptr, "SetTLBEntry", nullptr},
        /* 0x58 */ {nullptr, nullptr, nullptr, "GetEntryAddress"},
        /* 0x5C */ {nullptr, nullptr, nullptr, nullptr},
        /* 0x60 */ {"KSeg0", "EnableCache", "DisableCache", nullptr},
        /* 0x64 */ {"FlushCache", nullptr, nullptr, nullptr},
        /* 0x68 */ {"iFlushCache", nullptr, nullptr, "SifStopDma"},
        /* 0x6C */ {nullptr, nullptr, nullptr, nullptr},
        /* 0x70 */ {"GsGetIMR", "GsPutIMR", nullptr, "SetVSyncFlag"},
        /* 0x74 */ {"SetSyscall", nullptr, "SifDmaStat", "SifSetDma"},
        /* 0x78 */ {"SifSetDChain", "SifSetReg", "SifGetReg", nullptr},
        /* 0x7C */ {"Deci2Call", nullptr, "MachineType", "GetMemorySize"},
    };
    const auto *name = n / 4 < std::size(names) ? names[n / 4][n % 4] : nullptr;
    return name ? name : "?";
}

bool trace_syscall(std::uint32_t n) {
    static const char *filter = std::getenv("PS2_TRACE_SYS");
    if (!filter) return true;
    static const auto included = [] {
        std::vector<unsigned long> numbers;
        for (const char *p = filter; *p;) {
            char *end;
            const auto v = std::strtoul(p, &end, 16);
            if (end != p) numbers.push_back(v);
            p = end == p ? p + 1 : end;
        }
        return numbers;
    }();
    return std::find(included.begin(), included.end(), n) != included.end();
}

}

void reset() {
    adapter::before_reset();
    renew_machine_incarnation();
    g_threads.clear();
    g_semas.clear();
    index_semas();
    g_intc_handlers.clear();
    g_dmac_handlers.clear();
    g_alarms.clear();
    g_current = 0;
    g_next_handler = 1;
    g_in_handler = g_reschedule = false;
    g_device_waits = 0;
    g_pending_alarms.clear();
    g_display_decode_commands = ipu::decode_commands();
    g_vsync = {};
    g_osd_config = console_profile(g_options.widescreen, adapter::language());
    fill_ram(kSyscallTable, 0, 0x400);
}

std::uint32_t g_boot_argc = 0, g_boot_argv = 0;

void start_main_thread(std::uint32_t entry, std::uint32_t gp, std::uint32_t argc, std::uint32_t argv) {
    adapter::start_main();
    g_boot_argc = argc;
    g_boot_argv = argv;
    Thread t;
    t.id = 1;
    t.status = kRun;
    renew_thread_incarnation(t.id);
    t.entry = entry;
    t.gp = gp;
    g_threads[t.id] = t;
    g_current = t.id;
    Cpu &c = g_cpu;
    std::memset(&c, 0, sizeof c);
    c.vu0.vf[0].w[3] = 0x3F800000u;
    c.pc = entry;
    c.r[4].sd[0] = static_cast<std::int32_t>(argc);
    c.r[5].sd[0] = static_cast<std::int32_t>(argv);
    c.cop0[12] = 0x70010C01u;
    c.cop0[15] = 0x2E20u;
}

bool must_unwind() {
    if (adapter::requires_dispatch_return()) return true;
    if (g_in_handler) return false;
    if (g_reschedule || !g_pending_alarms.empty()) return true;
    return interrupts_enabled() && (hw::intc_pending() || hw::dmac_pending());
}

bool in_handler() { return g_in_handler; }
bool interruptible() { return interrupts_enabled() && !g_in_handler; }
int current_thread() { return g_current; }
Incarnation current_incarnation() noexcept {
    if (g_in_handler || g_current<=0 || g_current>=static_cast<int>(g_thread_incarnations.size())) return {};
    return {g_machine_incarnation,g_thread_incarnations[g_current]};
}

// Adapted from exoteric33/ps2-native-recomp 82b8f2f8 (MIT; see PROVENANCE.md).
// EI and MTC0 must deliver an unmasked pending interrupt before the next
// guest instruction. Scheduling a different thread waits for preemption.
void take_pending(Cpu &c) {
    if (!interruptible()) return;
    for (unsigned guard = 0; guard < 16; ++guard) {
        const auto intc = hw::intc_pending();
        const auto dmac = hw::dmac_pending();
        if (!intc && !dmac) break;
        const unsigned cause = std::countr_zero(dmac ? dmac : intc);
        if (dmac) {
            hw::dmac_ack(cause);
            static const bool trace = std::getenv("PS2_TRACE_DMA") != nullptr;
            if (trace) std::fprintf(stderr, "[dmac] interrupt ch%u thread %d\n", cause, g_current);
        } else {
            hw::intc_ack(cause);
        }
        // A callback may register or unregister another handler for this cause.
        const auto handlers = dmac ? g_dmac_handlers : g_intc_handlers;
        for (const Handler &h : handlers) {
            if (h.cause != cause) continue;
            const auto result = run_guest(c, h.address, cause, h.arg, 0, h.gp);
            if (static_cast<std::int32_t>(result) < 0) break;
        }
    }
}

void service(Cpu &c) {
    adapter::observe_owner(c);
    if (g_in_handler) return;
    run_alarms(c);
    take_pending(c);
    // Threads start with kIdle as their return address, and the idle loop is the only other way to get
    // there with no thread current. A thread that is still current and running at kIdle has returned from
    // its entry function, which on the console is ExitThread.
    if (c.pc == kIdle) {
        const Thread *t = current();
        if (t && (t->status == kRun || t->status == kSuspend)) exit_current(c, false);
    }
    if (g_reschedule || c.pc == kIdle) reschedule(c);
    c.pc &= ~kUnwind;
}

void on_vblank_start() {
    ++g_picture_count.refreshes;
    static const bool trace_film = std::getenv("PS2_TRACE_DISPLAY") != nullptr;
    if (trace_film) [[unlikely]] {
        const std::uint64_t decoded = ipu::decode_commands();
        if (decoded != g_display_decode_commands)
            std::fprintf(stderr, "[ipu] f%llu %llu decode commands\n", static_cast<unsigned long long>(frame_count()),
                         static_cast<unsigned long long>(decoded - g_display_decode_commands));
        g_display_decode_commands = decoded;
    }
    g_vsync.signal([](auto a, auto v) { st32(a, v); }, [](auto a, auto v) { st64(a, v); }, hw::graphics_status);
}

void wake_idle() { g_reschedule = true; }

void pace_picture() {
    g_picture_count.picture(frame_count());
}

void pace_report() {
    const DisplayChanges &n = g_picture_count;
    if (!n.refreshes) return;
    if (!n.pictures) {
        std::fprintf(stderr, "[pace] no new display image was selected in %llu refreshes; "
                             "this counter does not measure changes within one selected image\n",
                     static_cast<unsigned long long>(n.refreshes));
        return;
    }
    std::fprintf(stderr, "[pace] %llu new pictures in %llu refreshes (one every %.2f); gaps of 1 refresh %llu, 2 %llu, 3 %llu, 4 or more %llu; "
                         "source display changes only\n",
                 static_cast<unsigned long long>(n.pictures), static_cast<unsigned long long>(n.refreshes),
                 static_cast<double>(n.refreshes) / static_cast<double>(n.pictures), static_cast<unsigned long long>(n.gaps[0]),
                 static_cast<unsigned long long>(n.gaps[1]), static_cast<unsigned long long>(n.gaps[2]), static_cast<unsigned long long>(n.gaps[3]));
}

void dump() {
    for (const auto &[id, t] : g_threads) {
        std::fprintf(stderr, "[thread] %d status %d prio %d wait %d/%d pc 0x%08X ra 0x%08X\n", id, t.status, t.priority, t.wait, t.wait_id,
                     id == g_current ? g_cpu.pc : t.context.pc, id == g_current ? g_cpu.r[31].w[0] : t.context.r[31].w[0]);
        const std::uint32_t sp = id == g_current ? g_cpu.r[29].w[0] : t.context.r[29].w[0];
        std::fprintf(stderr, "[thread]   stack:");
        for (std::uint32_t i = 0; i < 512 && std::uint64_t(sp) + i * 4 + 4 <= kRamSize; ++i) {
            const std::uint32_t v = load<std::uint32_t>(ram_access_range(sp+i*4,4));
            if ((v & 3u) == 0 && has_code(v)) std::fprintf(stderr, " %08X", v);
        }
        std::fprintf(stderr, "\n");
    }
    for (const auto &[id, s] : g_semas)
        if (!s.waiters.empty()) std::fprintf(stderr, "[sema] %d count %d waiters %zu\n", id, s.count, s.waiters.size());
}

void handle_syscall(Cpu &c, std::uint32_t pc) {
    const cost::EeScope syscall_time(cost::kEeSyscall);
    std::uint32_t n = c.r[3].w[0];
    const bool interrupt_variant = (n & 0x80000000u) != 0;
    if (interrupt_variant) n = 0u - n;
    crash::note_syscall(n, pc);  // a crash report names the game's last system call (one relaxed store)
    if (n < 0x100u) {
        const std::uint32_t custom = ld32(kSyscallTable + n * 4u);
        if (custom && has_code(custom & 0x1FFFFFFFu)) {
            const std::uint32_t result = run_guest(c, custom & 0x1FFFFFFFu, arg(c, 0), arg(c, 1), arg(c, 2), c.r[28].w[0], arg(c, 3));
            ret(c, static_cast<std::int32_t>(result));
            return;
        }
    }
    if (g_options.trace_syscalls && trace_syscall(n))
        std::fprintf(stderr, "[sys] f%llu %s(0x%02X) %08X %08X %08X %08X from 0x%08X ra 0x%08X thread %d\n",
                     static_cast<unsigned long long>(frame_count()), syscall_name(n), n, arg(c, 0), arg(c, 1), arg(c, 2), arg(c, 3), pc, c.r[31].w[0], g_current);
    switch (n) {
    case 0x02: hw::set_video_mode(arg(c, 0), arg(c, 1), arg(c, 2)); ret(c, 0); break;
    case 0x04: halt("Exit"); break;
    case 0x06: // LoadExecPS2 requires an authenticated executable provided by the adapter.
        if (!g_in_handler && g_guest_calls.empty() && adapter::load_executable(c, arg(c, 0), arg(c, 1))) {
            c.pc |= kUnwind; // Do not execute any more of the outgoing caller.
            break;
        }
        [[fallthrough]];
    case 0x07: // ExecPS2 supplies an arbitrary RAM entry, not an installed file.
        halt("program asked to run an unsupported executable");
        break;
    case 0x10: add_handler(c, g_intc_handlers); break;
    case 0x11: remove_handler(c, g_intc_handlers); break;
    case 0x12: add_handler(c, g_dmac_handlers); break;
    case 0x13: remove_handler(c, g_dmac_handlers); break;
    case 0x14: case 0x15: case 0x1A: case 0x1B:
        ret(c, hw::intc_set_mask(arg(c, 0), !(n & 1u)));
        break;
    case 0x16: case 0x17: case 0x1C: case 0x1D:
        ret(c, hw::dmac_set_mask(arg(c, 0), !(n & 1u)));
        break;
    case 0x18: case 0x1E: case 0xFC: case 0xFE: {
        const int id = lowest_free(g_alarms, 64);
        if (id < 0) { ret(c, -1); break; }
        g_alarms[id] = Alarm{arg(c, 1), arg(c, 2), c.r[28].w[0], now() + static_cast<std::uint64_t>(arg(c, 0) & 0xFFFFu) * hblank_cycles()};
        schedule(hw::kEventCount + id, g_alarms[id].due, alarm_action(id));
        ret(c, id);
        break;
    }
    case 0x19: case 0x1F: case 0xFD: case 0xFF: {
        const auto id = static_cast<int>(arg(c, 0));
        g_alarms.erase(id);
        std::erase(g_pending_alarms, id); // ID may be reused before the next dispatch.
        ret(c, 0);
        break;
    }
    case 0x20: ret(c, create_thread(c)); break;
    case 0x21: {
        // Only a dormant thread can be deleted, so never the running one.
        Thread *t = thread(static_cast<int>(arg(c, 0)));
        if (!t || t->status != kDormant) { ret(c, -1); break; }
        ret(c, t->id);
        g_threads.erase(t->id);
        break;
    }
    case 0x22: {
        Thread *t = thread(static_cast<int>(arg(c, 0)));
        if (!t) { ret(c, -1); break; }
        reset_thread(*t, arg(c, 1));
        ret(c, t->id);
        make_ready(*t);
        reschedule(c);
        break;
    }
    case 0x23: exit_current(c, false); break;
    case 0x24: exit_current(c, true); break;
    case 0x25: case 0x26: {
        // The running thread and a dormant one cannot be terminated.
        Thread *t = thread(static_cast<int>(arg(c, 0)));
        if (!t || t == current() || t->status == kDormant) { ret(c, -1); break; }
        make_dormant(*t);
        ret(c, t->id);
        break;
    }
    case 0x29: case 0x2A: {
        Thread *t = thread(static_cast<int>(arg(c, 0)));
        if (!t) { ret(c, -1); break; }
        ret(c, t->priority);
        t->priority = static_cast<int>(arg(c, 1)) & (kMaxPriority - 1);
        if (t->status == kReady) t->order = ++g_order;
        if (n == 0x29) reschedule(c);
        else g_reschedule = true;
        break;
    }
    case 0x2B: case 0x2C: {
        const int prio = static_cast<int>(arg(c, 0)) & (kMaxPriority - 1);
        Thread *t = current();
        ret(c, prio);
        if (t && t->priority == prio) {
            t->order = ++g_order;
        } else {
            Thread *first = nullptr;
            for (auto &[id, x] : g_threads)
                if (x.status == kReady && x.priority == prio && (!first || x.order < first->order)) first = &x;
            if (first) first->order = ++g_order;
        }
        if (n == 0x2B) reschedule(c);
        else g_reschedule = true;
        break;
    }
    case 0x2D: case 0x2E: {
        Thread *t = thread(static_cast<int>(arg(c, 0)));
        ret(c, t ? t->id : -1); // Write the caller's result before any switch.
        if (t && (t->status == kWait || t->status == kWaitSuspend)) {
            unlink_waiter(*t);
            release(*t, -418);
            if (n == 0x2D) reschedule(c);
        }
        break;
    }
    case 0x2F: ret(c, g_current); break;
    case 0x30: case 0x31: {
        const int id = static_cast<int>(arg(c, 0));
        const Thread *t = thread(id);
        if (t && arg(c, 1))
            write_status(arg(c, 1), t->status, t->entry, t->stack, t->stack_size, t->gp, t->init_priority,
                         t->priority, t->attr, t->option, t->wait <= kWaitSema ? t->wait : kWaitNone, t->wait_id, t->wakeups);
        // Pollers distinguish a vacant slot (0) from an invalid ID (-1).
        ret(c, t ? t->status : id >= 0 && id < 256 ? 0 : -1);
        break;
    }
    case 0x32: {
        Thread *t = current();
        ret(c, g_current);
        if (t->wakeups > 0) { --t->wakeups; break; }
        block_current(c, kWaitSleep, 0);
        break;
    }
    case 0x33: case 0x34: {
        // A thread cannot wake itself, and a dormant thread has nothing to wake. The interrupt variant
        // keeps counting for the thread it interrupted.
        Thread *t = thread(static_cast<int>(arg(c, 0)));
        if (!t || t->status == kDormant || (n == 0x33 && t == current())) { ret(c, -1); break; }
        ret(c, t->id);
        if (t->wait == kWaitSleep) {
            release(*t, t->id);
            if (n == 0x33) reschedule(c);
        } else {
            ++t->wakeups;
        }
        break;
    }
    case 0x35: case 0x36: {
        Thread *t = thread(static_cast<int>(arg(c, 0)));
        ret(c, t ? t->wakeups : -1);
        if (t) t->wakeups = 0;
        break;
    }
    case 0x37: case 0x38: {
        // A thread is suspended once: a dormant or already suspended thread fails.
        Thread *t = thread(static_cast<int>(arg(c, 0)));
        if (!t || t->status == kDormant || t->status == kSuspend || t->status == kWaitSuspend) { ret(c, -1); break; }
        ret(c, t->id);
        if (t->status == kWait) t->status = kWaitSuspend;
        else if (t->status == kReady) t->status = kSuspend;
        else if (n == 0x37) {
            // The running thread shows as suspended at once, but only stops if another thread is ready to run.
            t->status = kSuspend;
            if (best_ready()) reschedule(c);
        }
        break;
    }
    case 0x39: case 0x3A: {
        // Only a suspended thread can be resumed, so not the running one.
        Thread *t = thread(static_cast<int>(arg(c, 0)));
        if (!t || (t->status != kSuspend && t->status != kWaitSuspend)) { ret(c, -1); break; }
        ret(c, t->id);
        if (t->status == kWaitSuspend) t->status = kWait;
        else if (t == current()) t->status = kRun;
        else make_ready(*t);
        if (n == 0x39) reschedule(c);
        break;
    }
    case 0x3C: {
        Thread *t = current();
        const std::uint32_t stack = arg(c, 1), size = arg(c, 2);
        const std::uint32_t top = stack == 0xFFFFFFFFu ? kRamSize - 0x1000u : stack + size;
        t->stack = top - size;
        t->stack_size = size;
        t->gp = arg(c, 0);
        if (const std::uint32_t args = arg(c, 3); args && g_boot_argv) {
            const std::uint32_t count = std::min<std::uint32_t>(g_boot_argc, 16u);
            std::uint32_t payload = args + 4u + 16u * 4u;
            const std::uint32_t end = payload + 256u;
            std::uint32_t used = 0;
            for (std::uint32_t i = 0; i < count; ++i) {
                const std::uint32_t from = ld32(g_boot_argv + 4u * i);
                st32(args + 4u + 4u * i, payload);
                std::uint32_t k = 0;
                for (; payload + k + 1u < end; ++k) {
                    const std::uint8_t ch = ld8(from + k);
                    st8(payload + k, ch);
                    if (!ch) break;
                }
                st8(payload + k, 0);
                payload += k + 1u;
                ++used;
                if (payload >= end) break;
            }
            st32(args, used);
        }
        ret(c, top - kContextReserve);
        break;
    }
    case 0x3D: {
        Thread *t = current();
        t->heap = arg(c, 1) == 0xFFFFFFFFu ? t->stack : arg(c, 0) + arg(c, 1);
        ret(c, t->heap);
        break;
    }
    case 0x3E: ret(c, current()->heap); break;
    case 0x40: {
        const std::uint32_t p = arg(c, 0);
        Semaphore s;
        s.count = static_cast<int>(ld32(p + 0));
        s.max = static_cast<int>(ld32(p + 4));
        s.init = static_cast<int>(ld32(p + 8));
        s.attr = ld32(p + 16);
        s.option = ld32(p + 20);
        s.count = s.init;
        const int id = lowest_free(g_semas, 256, 0);
        if (id < 0) { ret(c, -1); break; }
        g_sema_index[id] = &g_semas.emplace(id, std::move(s)).first->second;
        ret(c, id);
        break;
    }
    case 0x41: case 0x42: case 0x43: case 0x44:
    case 0x45: case 0x46: case 0x47: case 0x48:
        semaphore_call(c, n);
        break;
    case 0x4A: g_osd_config = ld32(arg(c, 0)); ret(c, 0); break;
    case 0x4B: st32(arg(c, 0), g_osd_config); ret(c, 0); break;
    case 0x64: case 0x68: // FlushCache cannot change the compiled ELF.
    // KSeg0 (0x60), EnableCache (0x61), DisableCache (0x62): cache and segment controls. The numbers are those of
    // ps2sdk's syscallnr.h (AFL-2.0); EnableCache/DisableCache take CPU_DATA_CACHE (1) and CPU_INSTRUCTION_CACHE (2) in
    // their argument (ps2sdk kernel.h). The recompiled code has no caches to switch, so they do nothing and return 0.
    case 0x60: case 0x61: case 0x62: ret(c, 0); break;
    // SetTLBEntry: ps2sdk's exit code writes all 48 entries back. The memory map is fixed here, so the entry is accepted and dropped.
    case 0x56: ret(c, 0); break;
    case 0x5B: case 0x6B: ret(c, 0); break;
    case 0x70: ret(c, static_cast<std::int64_t>(hw::graphics_interrupt_mask())); break;
    case 0x71: { const std::uint64_t old = hw::graphics_interrupt_mask(); hw::set_graphics_interrupt_mask(arg(c, 0)); ret(c, static_cast<std::int64_t>(old)); break; }
    case 0x73: g_vsync = {arg(c, 0), arg(c, 1)}; ret(c, 0); break;
    case 0x74:
        if (arg(c, 0) < 0x100u) st32(kSyscallTable + arg(c, 0) * 4u, arg(c, 1));
        else std::fprintf(stderr, "[sys] SetSyscall(0x%X) not supported\n", arg(c, 0));
        ret(c, 0);
        break;
    case 0x76: ret(c, sif::dma_stat(arg(c, 0))); break;
    case 0x77: {
        if (g_options.trace_io) {
            const std::uint32_t list = arg(c, 0), count = arg(c, 1);
            std::fprintf(stderr, "[sys] SifSetDma from pc 0x%08X: %u transfers\n", pc, count);
            for (std::uint32_t i = 0; i < count && i < 4; ++i)
                std::fprintf(stderr, "[sys]   %08X -> %08X size %u\n", ld32(list + i * 16), ld32(list + i * 16 + 4), ld32(list + i * 16 + 8));
        }
        ret(c, sif::set_dma(arg(c, 0), arg(c, 1)));
        request_iop_sync();
        break;
    }
    case 0x78:
        if (interrupt_variant) sif::packet_processed();
        ret(c, 0);
        break;
    case 0x79: sif::set_reg(arg(c, 0), arg(c, 1)); ret(c, 0); break;
    case 0x7A: ret(c, static_cast<std::int32_t>(sif::get_reg(arg(c, 0)))); break;
    case 0x7C: {
        // Deci2Call: a retail console has no DECI2 manager, so opening a socket fails. A game
        // that gets a valid socket sends its TTY output over it and waits forever for the
        // write-done event that only a debugger would deliver.
        const std::uint32_t fn = arg(c, 0);
        ret(c, fn >= 1 && fn <= 6 ? -1 : 0);
        break;
    }
    case 0x7E: ret(c, 0); break;
    case 0x7F: ret(c, kRamSize); break;
    default:
        std::fprintf(stderr, "[sys] unhandled syscall 0x%02X from 0x%08X\n", n, pc);
        ret(c, 0);
        break;
    }
}

}

namespace ps2 {

void syscall(Cpu &c, std::uint32_t pc) {
    if (kernel::adapter::intercept_syscall(c, pc)) return;
    ++hw::g_slow_seq;  // a system call is something a waiting loop is not skipped over (hw.cpp, spin_watch)
    kernel::handle_syscall(c, pc);
    // On the console a system call returns with ERET, and an interrupt that is pending and enabled at that moment is taken at
    // once, before the next instruction of the caller. That matters when the call itself unmasked it: EnableDmac(1) with the
    // channel's status bit already set (a transfer that ended while the channel was masked) runs the DMAC handler right on
    // return. Without this the handler ran only at the next preemption point, some instructions later, after the caller had
    // already read stale DMA queue state and could start an empty slot after the handler drained the queue.
    if (kernel::interruptible() && (hw::intc_pending() || hw::dmac_pending())) c.pc |= kUnwind;
}

std::uint32_t mfc0(Cpu &c, std::uint32_t reg, std::uint32_t) {
    switch (reg) {
    case 9: return static_cast<std::uint32_t>(now());
    case 12: return c.cop0[12];
    case 15: return 0x2E20u;
    default: return c.cop0[reg];
    }
}

void mtc0(Cpu &c, std::uint32_t reg, std::uint32_t value) {
    const bool was = kernel::interrupts_enabled();
    c.cop0[reg] = value;
    if (reg == 12 && !was) kernel::take_pending(c);
}

std::uint32_t eret(Cpu &c) {
    std::uint32_t &status = c.cop0[12];
    if (status & 4u) {
        status &= ~4u;
        return c.cop0[30];
    }
    status &= ~2u;
    return c.cop0[14];
}

void set_interrupts(Cpu &c, bool enabled) {
    const bool was = kernel::interrupts_enabled();
    c.cop0[12] = enabled ? (c.cop0[12] | 0x10000u) : (c.cop0[12] & ~0x10000u);
    if (enabled && !was) kernel::take_pending(c);
}

}

namespace ps2::kernel {

std::function<void()> alarm_action(int id) {
    return [id] {
        if (g_alarms.contains(id)) g_pending_alarms.push_back(id);
    };
}

void state(ps2::state::Stream &s) {
    s.tag("eekern");
    if (s.saving() && (g_in_handler || !g_guest_calls.empty())) throw CheckpointBusy{};
    if (s.loading()) renew_machine_incarnation();
    s.map(g_threads);
    s.map(g_semas, [&s](Semaphore &v) {
        s.fields(v.count, v.max, v.init, v.attr, v.option);
        s.deque(v.waiters);
    });
    if (s.loading()) index_semas();
    s.vec(g_intc_handlers);
    s.vec(g_dmac_handlers);
    s.map(g_alarms);
    s.fields(g_current, g_next_handler, g_order, g_reschedule);
    s.vec(g_pending_alarms);
    adapter::checkpoint(s, g_vsync, g_osd_config, g_boot_argc, g_boot_argv);
    if (s.loading()) {
        g_display_decode_commands = ipu::decode_commands();
        g_device_waits = 0;
        for (auto &[id, t] : g_threads) {
            if (t.status!=kDormant) renew_thread_incarnation(id);
            if (t.wait != kWaitDevice || (t.status != kWait && t.status != kWaitSuspend)) continue;
            if (static_cast<unsigned>(t.wait_id) >= adapter::device_events)
                throw std::runtime_error("Invalid restored device wait");
            g_device_waits |= 1u << t.wait_id;
        }
    }
}

}

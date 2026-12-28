// Included once by the IOP library adapter. The adapter binds its installed
// export table and checkpoint representation. All handlers live here.
#include "iop/kernel.hpp"

#include "iop/iop_hw.hpp"

#include "ps2/state.hpp"
#include "ps2/system.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cctype>
#include <array>
#include <cstring>
#include <cstdlib>
#include <deque>
#include <map>
#include <memory>
#include <set>
#include <vector>

namespace ps2::iop {

// The first few are said with what was done about them, so a game that does it in a loop does not flood the log.
void bad_span(const char *what, std::uint32_t address, std::uint64_t size, const char *outcome) {
    static std::atomic<unsigned> said{0};
    const unsigned n = said.fetch_add(1, std::memory_order_relaxed);
    if (n < 8)
        std::fprintf(stderr, "[iop] %s: 0x%08X size 0x%llX reaches past the end of memory, %s%s\n", what, address,
                     static_cast<unsigned long long>(size), outcome, n == 7 ? " (further ones are not shown)" : "");
}

void put_ram(const char *what, std::uint32_t dst, const void *data, std::size_t n) {
    if (!ram_fits(dst, n)) bad_span(what, dst, n, "written round to the start");
    copy_to_iop_ram(dst, static_cast<const std::uint8_t *>(data), n);
}

// The same for a fill. More than the whole memory is cut to 2 MiB (after one round every byte has the value anyway).
void fill_ram(const char *what, std::uint32_t dst, std::uint8_t value, std::uint64_t n) {
    if (!ram_fits(dst, n)) bad_span(what, dst, n, "written round to the start");
    ram_chunks(dst, std::min<std::uint64_t>(n, kRamSize), [value](std::uint8_t *out, std::size_t count) {
        std::memset(out, value, count);
    });
}

}

namespace ps2::iop::kernel {

namespace {

void copy_ram_string(const char *what, std::uint32_t dst, std::uint32_t src) {
    const auto length = ram_string_length(src, 4096);
    if (ram_fits(src, length) && ram_fits(dst, length + 1)) {
        // The old temporary captured the source before any destination store.
        // One memmove preserves that snapshot even for overlapping RAM aliases;
        // the terminator is written afterwards, including at the 4096-byte cap.
        std::memmove(ram_ptr(dst), ram_ptr(src), length);
        ram_ptr(dst)[length] = 0;
        return;
    }
    // Wrapped source/destination ranges need a snapshot across both pieces.
    const std::string snapshot = ram_bytes(src, length);
    put_ram(what, dst, snapshot.c_str(), snapshot.size() + 1);
}

constexpr int kErrorUnknownThread = -407;
constexpr int kErrorUnknownSema = -408;
constexpr int kErrorUnknownEvent = -409;
constexpr int kErrorUnknownMbx = -410;
constexpr int kErrorUnknownFpl = -412;
constexpr int kErrorUnknownVpl = -411;
constexpr int kErrorWaitDelete = -425;
constexpr int kErrorSemaZero = -419;
constexpr int kErrorEventCondition = -421;
constexpr int kErrorMbxNone = -424;
constexpr int kErrorNoMemory = -400;
constexpr int kErrorUnknownModule = -202;
constexpr int kErrorIllegalObject = -201;

std::string format_words(std::uint32_t fmt_address, auto word) {
    const std::string fmt = ram_string(fmt_address, 1024);
    std::string out;
    for (std::size_t i = 0; i < fmt.size(); ++i) {
        if (fmt[i] != '%') { out += fmt[i]; continue; }
        std::string spec = "%";
        ++i;
        while (i < fmt.size() && std::strchr("-+ #0", fmt[i])) spec += fmt[i++];
        while (i < fmt.size() && (std::isdigit(static_cast<unsigned char>(fmt[i])) || fmt[i] == '.')) spec += fmt[i++];
        while (i < fmt.size() && (fmt[i] == 'l' || fmt[i] == 'h')) ++i;
        if (i >= fmt.size()) break;
        const char conv = fmt[i];
        char buf[512]{};
        switch (conv) {
        case 'd': case 'i': std::snprintf(buf, sizeof buf, (spec + "d").c_str(), static_cast<int>(word())); break;
        case 'u': std::snprintf(buf, sizeof buf, (spec + "u").c_str(), word()); break;
        case 'x': case 'X': case 'o': std::snprintf(buf, sizeof buf, (spec + conv).c_str(), word()); break;
        case 'p': std::snprintf(buf, sizeof buf, "%08x", word()); break;
        case 'c': std::snprintf(buf, sizeof buf, (spec + "c").c_str(), static_cast<int>(word())); break;
        case 's': std::snprintf(buf, sizeof buf, (spec + "s").c_str(), ram_string(word()).c_str()); break;
        case '%': std::snprintf(buf, sizeof buf, "%%"); break;
        default: std::snprintf(buf, sizeof buf, "%s%c", spec.c_str(), conv); break;
        }
        out += buf;
    }
    return out;
}

std::string format(Cpu &c, std::uint32_t fmt_address, int first) {
    return format_words(fmt_address, [&] { return arg(c, first++); });
}

// PS2_TTY_FRAME=1 writes the frame number in front of every line the IOP modules print, to find out when in the game they speak.
void print(const std::string &text) {
    static std::string line;
    static const bool with_frame = std::getenv("PS2_TTY_FRAME") != nullptr;
    for (char ch : text) {
        if (ch == '\n') {
            if (with_frame) std::fprintf(stderr, "[iop-tty f%llu] %s\n", static_cast<unsigned long long>(ps2::frames_run()), line.c_str());
            else std::fprintf(stderr, "[iop-tty] %s\n", line.c_str());
            line.clear();
        } else if (ch != '\r') {
            line += ch;
        }
    }
}

struct Sema {
    int count, max;
    std::uint32_t attr, option;
    std::deque<int> waiters;
};

struct EventFlag {
    std::uint32_t bits, attr, option;
    std::deque<int> waiters;
};

struct Mbx {
    std::uint32_t attr, option;
    std::deque<std::uint32_t> messages;
    std::deque<int> waiters;
};

struct Fpl {
    std::uint32_t attr, option, block_size, blocks, base;
    std::vector<std::uint32_t> free;
    std::deque<int> waiters;
};

struct VplWaiter {
    int thread;
    std::uint32_t size;
};

struct Vpl {
    std::uint32_t attr, option, base, size;
    std::map<std::uint32_t, std::uint32_t> blocks;
    std::deque<VplWaiter> waiters;
};

std::map<int, Vpl> g_vpls;

struct VblankHandler {
    int edge;
    std::uint32_t handler, arg;
};

std::map<int, Sema> g_semas;
std::map<int, EventFlag> g_events;
std::map<int, Mbx> g_mbxs;
std::map<int, Fpl> g_fpls;
std::map<std::uint32_t, std::set<std::uint32_t>> g_heaps;
std::vector<VblankHandler> g_vblank_handlers;
std::array<std::vector<int>, 2> g_vblank_waiters;
int g_next_object = 1;
std::uint64_t g_rotate_order = 1ull << 40;
std::uint32_t g_strtok_next = 0;
std::uint32_t g_next_hard_timer = 1;

template<class T>
T *object(Cpu &c, std::map<int, T> &objects, int missing) {
    const auto it = objects.find(static_cast<int>(arg(c, 0)));
    c.r[2] = it == objects.end() ? static_cast<std::uint32_t>(missing) : 0u;
    return it == objects.end() ? nullptr : &it->second;
}

// Only publish a waiter after block accepted the call. A guest interrupt
// handler can run with a current thread but cannot put it to sleep.
Thread *queue_wait(Cpu &c, WaitKind kind, int id, auto &queue) {
    block(c, kind, id);
    Thread *t = current();
    if (!t || in_interrupt() || !t->waiting(kind, id)) return nullptr;
    queue.push_back(t->id);
    return t;
}

void unlink_waiter(const Thread &t) {
    if (!t.waiting()) return;
    if (t.wait == kWaitSema) {
        if (auto it = g_semas.find(t.wait_id); it != g_semas.end()) std::erase(it->second.waiters, t.id);
    } else if (t.wait == kWaitEvent) {
        if (auto it = g_events.find(t.wait_id); it != g_events.end()) std::erase(it->second.waiters, t.id);
    } else if (t.wait == kWaitMbx) {
        if (auto it = g_mbxs.find(t.wait_id); it != g_mbxs.end()) std::erase(it->second.waiters, t.id);
    } else if (t.wait == kWaitFpl) {
        if (auto it = g_fpls.find(t.wait_id); it != g_fpls.end()) std::erase(it->second.waiters, t.id);
    } else if (t.wait == kWaitVpl) {
        if (auto it = g_vpls.find(t.wait_id); it != g_vpls.end())
            std::erase_if(it->second.waiters, [&](const VplWaiter &w) { return w.thread == t.id; });
    } else if (t.wait == kWaitVblank && (t.wait_id == 0 || t.wait_id == 1)) {
        std::erase(g_vblank_waiters[t.wait_id], t.id);
    }
}

// Saved queues can still contain IDs of terminated or restarted threads.
Thread *waiter(int tid, WaitKind kind, int id) {
    auto *t = tid ? thread(tid) : nullptr;
    return t && t->waiting(kind, id) ? t : nullptr;
}

void delete_object(Cpu &c, auto &objects, WaitKind kind, int missing) {
    auto entry = objects.extract(static_cast<int>(arg(c, 0)));
    c.r[2] = entry ? 0u : static_cast<std::uint32_t>(missing);
    if (!entry) return;
    for (int tid : entry.mapped().waiters)
        if (Thread *t = waiter(tid, kind, entry.key())) wake(*t, static_cast<std::uint32_t>(kErrorWaitDelete));
    if (kind == kWaitSema) reschedule();
}

// wake() makes the thread ready and requests a switch. The kernel defers
// the switch while in an interrupt, so both export variants share a handler.
constexpr auto signal_sema = [](Cpu &c) {
    auto *s = object(c, g_semas, kErrorUnknownSema);
    if (!s) return;
    while (!s->waiters.empty()) {
        Thread *t = waiter(s->waiters.front(), kWaitSema, static_cast<int>(arg(c, 0)));
        s->waiters.pop_front();
        if (t) return wake(*t, 0);
    }
    if (s->count < s->max || s->max <= 0) ++s->count;
};

bool take_event(EventFlag &e, std::uint32_t bits, std::uint32_t mode, std::uint32_t result_ptr) {
    if ((mode & 1u) ? !(e.bits & bits) : (e.bits & bits) != bits) return false;
    if (result_ptr) write32(result_ptr, e.bits);
    if (mode & 0x10u) e.bits &= ~bits;
    if (mode & 0x20u) e.bits = 0;
    return true;
}

constexpr auto set_event = [](Cpu &c) {
    auto *e = object(c, g_events, kErrorUnknownEvent);
    if (!e) return;
    e->bits |= arg(c, 1);
    std::erase_if(e->waiters, [&](int tid) {
        Thread *t = waiter(tid, kWaitEvent, static_cast<int>(arg(c, 0)));
        if (!t) return true;
        if (!take_event(*e, t->event_bits, t->event_mode, t->event_result)) return false;
        wake(*t, 0);
        return true;
    });
};

void send_mbx(Cpu &c, int id, std::uint32_t message, bool from_interrupt) {
    auto it = g_mbxs.find(id);
    if (it == g_mbxs.end()) { c.r[2] = static_cast<std::uint32_t>(kErrorUnknownMbx); return; }
    Mbx &m = it->second;
    c.r[2] = 0;
    while (!m.waiters.empty()) {
        auto *th = waiter(m.waiters.front(), kWaitMbx, id);
        m.waiters.pop_front();
        if (!th) continue;
        if (th->message_out) write32(th->message_out, message);
        wake(*th, 0);
        if (!from_interrupt) reschedule();
        return;
    }
    m.messages.push_back(message);
}

struct HardTimer {
    std::uint32_t compare = 0, handler = 0, common = 0, source = 1, prescale = 1;
    bool running = false;
    std::uint64_t generation = 0;
};
std::map<std::uint32_t, HardTimer> g_hard_timers;
std::map<std::uint32_t, std::uint64_t> g_hard_timer_start;

std::uint64_t timer_cycles(const HardTimer &t, std::uint32_t ticks) {
    const std::uint64_t per_tick = (t.source & 4u) ? 2343u : std::max<std::uint32_t>(t.prescale, 1u);
    return std::max<std::uint64_t>(static_cast<std::uint64_t>(ticks) * per_tick, 1u);
}

void arm_hard_timer(std::uint32_t id);

// A hardware timer a game sets up with the low-level calls (AllocHardTimer, SetTimerCompare, SetTimerMode, then an interrupt handler
// on the timer's line) counts at once and raises its interrupt when the counter reaches the compare value (mode bit 4), again and
// again with the repeat bit (bit 6). Lines: the 16-bit timers use 4 to 6, the 32-bit ones 14 to 16 (the IOP's root counters).
// The call numbers and mode bits are those of ps2sdk's timrman (iop/kernel/include/timrman.h, AFL-2.0); Zone of the Enders' IOP_MAIN.IRX
// uses a 5 ms timer this way (compare 0x2D000, mode 0x158) to wake its worker thread.
struct IrqTimer {
    std::uint32_t compare = 0, mode = 0, source = 1, prescale = 1, line = 14;
    std::uint64_t generation = 0;
};
std::map<std::uint32_t, IrqTimer> g_irq_timers;
// The "compare value reached" flag (0x800) of the timers' mode register, which GetTimerStatus returns and clears. Kept apart from
// IrqTimer so that struct, and with it the save-state layout, stays as it was; a flag that was set at the moment of a save is lost.
std::map<std::uint32_t, std::uint32_t> g_irq_timer_reached;
std::uint32_t g_irq_timers_16 = 0, g_irq_timers_32 = 0;

void arm_irq_timer(std::uint32_t id) {
    IrqTimer &t = g_irq_timers[id];
    const std::uint64_t generation = ++t.generation;
    if (!(t.mode & 0x10u) || !t.compare) return;
    const std::uint64_t per_tick = (t.source & 4u) ? 2343u : std::max<std::uint32_t>(t.prescale, 1u);
    schedule(now() + static_cast<std::uint64_t>(t.compare) * per_tick, Job{kJobHardTimer, id | 0x80000000u, static_cast<std::uint32_t>(generation), static_cast<std::uint32_t>(generation >> 32)});
}

void fire_irq_timer(std::uint32_t id, std::uint64_t generation) {
    const auto it = g_irq_timers.find(id);
    if (it == g_irq_timers.end() || it->second.generation != generation) return;
    g_irq_timer_reached[id] |= 0x800u;
    hw::raise_interrupt(it->second.line);
    if (it->second.mode & 0x40u) arm_irq_timer(id);
}

std::uint32_t hard_timer_counter(std::uint32_t id) {
    const auto it = g_hard_timers.find(id);
    if (it == g_hard_timers.end()) return 0;
    const std::uint64_t start = g_hard_timer_start.try_emplace(id, now()).first->second;
    return static_cast<std::uint32_t>((now() - start) / timer_cycles(it->second, 1));
}

void fire_hard_timer(std::uint32_t id, std::uint64_t generation) {
    if (id & 0x80000000u) {
        fire_irq_timer(id & 0x7FFFFFFFu, generation);
        return;
    }
    auto it = g_hard_timers.find(id);
    if (it == g_hard_timers.end() || !it->second.running || it->second.generation != generation || !it->second.handler) return;
    const std::uint32_t next = call_guest(it->second.handler, it->second.common);
    it = g_hard_timers.find(id);
    if (it == g_hard_timers.end() || !it->second.running || it->second.generation != generation) return;
    if (!next) {
        it->second.running = false;
        return;
    }
    it->second.compare = next;
    arm_hard_timer(id);
}

void arm_hard_timer(std::uint32_t id) {
    HardTimer &t = g_hard_timers[id];
    const std::uint64_t generation = ++t.generation;
    if (!t.running || !t.handler || !t.compare) return;
    schedule(now() + timer_cycles(t, t.compare), Job{kJobHardTimer, id, static_cast<std::uint32_t>(generation), static_cast<std::uint32_t>(generation >> 32)});
}

void write_words(std::uint32_t p, auto... words) {
    for (auto value : {static_cast<std::uint32_t>(words)...}) {
        write32(p, value);
        p += 4;
    }
}

void write_clock(std::uint32_t p, std::uint64_t cycles) {
    write_words(p, cycles, cycles >> 32);
}

std::uint64_t read_clock(std::uint32_t p) {
    return read32(p) | (static_cast<std::uint64_t>(read32(p + 4)) << 32);
}

Thread *target_thread(Cpu &c) {
    auto *t = thread(static_cast<int>(arg(c, 0)));
    c.r[2] = t ? 0u : static_cast<std::uint32_t>(kErrorUnknownThread);
    return t;
}

// The installed import table omits optional IRX exports whose state
// (mailboxes, timer registers, borrowed module IDs) cannot be checkpointed.
// Keep their original relative ordering in the dynamic loader.
void dynamic_export(const char *library, std::uint32_t ordinal, const char *name, HleFunction fn) {
    if constexpr (has_dynamic_modules) def(library, ordinal, name, fn);
}

void install_sysmem() {
    def("sysmem", 4, "AllocSysMemory", [](Cpu &c) { c.r[2] = alloc(arg(c, 1), static_cast<int>(arg(c, 0)), arg(c, 2)); });
    def("sysmem", 5, "FreeSysMemory", [](Cpu &c) { free(arg(c, 0)); c.r[2] = 0; });
    dynamic_export("sysmem", 6, "QueryMemSize", [](Cpu &c) { c.r[2] = kRamSize; });
    dynamic_export("sysmem", 7, "QueryMaxFreeMemSize", [](Cpu &c) { c.r[2] = free_max(); });
    dynamic_export("sysmem", 8, "QueryTotalFreeMemSize", [](Cpu &c) { c.r[2] = free_total(); });
    dynamic_export("sysmem", 9, "QueryBlockTopAddress", [](Cpu &c) { c.r[2] = arg(c, 0); });
    dynamic_export("sysmem", 10, "QueryBlockSize", fixed_result<0>);
    def("sysmem", 14, "Kprintf", [](Cpu &c) { print(format(c, arg(c, 0), 1)); c.r[2] = 0; });
}

void install_loadcore() {
    dynamic_export("loadcore", 4, "FlushIcache", fixed_result<0>);
    def("loadcore", 5, "FlushDcache", fixed_result<0>);
    def("loadcore", 6, "RegisterLibraryEntries", [](Cpu &c) {
        const std::uint32_t table = arg(c, 0);
        register_library(ram_string(table + 12, 8), table);
        c.r[2] = 0;
    });
    def("loadcore", 7, "ReleaseLibraryEntries", fixed_result<0>);
    dynamic_export("loadcore", 12, "QueryBootMode", fixed_result<0>);
    dynamic_export("loadcore", 27, "SetRebootTimeLibraryHandlingMode", fixed_result<0>);
}

void install_intrman() {
    def("intrman", 4, "RegisterIntrHandler", [](Cpu &c) {
        register_interrupt(arg(c, 0), arg(c, 2), arg(c, 3), arg(c, 1));
        c.r[2] = 0;
    });
    def("intrman", 5, "ReleaseIntrHandler", [](Cpu &c) { release_interrupt(arg(c, 0)); c.r[2] = 0; });
    def("intrman", 6, "EnableIntr", [](Cpu &c) { enable_interrupt(arg(c, 0), true); c.r[2] = 0; });
    def("intrman", 7, "DisableIntr", [](Cpu &c) {
        enable_interrupt(arg(c, 0), false);
        if (arg(c, 1)) write32(arg(c, 1), arg(c, 0));
        c.r[2] = 0;
    });
    def("intrman", 8, "CpuDisableIntr", [](Cpu &c) { interrupt_state(true); c.r[2] = 0; });
    def("intrman", 9, "CpuEnableIntr", [](Cpu &c) { interrupt_state(false); c.r[2] = 0; });
    def("intrman", 17, "CpuSuspendIntr", [](Cpu &c) {
        const bool was = interrupts_suspended();
        if (arg(c, 0)) write32(arg(c, 0), was ? 0u : 1u);
        interrupt_state(true);
        c.r[2] = was ? static_cast<std::uint32_t>(-102) : 0u;
    });
    def("intrman", 18, "CpuResumeIntr", [](Cpu &c) {
        interrupt_state(arg(c, 0) == 0);
        c.r[2] = 0;
    });
    def("intrman", 23, "QueryIntrContext", [](Cpu &c) { c.r[2] = in_interrupt() ? 1u : 0u; });
}

// thbase, the IOP thread manager. The export numbers and names are those of ps2sdk's thread manager
// (iop/system/threadman/src/exports.tab, AFL-2.0): 3 GetThreadmanData, 4 CreateThread ... 41 GetSystemStatusFlag, and from export
// version 1.2 on (iop/system/threadman/include/xthbase.h) 42 GetThreadCurrentPriority, 43 GetSystemTimeLow, 44 ReferSystemStatus,
// 45 ReferThreadRunStatus, 46 GetThreadStackFreeSize, 47 GetThreadmanIdList. Argument layouts, constants and error codes come from
// ps2sdk's thbase.h, xthbase.h, kerr.h and thbase.c; where ps2sdk only has a stub or keeps no such statistics, the comment says so.

// The wait types of ps2sdk thbase.h (TSW_*) for the wait kinds of this kernel.
int sdk_wait_type(WaitKind kind) {
    switch (kind) {
    case kWaitNone: return 0;
    case kWaitSleep: return 1;
    case kWaitDelay: return 2;
    case kWaitSema: return 3;
    case kWaitEvent: return 4;
    case kWaitMbx: return 5;
    case kWaitVpl: return 6;
    case kWaitFpl: return 7;
    default: return 1;  // the waits this kernel uses inside its own libraries (vblank, SIF RPC): a sleep as far as a game can tell
    }
}

void install_thbase() {
    def("thbase", 4, "CreateThread", [](Cpu &c) {
        const std::uint32_t p = arg(c, 0);
        c.r[2] = static_cast<std::uint32_t>(create_thread(read32(p + 8), read32(p + 12), static_cast<int>(read32(p + 16)), c.r[28], read32(p), read32(p + 4)));
    });
    def("thbase", 5, "DeleteThread", [](Cpu &c) {
        if (auto *t = target_thread(c); t && !delete_thread(t->id)) c.r[2] = static_cast<std::uint32_t>(-414);
    });
    def("thbase", 6, "StartThread", [](Cpu &c) {
        if (auto *t = target_thread(c)) {
            unlink_waiter(*t);
            start_thread(t->id, arg(c, 1));
        }
    });
    dynamic_export("thbase", 7, "StartThreadArgs", [](Cpu &c) {
        Thread *t = thread(static_cast<int>(arg(c, 0)));
        if (!t) { c.r[2] = static_cast<std::uint32_t>(kErrorUnknownThread); return; }
        unlink_waiter(*t);
        start_thread(t->id, arg(c, 1), arg(c, 2));
        c.r[2] = 0;
    });
    def("thbase", 8, "ExitThread", exit_thread);
    dynamic_export("thbase", 9, "ExitDeleteThread", [](Cpu &c) {
        Thread *t = current();
        const int id = t ? t->id : 0;
        exit_thread(c);
        if (id) schedule(now() + 1, Job{kJobDeleteThread, static_cast<std::uint32_t>(id)});
    });
    auto terminate = [](Cpu &c) {
        if (auto *t = target_thread(c); t && t != current()) {
            unlink_waiter(*t);
            t->status = kDormant;
            t->wait = kWaitNone;
        }
    };
    def("thbase", 10, "TerminateThread", terminate);
    dynamic_export("thbase", 11, "iTerminateThread", terminate);
    dynamic_export("thbase", 12, "DisableDispatchThread", fixed_result<0>);
    dynamic_export("thbase", 13, "EnableDispatchThread", fixed_result<0>);
    auto change_priority = [](Cpu &c) {
        if (auto *t = target_thread(c)) {
            const int prio = static_cast<int>(arg(c, 1));
            t->priority = prio ? prio : t->init_priority;
            reschedule();
        }
    };
    def("thbase", 14, "ChangeThreadPriority", change_priority);
    dynamic_export("thbase", 15, "iChangeThreadPriority", change_priority);
    auto rotate = [](Cpu &c) {
        Thread *t = current();
        if (t && (arg(c, 0) == 0 || static_cast<int>(arg(c, 0)) == t->priority)) {
            t->order = ++g_rotate_order;
            reschedule();
        }
        c.r[2] = 0;
    };
    dynamic_export("thbase", 16, "RotateThreadReadyQueue", rotate);
    dynamic_export("thbase", 17, "iRotateThreadReadyQueue", rotate);
    auto release_wait = [](Cpu &c) {
        Thread *t = thread(static_cast<int>(arg(c, 0)));
        if (t) {
            unlink_waiter(*t);
            wake(*t, static_cast<std::uint32_t>(-418));
            reschedule();
        }
        c.r[2] = t ? 0u : static_cast<std::uint32_t>(kErrorUnknownThread);
    };
    dynamic_export("thbase", 18, "ReleaseWaitThread", release_wait);
    dynamic_export("thbase", 19, "iReleaseWaitThread", release_wait);
    def("thbase", 20, "GetThreadId", [](Cpu &c) { c.r[2] = current() ? static_cast<std::uint32_t>(current()->id) : 0u; });
    dynamic_export("thbase", 21, "CheckThreadStack", [](Cpu &c) { c.r[2] = 0x1000; });
    auto refer = [](Cpu &c) {
        if (auto *t = target_thread(c); t && arg(c, 1))
            write_words(arg(c, 1), t->attr, t->option, t->status, t->entry, t->stack, t->stack_size, t->gp,
                        t->init_priority, t->priority, t->waiting() ? sdk_wait_type(t->wait) : 0, t->wait_id, t->wakeups);
    };
    def("thbase", 22, "ReferThreadStatus", refer);
    dynamic_export("thbase", 23, "iReferThreadStatus", refer);
    def("thbase", 24, "SleepThread", [](Cpu &c) {
        Thread *t = current();
        c.r[2] = 0;
        if (t && t->wakeups > 0) { --t->wakeups; return; }
        block(c, kWaitSleep, 0);
    });
    auto wakeup = [](Cpu &c) {
        if (auto *t = target_thread(c)) {
            if (t->waiting(kWaitSleep)) wake(*t, 0);
            else ++t->wakeups;
        }
    };
    dynamic_export("thbase", 25, "WakeupThread", wakeup);
    def("thbase", 26, "iWakeupThread", wakeup);
    auto cancel_wakeup = [](Cpu &c) {
        Thread *t = thread(static_cast<int>(arg(c, 0)));
        c.r[2] = t ? static_cast<std::uint32_t>(t->wakeups) : static_cast<std::uint32_t>(kErrorUnknownThread);
        if (t) t->wakeups = 0;
    };
    dynamic_export("thbase", 27, "CancelWakeupThread", cancel_wakeup);
    dynamic_export("thbase", 28, "iCancelWakeupThread", cancel_wakeup);
    // SuspendThread / ResumeThread (and the i- variants for interrupt handlers). ps2sdk's own thread manager only has stubs that
    // return KE_ERROR here, so the behaviour is that of the console's thread manager as its documentation describes it: a ready or
    // running thread becomes SUSPEND, a waiting one WAIT-SUSPEND (it stays suspended when the wait ends); a dormant thread gives
    // KE_DORMANT, a thread that is suspended already KE_ERROR; thid 0 (TH_SELF) is not allowed (KE_ILLEGAL_THID, as in
    // StartThread of thbase.c). ResumeThread on a thread that is not suspended gives KE_NOT_SUSPEND.
    auto suspend = [](Cpu &c) {
        const int id = static_cast<int>(arg(c, 0));
        if (id == 0) { c.r[2] = static_cast<std::uint32_t>(-406); return; }
        Thread *t = thread(id);
        if (!t) { c.r[2] = static_cast<std::uint32_t>(kErrorUnknownThread); return; }
        c.r[2] = 0;
        switch (t->status) {
        case kDormant: c.r[2] = static_cast<std::uint32_t>(-413); break;
        case kSuspend:
        case kWaitSuspend: c.r[2] = static_cast<std::uint32_t>(-1); break;
        case kWait: t->status = kWaitSuspend; break;
        default:
            t->status = kSuspend;
            reschedule();
            break;
        }
    };
    auto resume = [](Cpu &c) {
        const int id = static_cast<int>(arg(c, 0));
        if (id == 0) { c.r[2] = static_cast<std::uint32_t>(-406); return; }
        Thread *t = thread(id);
        if (!t) { c.r[2] = static_cast<std::uint32_t>(kErrorUnknownThread); return; }
        c.r[2] = 0;
        if (t->status == kSuspend) ready(*t);
        else if (t->status == kWaitSuspend) t->status = kWait;
        else c.r[2] = static_cast<std::uint32_t>(-415);
    };
    dynamic_export("thbase", 29, "SuspendThread", suspend);
    dynamic_export("thbase", 30, "iSuspendThread", suspend);
    dynamic_export("thbase", 31, "ResumeThread", resume);
    dynamic_export("thbase", 32, "iResumeThread", resume);
    def("thbase", 33, "DelayThread", [](Cpu &c) {
        c.r[2] = 0;
        Thread *t = current();
        if (!t || in_interrupt()) return;
        block(c, kWaitDelay, 0);
        // ready() assigns a fresh order on every restart. A pending delay
        // belongs only to the execution that scheduled it.
        const Job job{kJobDelayWake, static_cast<std::uint32_t>(t->id), static_cast<std::uint32_t>(t->order),
                      static_cast<std::uint32_t>(t->order >> 32)};
        schedule(now() + std::max<std::uint64_t>(1, usec_to_cycles(arg(c, 0))), job);
    });
    def("thbase", 34, "GetSystemTime", [](Cpu &c) { write_clock(arg(c, 0), now()); c.r[2] = 0; });
    auto set_alarm = [](Cpu &c) {
        const auto delay = read_clock(arg(c, 0));
        schedule(now() + std::max<std::uint64_t>(1, delay), alarm_job(arg(c, 1), arg(c, 2)));
        c.r[2] = 0;
    };
    dynamic_export("thbase", 35, "SetAlarm", set_alarm);
    def("thbase", 36, "iSetAlarm", set_alarm);
    auto cancel_alarm = [](Cpu &c) {
        cancel_alarm_jobs(arg(c, 0), arg(c, 1));
        c.r[2] = 0;
    };
    def("thbase", 37, "CancelAlarm", cancel_alarm);
    def("thbase", 38, "iCancelAlarm", cancel_alarm);
    def("thbase", 39, "USec2SysClock", [](Cpu &c) { write_clock(arg(c, 1), usec_to_cycles(arg(c, 0))); c.r[2] = 0; });
    def("thbase", 40, "SysClock2USec", [](Cpu &c) {
        const std::uint64_t usec = read_clock(arg(c, 0)) * 1000u / 36864u;
        write32(arg(c, 1), static_cast<std::uint32_t>(usec / 1000000u));
        write32(arg(c, 2), static_cast<std::uint32_t>(usec % 1000000u));
        c.r[2] = 0;
    });
    dynamic_export("thbase", 41, "GetSystemStatusFlag", fixed_result<0>);
    dynamic_export("thbase", 43, "GetSystemTimeLow", [](Cpu &c) { c.r[2] = static_cast<std::uint32_t>(now()); });

    // 42 GetThreadCurrentPriority: KE_ILLEGAL_CONTEXT inside an interrupt handler, else the running thread's current priority
    // (thbase.c). With no thread running the idle thread is meant, whose priority is 127 (CreateThread refuses anything above 126).
    dynamic_export("thbase", 42, "GetThreadCurrentPriority", [](Cpu &c) {
        if (in_interrupt()) { c.r[2] = static_cast<std::uint32_t>(-100); return; }
        const Thread *t = current();
        c.r[2] = static_cast<std::uint32_t>(t ? t->priority : 127);
    });

    // 44 ReferSystemStatus(info, size): size below sizeof(iop_sys_status_t) (0x40) gives KE_ERROR; else `size` bytes are zeroed and
    // status (0 in a thread, 3 with interrupts disabled, 4 in an interrupt handler), systemLowTimerWidth (32), idleClocks, kernelClocks,
    // comesOutOfIdleCount and threadSwitchCount are filled (thbase.c). This kernel keeps no clock statistics, so those stay 0.
    dynamic_export("thbase", 44, "ReferSystemStatus", [](Cpu &c) {
        const std::uint32_t p = arg(c, 0), size = arg(c, 1);
        if (size < 0x40u) { c.r[2] = static_cast<std::uint32_t>(-1); return; }
        for (std::uint32_t i = 0; i < std::min(size, kRamSize); i += 4) write32(p + i, 0);
        write32(p + 0, in_interrupt() ? 4u : (interrupts_suspended() ? 3u : 0u));
        write32(p + 4, 32);
        write32(p + 28, static_cast<std::uint32_t>(switch_count()));
        c.r[2] = 0;
    });

    // 45 ReferThreadRunStatus(thid, stat, size): KE_ILLEGAL_CONTEXT in an interrupt handler, KE_UNKNOWN_THID for a bad id (0 means the
    // running thread), KE_ILLEGAL_SIZE (-432) when size is below sizeof(iop_thread_run_status_t) (0x2C). Layout (thbase.h):
    // status, currentPriority, waitType, waitId, wakeupCount, regContext, runClocks (lo, hi), intrPreemptCount, threadPreemptCount,
    // releaseCount. The register context and the run statistics are not kept here and read 0.
    dynamic_export("thbase", 45, "ReferThreadRunStatus", [](Cpu &c) {
        if (in_interrupt()) { c.r[2] = static_cast<std::uint32_t>(-100); return; }
        const int id = static_cast<int>(arg(c, 0));
        const std::uint32_t p = arg(c, 1), size = arg(c, 2);
        Thread *t = id < 0 ? nullptr : thread(id);
        if (!t) { c.r[2] = static_cast<std::uint32_t>(kErrorUnknownThread); return; }
        if (size < 0x2Cu) { c.r[2] = static_cast<std::uint32_t>(-432); return; }
        for (std::uint32_t i = 0; i < std::min(size, kRamSize); i += 4) write32(p + i, 0);
        write32(p + 0, static_cast<std::uint32_t>(t->status));
        write32(p + 4, static_cast<std::uint32_t>(t->priority));
        if (t->waiting()) {
            write32(p + 8, static_cast<std::uint32_t>(sdk_wait_type(t->wait)));
            write32(p + 12, static_cast<std::uint32_t>(t->wait_id));
        }
        write32(p + 16, static_cast<std::uint32_t>(t->wakeups));
        c.r[2] = 0;
    });

    // 46 GetThreadStackFreeSize(thid): KE_ILLEGAL_CONTEXT in an interrupt handler, KE_UNKNOWN_THID for a bad id (0 means the running
    // thread). The console's thread manager fills a new stack with 0xFF and returns how much of it was never touched. This kernel
    // does not fill stacks (a game can depend on what is in there), so it returns the room that is left below the thread's stack
    // pointer: the same figure at the moment of the call, never smaller than the console's lowest-ever figure.
    dynamic_export("thbase", 46, "GetThreadStackFreeSize", [](Cpu &c) {
        if (in_interrupt()) { c.r[2] = static_cast<std::uint32_t>(-100); return; }
        const int id = static_cast<int>(arg(c, 0));
        Thread *t = id < 0 ? nullptr : thread(id);
        if (!t) { c.r[2] = static_cast<std::uint32_t>(kErrorUnknownThread); return; }
        std::uint32_t free_bytes = t->stack_size;
        if (t->status != kDormant) {
            const std::uint32_t sp = t == current() ? c.r[29] : t->context.r[29];
            if (sp >= t->stack && sp <= t->stack + t->stack_size) free_bytes = sp - t->stack;
        }
        c.r[2] = free_bytes;
    });

    // 47 GetThreadmanIdList(type, buf, bufsize, *count): writes up to bufsize ids to buf and returns how many it wrote; *count (if
    // not NULL) gets the number that exist. type 1..9 is TMID_Thread, Semaphore, EventFlag, Mbox, Vpl, Fpl, SleepThread, DelayThread,
    // DormantThread (xthbase.h); any other value is the id of a semaphore, event flag, mailbox, variable or fixed pool and lists the
    // threads waiting on it, KE_ILLEGAL_TYPE (-431) when it is none of those (thbase.c). Object ids here are small numbers, so the
    // first nine objects of a game share their id with a TMID_ type; the type wins, as the ids of the console are far above 9.
    dynamic_export("thbase", 47, "GetThreadmanIdList", [](Cpu &c) {
        if (in_interrupt()) { c.r[2] = static_cast<std::uint32_t>(-100); return; }
        const int type = static_cast<int>(arg(c, 0));
        const std::uint32_t buf = arg(c, 1), count_at = arg(c, 3);
        const int capacity = static_cast<int>(arg(c, 2));
        std::vector<int> ids;
        const auto threads_where = [&ids](const std::function<bool(const Thread &)> &pick) {
            for (const int id : thread_ids())
                if (const Thread *t = thread(id); t && pick(*t)) ids.push_back(id);
        };
        const auto keys = [&ids](const auto &objects) {
            for (const auto &entry : objects) ids.push_back(entry.first);
        };
        switch (type) {
        case 1: threads_where([](const Thread &) { return true; }); break;
        case 2: keys(g_semas); break;
        case 3: keys(g_events); break;
        case 4: keys(g_mbxs); break;
        case 5: keys(g_vpls); break;
        case 6: keys(g_fpls); break;
        case 7: threads_where([](const Thread &t) { return t.waiting(kWaitSleep); }); break;
        case 8: threads_where([](const Thread &t) { return t.waiting(kWaitDelay); }); break;
        case 9: threads_where([](const Thread &t) { return t.status == kDormant; }); break;
        default: {
            WaitKind kind = kWaitNone;
            if (g_semas.count(type)) kind = kWaitSema;
            else if (g_events.count(type)) kind = kWaitEvent;
            else if (g_mbxs.count(type)) kind = kWaitMbx;
            else if (g_vpls.count(type)) kind = kWaitVpl;
            else if (g_fpls.count(type)) kind = kWaitFpl;
            if (kind == kWaitNone) { c.r[2] = static_cast<std::uint32_t>(-431); return; }
            threads_where([kind, type](const Thread &t) { return t.waiting(kind, type); });
        }
        }
        int written = 0;
        for (const int id : ids) {
            if (written >= capacity) break;
            write32(buf + 4u * static_cast<std::uint32_t>(written), static_cast<std::uint32_t>(id));
            ++written;
        }
        if (count_at) write32(count_at, static_cast<std::uint32_t>(ids.size()));
        c.r[2] = static_cast<std::uint32_t>(written);
    });
}

void install_thsemap() {
    def("thsemap", 4, "CreateSema", [](Cpu &c) {
        const std::uint32_t p = arg(c, 0);
        const int id = g_next_object++;
        g_semas[id] = Sema{static_cast<int>(read32(p + 8)), static_cast<int>(read32(p + 12)), read32(p), read32(p + 4), {}};
        c.r[2] = static_cast<std::uint32_t>(id);
    });
    def("thsemap", 5, "DeleteSema", [](Cpu &c) { delete_object(c, g_semas, kWaitSema, kErrorUnknownSema); });
    def("thsemap", 6, "SignalSema", signal_sema);
    def("thsemap", 7, "iSignalSema", signal_sema);
    def("thsemap", 8, "WaitSema", [](Cpu &c) {
        if (auto *s = object(c, g_semas, kErrorUnknownSema)) {
            if (s->count > 0) --s->count;
            else queue_wait(c, kWaitSema, static_cast<int>(arg(c, 0)), s->waiters);
        }
    });
    dynamic_export("thsemap", 9, "PollSema", [](Cpu &c) {
        auto it = g_semas.find(static_cast<int>(arg(c, 0)));
        if (it == g_semas.end()) { c.r[2] = static_cast<std::uint32_t>(kErrorUnknownSema); return; }
        if (it->second.count > 0) { --it->second.count; c.r[2] = 0; }
        else c.r[2] = static_cast<std::uint32_t>(kErrorSemaZero);
    });
    auto refer = [](Cpu &c) {
        auto it = g_semas.find(static_cast<int>(arg(c, 0)));
        if (it == g_semas.end()) { c.r[2] = static_cast<std::uint32_t>(kErrorUnknownSema); return; }
        const std::uint32_t p = arg(c, 1);
        write32(p + 0, it->second.attr);
        write32(p + 4, it->second.option);
        write32(p + 8, 0);
        write32(p + 12, static_cast<std::uint32_t>(it->second.max));
        write32(p + 16, static_cast<std::uint32_t>(it->second.count));
        write32(p + 20, static_cast<std::uint32_t>(it->second.waiters.size()));
        c.r[2] = 0;
    };
    dynamic_export("thsemap", 11, "ReferSemaStatus", refer);
    dynamic_export("thsemap", 12, "iReferSemaStatus", refer);
}

void install_thevent() {
    def("thevent", 4, "CreateEventFlag", [](Cpu &c) {
        const std::uint32_t p = arg(c, 0);
        const int id = g_next_object++;
        g_events[id] = EventFlag{read32(p + 8), read32(p), read32(p + 4), {}};
        c.r[2] = static_cast<std::uint32_t>(id);
    });
    def("thevent", 5, "DeleteEventFlag", [](Cpu &c) { delete_object(c, g_events, kWaitEvent, kErrorUnknownEvent); });
    def("thevent", 6, "SetEventFlag", set_event);
    def("thevent", 7, "iSetEventFlag", set_event);
    auto clear = [](Cpu &c) {
        if (auto *e = object(c, g_events, kErrorUnknownEvent)) e->bits &= arg(c, 1);
    };
    def("thevent", 8, "ClearEventFlag", clear);
    def("thevent", 9, "iClearEventFlag", clear);
    def("thevent", 10, "WaitEventFlag", [](Cpu &c) {
        auto *e = object(c, g_events, kErrorUnknownEvent);
        if (!e || take_event(*e, arg(c, 1), arg(c, 2), arg(c, 3))) return;
        if (auto *t = queue_wait(c, kWaitEvent, static_cast<int>(arg(c, 0)), e->waiters)) {
            t->event_bits = arg(c, 1);
            t->event_mode = arg(c, 2);
            t->event_result = arg(c, 3);
        }
    });
    auto poll = [](Cpu &c) {
        auto it = g_events.find(static_cast<int>(arg(c, 0)));
        if (it == g_events.end()) { c.r[2] = static_cast<std::uint32_t>(kErrorUnknownEvent); return; }
        c.r[2] = take_event(it->second, arg(c, 1), arg(c, 2), arg(c, 3))
            ? 0u : static_cast<std::uint32_t>(kErrorEventCondition);
    };
    dynamic_export("thevent", 11, "PollEventFlag", poll);
    dynamic_export("thevent", 12, "iPollEventFlag", poll);
    auto refer = [](Cpu &c) {
        auto it = g_events.find(static_cast<int>(arg(c, 0)));
        if (it == g_events.end()) { c.r[2] = static_cast<std::uint32_t>(kErrorUnknownEvent); return; }
        const std::uint32_t p = arg(c, 1);
        write32(p + 0, it->second.attr);
        write32(p + 4, it->second.option);
        write32(p + 8, 0);
        write32(p + 12, it->second.bits);
        write32(p + 16, static_cast<std::uint32_t>(it->second.waiters.size()));
        c.r[2] = 0;
    };
    def("thevent", 13, "ReferEventFlagStatus", refer);
    dynamic_export("thevent", 14, "iReferEventFlagStatus", refer);
}

void install_thmsgbx() {
    def("thmsgbx", 4, "CreateMbx", [](Cpu &c) {
        const std::uint32_t p = arg(c, 0);
        const int id = g_next_object++;
        g_mbxs[id] = Mbx{read32(p), read32(p + 4), {}, {}};
        c.r[2] = static_cast<std::uint32_t>(id);
    });
    def("thmsgbx", 5, "DeleteMbx", [](Cpu &c) { g_mbxs.erase(static_cast<int>(arg(c, 0))); c.r[2] = 0; });
    def("thmsgbx", 6, "SendMbx", [](Cpu &c) { send_mbx(c, static_cast<int>(arg(c, 0)), arg(c, 1), false); });
    def("thmsgbx", 7, "iSendMbx", [](Cpu &c) { send_mbx(c, static_cast<int>(arg(c, 0)), arg(c, 1), true); });
    def("thmsgbx", 8, "ReceiveMbx", [](Cpu &c) {
        auto it = g_mbxs.find(static_cast<int>(arg(c, 1)));
        if (it == g_mbxs.end()) { c.r[2] = static_cast<std::uint32_t>(kErrorUnknownMbx); return; }
        c.r[2] = 0;
        if (!it->second.messages.empty()) {
            write32(arg(c, 0), it->second.messages.front());
            it->second.messages.pop_front();
            return;
        }
        if (auto *t = queue_wait(c, kWaitMbx, it->first, it->second.waiters)) t->message_out = arg(c, 0);
    });
    def("thmsgbx", 9, "PollMbx", [](Cpu &c) {
        auto it = g_mbxs.find(static_cast<int>(arg(c, 1)));
        if (it == g_mbxs.end()) { c.r[2] = static_cast<std::uint32_t>(kErrorUnknownMbx); return; }
        if (it->second.messages.empty()) { c.r[2] = static_cast<std::uint32_t>(kErrorMbxNone); return; }
        write32(arg(c, 0), it->second.messages.front());
        it->second.messages.pop_front();
        c.r[2] = 0;
    });
    auto refer = [](Cpu &c) {
        const auto it = g_mbxs.find(static_cast<int>(arg(c, 0)));
        if (it == g_mbxs.end()) { c.r[2] = static_cast<std::uint32_t>(kErrorUnknownMbx); return; }
        const std::uint32_t status = arg(c, 1);
        write32(status + 0u, it->second.attr);
        write32(status + 4u, it->second.option);
        write32(status + 8u, static_cast<std::uint32_t>(it->second.waiters.size()));
        write32(status + 12u, static_cast<std::uint32_t>(it->second.messages.size()));
        write32(status + 16u, it->second.messages.empty() ? 0u : it->second.messages.front());
        write32(status + 20u, 0u);
        write32(status + 24u, 0u);
        c.r[2] = 0;
    };
    def("thmsgbx", 11, "ReferMbxStatus", refer);
    def("thmsgbx", 12, "iReferMbxStatus", refer);
}

void install_thfpool() {
    def("thfpool", 4, "CreateFpl", [](Cpu &c) {
        const std::uint32_t p = arg(c, 0);
        Fpl f{read32(p), read32(p + 4), (read32(p + 8) + 3u) & ~3u, read32(p + 12), 0, {}, {}};
        f.base = alloc(f.block_size * f.blocks);
        if (!f.base) { c.r[2] = static_cast<std::uint32_t>(kErrorNoMemory); return; }
        for (std::uint32_t i = f.blocks; i-- > 0;) f.free.push_back(f.base + i * f.block_size);
        const int id = g_next_object++;
        g_fpls[id] = f;
        c.r[2] = static_cast<std::uint32_t>(id);
    });
    def("thfpool", 5, "DeleteFpl", [](Cpu &c) {
        auto it = g_fpls.find(static_cast<int>(arg(c, 0)));
        if (it != g_fpls.end()) { free(it->second.base); g_fpls.erase(it); }
        c.r[2] = 0;
    });
    def("thfpool", 6, "AllocateFpl", [](Cpu &c) {
        auto it = g_fpls.find(static_cast<int>(arg(c, 0)));
        if (it == g_fpls.end()) { c.r[2] = static_cast<std::uint32_t>(kErrorUnknownFpl); return; }
        if (!it->second.free.empty()) { c.r[2] = it->second.free.back(); it->second.free.pop_back(); return; }
        queue_wait(c, kWaitFpl, it->first, it->second.waiters);
    });
    auto poll = [](Cpu &c) {
        auto it = g_fpls.find(static_cast<int>(arg(c, 0)));
        if (it == g_fpls.end()) { c.r[2] = static_cast<std::uint32_t>(kErrorUnknownFpl); return; }
        if (it->second.free.empty()) { c.r[2] = 0; return; }
        c.r[2] = it->second.free.back();
        it->second.free.pop_back();
    };
    def("thfpool", 7, "pAllocateFpl", poll);
    def("thfpool", 8, "ipAllocateFpl", poll);
    def("thfpool", 9, "FreeFpl", [](Cpu &c) {
        auto it = g_fpls.find(static_cast<int>(arg(c, 0)));
        if (it == g_fpls.end()) { c.r[2] = static_cast<std::uint32_t>(kErrorUnknownFpl); return; }
        c.r[2] = 0;
        while (!it->second.waiters.empty()) {
            auto *th = waiter(it->second.waiters.front(), kWaitFpl, it->first);
            it->second.waiters.pop_front();
            if (th) return wake(*th, arg(c, 1));
        }
        it->second.free.push_back(arg(c, 1));
    });
}

std::uint32_t vpl_take(Vpl &v, std::uint32_t size) {
    size = (size + 7u) & ~7u;
    if (size == 0u) size = 8u;
    std::uint32_t at = v.base;
    for (const auto &[address, length] : v.blocks) {
        if (address - at >= size) break;
        at = address + length;
    }
    if (at + size > v.base + v.size) return 0;
    v.blocks[at] = size;
    return at;
}

std::uint32_t vpl_used(const Vpl &v) {
    std::uint32_t used = 0;
    for (const auto &[address, length] : v.blocks) {
        (void)address;
        used += length;
    }
    return used;
}

void install_thvpool() {
    def("thvpool", 4, "CreateVpl", [](Cpu &c) {
        const std::uint32_t p = arg(c, 0);
        Vpl v{read32(p), read32(p + 4), 0, (read32(p + 8) + 7u) & ~7u, {}, {}};
        v.base = alloc(v.size);
        if (!v.base) { c.r[2] = static_cast<std::uint32_t>(kErrorNoMemory); return; }
        const int id = g_next_object++;
        g_vpls[id] = v;
        c.r[2] = static_cast<std::uint32_t>(id);
    });
    def("thvpool", 5, "DeleteVpl", [](Cpu &c) {
        auto it = g_vpls.find(static_cast<int>(arg(c, 0)));
        if (it == g_vpls.end()) { c.r[2] = static_cast<std::uint32_t>(kErrorUnknownVpl); return; }
        for (const VplWaiter &w : it->second.waiters)
            if (Thread *th = waiter(w.thread, kWaitVpl, it->first)) wake(*th, static_cast<std::uint32_t>(kErrorWaitDelete));
        if (!it->second.waiters.empty()) reschedule();
        free(it->second.base);
        g_vpls.erase(it);
        c.r[2] = 0;
    });
    def("thvpool", 6, "AllocateVpl", [](Cpu &c) {
        auto it = g_vpls.find(static_cast<int>(arg(c, 0)));
        if (it == g_vpls.end()) { c.r[2] = static_cast<std::uint32_t>(kErrorUnknownVpl); return; }
        if (const std::uint32_t at = vpl_take(it->second, arg(c, 1))) { c.r[2] = at; return; }
        block(c, kWaitVpl, it->first);
        if (auto *t = current(); t && !in_interrupt() && t->waiting(kWaitVpl, it->first))
            it->second.waiters.push_back(VplWaiter{t->id, arg(c, 1)});
    });
    auto poll = [](Cpu &c) {
        auto it = g_vpls.find(static_cast<int>(arg(c, 0)));
        if (it == g_vpls.end()) { c.r[2] = static_cast<std::uint32_t>(kErrorUnknownVpl); return; }
        const std::uint32_t at = vpl_take(it->second, arg(c, 1));
        c.r[2] = at ? at : static_cast<std::uint32_t>(kErrorNoMemory);
    };
    def("thvpool", 7, "pAllocateVpl", poll);
    def("thvpool", 8, "ipAllocateVpl", poll);
    def("thvpool", 9, "FreeVpl", [](Cpu &c) {
        auto it = g_vpls.find(static_cast<int>(arg(c, 0)));
        if (it == g_vpls.end()) { c.r[2] = static_cast<std::uint32_t>(kErrorUnknownVpl); return; }
        Vpl &v = it->second;
        v.blocks.erase(arg(c, 1));
        bool woke = false;
        while (!v.waiters.empty()) {
            auto *th = waiter(v.waiters.front().thread, kWaitVpl, it->first);
            if (!th) { v.waiters.pop_front(); continue; }
            const std::uint32_t at = vpl_take(v, v.waiters.front().size);
            if (!at) break;
            wake(*th, at);
            v.waiters.pop_front();
            woke = true;
        }
        if (woke) reschedule();
        c.r[2] = 0;
    });
    auto refer = [](Cpu &c) {
        auto it = g_vpls.find(static_cast<int>(arg(c, 0)));
        if (it == g_vpls.end()) { c.r[2] = static_cast<std::uint32_t>(kErrorUnknownVpl); return; }
        const Vpl &v = it->second;
        if (const std::uint32_t p = arg(c, 1)) {
            write32(p + 0, v.attr);
            write32(p + 4, v.option);
            write32(p + 8, v.size);
            write32(p + 12, v.size - vpl_used(v));
            write32(p + 16, static_cast<std::uint32_t>(v.waiters.size()));
        }
        c.r[2] = 0;
    };
    def("thvpool", 11, "ReferVplStatus", refer);
    def("thvpool", 12, "iReferVplStatus", refer);
}

void install_sysclib() {
    dynamic_export("sysclib", 4, "setjmp", [](Cpu &c) {
        const std::uint32_t p = arg(c, 0);
        const int regs[12] = {31, 29, 30, 16, 17, 18, 19, 20, 21, 22, 23, 28};
        for (int i = 0; i < 12; ++i) write32(p + 4u * static_cast<std::uint32_t>(i), c.r[regs[i]]);
        c.r[2] = 0;
    });
    dynamic_export("sysclib", 5, "longjmp", [](Cpu &c) {
        const std::uint32_t p = arg(c, 0), value = arg(c, 1);
        const int regs[12] = {31, 29, 30, 16, 17, 18, 19, 20, 21, 22, 23, 28};
        for (int i = 0; i < 12; ++i) c.r[regs[i]] = read32(p + 4u * static_cast<std::uint32_t>(i));
        c.pc = c.r[31];
        c.npc = c.pc + 4;
        c.r[2] = value ? value : 1u;
    });
    dynamic_export("sysclib", 6, "_toupper", [](Cpu &c) { c.r[2] = static_cast<std::uint32_t>(std::toupper(static_cast<int>(arg(c, 0) & 0xFF))); });
    dynamic_export("sysclib", 7, "_tolower", [](Cpu &c) { c.r[2] = static_cast<std::uint32_t>(std::tolower(static_cast<int>(arg(c, 0) & 0xFF))); });
    def("sysclib", 8, "look_ctype_table", [](Cpu &c) {
        const int ch = static_cast<int>(arg(c, 0) & 0xFF);
        std::uint32_t t = 0;
        if (std::isupper(ch)) t |= 1;
        if (std::islower(ch)) t |= 2;
        if (std::isdigit(ch)) t |= 4;
        if (std::isspace(ch)) t |= 8;
        if (std::ispunct(ch)) t |= 16;
        if (std::iscntrl(ch)) t |= 32;
        if (std::isxdigit(ch)) t |= 64;
        c.r[2] = t;
    });
    dynamic_export("sysclib", 10, "memchr", [](Cpu &c) {
        const auto start = arg(c, 0), count = arg(c, 2);
        if (std::uint64_t{phys(start)} + count <= 0x00800000u) {
            const auto offset = native_memory::find({g_ram, kRamSize}, ram_offset(start), count,
                                                    static_cast<std::uint8_t>(arg(c, 1)));
            c.r[2] = offset == count ? 0u : start + static_cast<std::uint32_t>(offset);
            return;
        }
        for (std::uint32_t i = 0; i < arg(c, 2); ++i)
            if (read8(arg(c, 0) + i) == (arg(c, 1) & 0xFF)) { c.r[2] = arg(c, 0) + i; return; }
        c.r[2] = 0;
    });
    def("sysclib", 11, "memcmp", [](Cpu &c) {
        const auto left = arg(c, 0), right = arg(c, 1), count = arg(c, 2);
        if (std::uint64_t{phys(left)} + count <= 0x00800000u &&
            std::uint64_t{phys(right)} + count <= 0x00800000u) {
            c.r[2] = static_cast<std::uint32_t>(native_memory::compare({g_ram, kRamSize},
                ram_offset(left), ram_offset(right), count));
            return;
        }
        for (std::uint32_t i = 0; i < arg(c, 2); ++i) {
            const int d = read8(arg(c, 0) + i) - read8(arg(c, 1) + i);
            if (d) { c.r[2] = static_cast<std::uint32_t>(d); return; }
        }
        c.r[2] = 0;
    });
    // The fast path's bounds are worked out in 64 bits (a size near 4 GiB wrapped the 32-bit sum and passed). The byte loop goes
    // through write8, which stays inside the memory; more than the whole memory is cut to 2 MiB so it cannot run for minutes.
    static constexpr auto copy = [](std::uint32_t dst, std::uint32_t src, std::uint32_t n) {
        if (std::uint64_t{phys(dst)} + n <= kRamSize && std::uint64_t{phys(src)} + n <= kRamSize) { std::memmove(ram_ptr(dst), ram_ptr(src), n); return; }
        if (n > kRamSize) { bad_span("sysclib memcpy", dst, n, "cut to 2 MiB"); n = kRamSize; }
        if (dst < src) for (std::uint32_t i = 0; i < n; ++i) write8(dst + i, read8(src + i));
        else for (std::uint32_t i = n; i-- > 0;) write8(dst + i, read8(src + i));
    };
    def("sysclib", 12, "memcpy", [](Cpu &c) { watch_copy("memcpy", arg(c, 0), arg(c, 1), arg(c, 2), c.r[31]); copy(arg(c, 0), arg(c, 1), arg(c, 2)); c.r[2] = arg(c, 0); });
    dynamic_export("sysclib", 13, "memmove", [](Cpu &c) { watch_copy("memmove", arg(c, 0), arg(c, 1), arg(c, 2), c.r[31]); copy(arg(c, 0), arg(c, 1), arg(c, 2)); c.r[2] = arg(c, 0); });
    def("sysclib", 14, "memset", [](Cpu &c) {
        watch_copy("memset", arg(c, 0), arg(c, 1), arg(c, 2), c.r[31]);
        if (std::uint64_t{phys(arg(c, 0))} + arg(c, 2) <= kRamSize) std::memset(ram_ptr(arg(c, 0)), static_cast<int>(arg(c, 1) & 0xFF), arg(c, 2));
        else {
            std::uint32_t n = arg(c, 2);
            if (n > kRamSize) { bad_span("sysclib memset", arg(c, 0), n, "cut to 2 MiB"); n = kRamSize; }
            for (std::uint32_t i = 0; i < n; ++i) write8(arg(c, 0) + i, static_cast<std::uint8_t>(arg(c, 1)));
        }
        c.r[2] = arg(c, 0);
    });
    dynamic_export("sysclib", 15, "bcmp", [](Cpu &c) {
        const std::uint32_t a = arg(c, 0), b = arg(c, 1), n = arg(c, 2);
        if (ram_fits(a, n) && ram_fits(b, n)) { c.r[2] = std::memcmp(ram_ptr(a), ram_ptr(b), n) ? 1u : 0u; return; }
        bad_span("sysclib bcmp", a, n, "compared round to the start");
        c.r[2] = native_memory::compare({g_ram, kRamSize}, ram_offset(a), ram_offset(b), std::min(n, kRamSize)) != 0;
    });
    dynamic_export("sysclib", 16, "bcopy", [](Cpu &c) { copy(arg(c, 1), arg(c, 0), arg(c, 2)); });
    def("sysclib", 17, "bzero", [](Cpu &c) { fill_ram("sysclib bzero", arg(c, 0), 0, arg(c, 1)); });
    def("sysclib", 19, "sprintf", [](Cpu &c) {
        const std::string s = format(c, arg(c, 1), 2);
        put_ram("sysclib sprintf", arg(c, 0), s.c_str(), s.size() + 1);
        c.r[2] = static_cast<std::uint32_t>(s.size());
    });
    def("sysclib", 20, "strcat", [](Cpu &c) {
        const auto length = ram_string_length(arg(c, 0), 4096);
        copy_ram_string("sysclib strcat", arg(c, 0) + static_cast<std::uint32_t>(length), arg(c, 1));
        c.r[2] = arg(c, 0);
    });
    dynamic_export("sysclib", 21, "strchr", [](Cpu &c) {
        for (std::uint32_t p = arg(c, 0);; ++p) {
            const std::uint8_t ch = read8(p);
            if (ch == (arg(c, 1) & 0xFF)) { c.r[2] = p; return; }
            if (!ch) { c.r[2] = 0; return; }
        }
    });
    dynamic_export("sysclib", 22, "strcmp", [](Cpu &c) {
        c.r[2] = static_cast<std::uint32_t>(native_memory::compare_strings({g_ram, kRamSize},
            ram_offset(arg(c, 0)), ram_offset(arg(c, 1)), 4096));
    });
    def("sysclib", 23, "strcpy", [](Cpu &c) {
        copy_ram_string("sysclib strcpy", arg(c, 0), arg(c, 1));
        c.r[2] = arg(c, 0);
    });
    dynamic_export("sysclib", 25, "index", [](Cpu &c) {
        const std::string s = ram_string(arg(c, 0), 4096);
        const auto pos = s.find(static_cast<char>(arg(c, 1)));
        c.r[2] = pos == std::string::npos ? 0u : arg(c, 0) + static_cast<std::uint32_t>(pos);
    });
    def("sysclib", 27, "strlen", [](Cpu &c) {
        c.r[2] = static_cast<std::uint32_t>(ram_string_length(arg(c, 0), 65536));
    });
    dynamic_export("sysclib", 28, "strncat", [](Cpu &c) {
        const std::string a = ram_string(arg(c, 0), 4096), b = ram_string(arg(c, 1), arg(c, 2));
        put_ram("sysclib strncat", arg(c, 0) + static_cast<std::uint32_t>(a.size()), b.c_str(), b.size() + 1);
        c.r[2] = arg(c, 0);
    });
    def("sysclib", 29, "strncmp", [](Cpu &c) {
        c.r[2] = static_cast<std::uint32_t>(native_memory::compare_strings({g_ram, kRamSize},
            ram_offset(arg(c, 0)), ram_offset(arg(c, 1)),
            std::min<std::uint32_t>(arg(c, 2), 4096)));
    });
    def("sysclib", 30, "strncpy", [](Cpu &c) {
        const auto dst = arg(c, 0), src = arg(c, 1);
        std::uint32_t n = arg(c, 2);
        if (n > kRamSize) { bad_span("sysclib strncpy", dst, n, "cut to 2 MiB"); n = kRamSize; }
        // Only the first n source bytes can reach the capped destination. RAM
        // scans have no side effects, so a larger requested limit needs no read.
        const auto length = ram_string_length(src, n);
        if (!g_watch_hi && std::uint64_t{phys(dst)} + n <= 0x00800000u &&
            ram_fits(dst, n) && ram_fits(src, length)) {
            std::memmove(ram_ptr(dst), ram_ptr(src), length);
            std::memset(ram_ptr(dst) + length, 0, n - length);
        } else {
            // Keep watched/MMIO stores and wrapped overlap on the original
            // snapshot route. Unlike strcpy, strncpy has always used write8.
            const std::string snapshot = ram_bytes(src, length);
            for (std::uint32_t i = 0; i < n; ++i)
                write8(dst + i, i < snapshot.size() ? static_cast<std::uint8_t>(snapshot[i]) : 0);
        }
        c.r[2] = dst;
    });
    dynamic_export("sysclib", 32, "strrchr", [](Cpu &c) {
        const std::string s = ram_string(arg(c, 0), 4096);
        const auto pos = s.rfind(static_cast<char>(arg(c, 1)));
        c.r[2] = pos == std::string::npos ? 0u : arg(c, 0) + static_cast<std::uint32_t>(pos);
    });
    dynamic_export("sysclib", 34, "strstr", [](Cpu &c) {
        const std::string s = ram_string(arg(c, 0), 4096), n = ram_string(arg(c, 1), 4096);
        const auto pos = s.find(n);
        c.r[2] = pos == std::string::npos ? 0u : arg(c, 0) + static_cast<std::uint32_t>(pos);
    });
    dynamic_export("sysclib", 35, "strtok", [](Cpu &c) {
        std::uint32_t p = arg(c, 0) ? arg(c, 0) : g_strtok_next;
        const std::string delim = ram_string(arg(c, 1), 256);
        const auto is_delim = [&delim](std::uint8_t ch) { return ch && delim.find(static_cast<char>(ch)) != std::string::npos; };
        while (p && is_delim(read8(p))) ++p;
        if (!p || !read8(p)) {
            g_strtok_next = 0;
            c.r[2] = 0;
            return;
        }
        const std::uint32_t token = p;
        while (read8(p) && !is_delim(read8(p))) ++p;
        if (read8(p)) {
            write8(p, 0);
            g_strtok_next = p + 1;
        } else {
            g_strtok_next = p;
        }
        c.r[2] = token;
    });
    def("sysclib", 36, "strtol", [](Cpu &c) {
        const std::string s = ram_string(arg(c, 0), 256);
        char *end = nullptr;
        const long long v = std::strtoll(s.c_str(), &end, static_cast<int>(arg(c, 2)));
        if (arg(c, 1)) write32(arg(c, 1), arg(c, 0) + static_cast<std::uint32_t>(end - s.c_str()));
        c.r[2] = static_cast<std::uint32_t>(v);
    });
    dynamic_export("sysclib", 38, "strtoul", [](Cpu &c) {
        const std::string s = ram_string(arg(c, 0), 256);
        char *end = nullptr;
        const unsigned long long v = std::strtoull(s.c_str(), &end, static_cast<int>(arg(c, 2)));
        if (arg(c, 1)) write32(arg(c, 1), arg(c, 0) + static_cast<std::uint32_t>(end - s.c_str()));
        c.r[2] = static_cast<std::uint32_t>(v);
    });
    dynamic_export("sysclib", 40, "_wmemcopy", [](Cpu &c) { copy(arg(c, 0), arg(c, 1), arg(c, 2)); c.r[2] = arg(c, 0); });
    dynamic_export("sysclib", 41, "_wmemset", [](Cpu &c) {
        for (std::uint32_t i = 0; i < std::min(arg(c, 2), kRamSize); i += 4) write32(arg(c, 0) + i, arg(c, 1));
        c.r[2] = arg(c, 0);
    });
    dynamic_export("sysclib", 42, "vsprintf", [](Cpu &c) {
        auto list = arg(c, 2);
        const auto out = format_words(arg(c, 1), [&] {
            const auto v = read32(list);
            list += 4;
            return v;
        });
        put_ram("sysclib vsprintf", arg(c, 0), out.c_str(), out.size() + 1);
        c.r[2] = static_cast<std::uint32_t>(out.size());
    });
}

void install_stdio() {
    def("stdio", 4, "printf", [](Cpu &c) {
        const std::string s = format(c, arg(c, 0), 1);
        print(s);
        c.r[2] = static_cast<std::uint32_t>(s.size());
    });
    dynamic_export("stdio", 6, "putchar", [](Cpu &c) { print(std::string(1, static_cast<char>(arg(c, 0)))); c.r[2] = arg(c, 0); });
    dynamic_export("stdio", 7, "puts", [](Cpu &c) { print(ram_string(arg(c, 0), 4096) + "\n"); c.r[2] = 0; });
}

// The start arguments a game hands over as (length, pointer); empty when they do not lie inside IOP memory.
std::string module_args(std::uint32_t length, std::uint32_t at) {
    if (!at || !length || std::uint64_t{phys(at)} + length > kRamSize) return {};
    return std::string(reinterpret_cast<const char *>(ram_ptr(at)), length);
}

void install_modload() {
    // LoadStartModule, StartModule and LoadModuleBuffer (follows upstream 5bcd5fe). The calling thread waits until the module's start
    // routine returns; what it returned goes to *result. Modules handled natively finish at once, before there is anything to wait for.
    def("modload", 7, "LoadStartModule", [](Cpu &c) {
        Thread *caller = current();
        if (!caller) { c.r[2] = static_cast<std::uint32_t>(kErrorUnknownModule); return; }
        const std::uint32_t result_at = arg(c, 3);
        const std::string text = module_args(arg(c, 1), arg(c, 2));
        const int waiter = caller->id;
        struct Wait { bool blocked = false, finished = false; };
        const auto wait = std::make_shared<Wait>();
        const std::int32_t id = load_module(ram_string(arg(c, 0), 256), text, [waiter, result_at, wait](int module, int result) {
            if (result_at) write32(result_at, static_cast<std::uint32_t>(result));
            wait->finished = true;
            if (wait->blocked)
                if (Thread *t = thread(waiter)) wake(*t, static_cast<std::uint32_t>(module));
        });
        if (id < 0) { c.r[2] = static_cast<std::uint32_t>(kErrorIllegalObject); return; }
        if (wait->finished) { c.r[2] = static_cast<std::uint32_t>(id); return; }
        wait->blocked = true;
        block(c, kWaitHle, 0);
    });
    def("modload", 8, "StartModule", [](Cpu &c) {
        Thread *caller = current();
        if (!caller) { c.r[2] = static_cast<std::uint32_t>(kErrorUnknownModule); return; }
        const int id = static_cast<int>(arg(c, 0));
        const std::uint32_t result_at = arg(c, 4);
        const std::string text = module_args(arg(c, 2), arg(c, 3));
        const int waiter = caller->id;
        const bool started = start_module(id, text, [waiter, result_at](int module, int result) {
            if (result_at) write32(result_at, static_cast<std::uint32_t>(result));
            if (Thread *t = thread(waiter)) wake(*t, static_cast<std::uint32_t>(module));
        });
        if (!started) { c.r[2] = static_cast<std::uint32_t>(kErrorUnknownModule); return; }
        block(c, kWaitHle, 0);
    });
    // #9 and #10 (rules from ps2sdk's modload, AFL-2.0: iop/system/modload/src/exports.tab and modload.c): LoadModuleBufferAddress(buffer,
    // addr, offset) links the module image that lies in IOP memory at `buffer` and returns its id; it does not start it (StartModule, #8,
    // does). LoadModuleBuffer(buffer) is the same call with addr 0 and offset 0. A non-zero `addr` is a block the caller got from
    // AllocLoadMemory (#28, not here) to place the module in; here a module is always linked into memory of its own, which a
    // relocatable module cannot tell apart, so `addr` and `offset` are only noted in the log.
    static constexpr auto load_buffer = [](Cpu &c, std::uint32_t buffer) {
        const std::uint32_t at = phys(buffer);
        if (at >= kRamSize) { c.r[2] = static_cast<std::uint32_t>(kErrorIllegalObject); return; }
        const std::uint8_t *p = ram_ptr(at);
        const auto size = module_buffer_size(at);
        const std::int32_t id = size ? link_module(std::vector<std::uint8_t>(p, p + size), "buffer") : -1;
        c.r[2] = static_cast<std::uint32_t>(id < 0 ? kErrorIllegalObject : id);
    };
    def("modload", 9, "LoadModuleBufferAddress", [](Cpu &c) {
        if (arg(c, 1) || arg(c, 2)) std::fprintf(stderr, "[iop] modload LoadModuleBufferAddress: destination 0x%08X offset 0x%X ignored, the module is linked elsewhere\n", arg(c, 1), arg(c, 2));
        load_buffer(c, arg(c, 0));
    });
    def("modload", 10, "LoadModuleBuffer", [](Cpu &c) { load_buffer(c, arg(c, 0)); });
    def("modload", 13, "SetCheckKelfPathCallback", fixed_result<0>);
    // #30 takes a module id (from SearchModuleByName) and a flag word (Tekken 5's module 0x22B00 passes 0x40 for two modules); a call that
    // changes nothing here, since modules are never unloaded behind a game's back.
    def("modload", 30, "SetModuleFlags", fixed_result<0>);
    def("modload", 16, "GetModuleIdList", [](Cpu &c) {
        std::uint32_t n = 0;
        for (const auto &[id, m] : modules()) {
            if (n < arg(c, 1)) write32(arg(c, 0) + 4 * n, static_cast<std::uint32_t>(id));
            ++n;
        }
        if (arg(c, 2)) write32(arg(c, 2), n);
        c.r[2] = 0;
    });
    def("modload", 18, "GetModuleIdListByName", [](Cpu &c) {
        std::string name = ram_string(arg(c, 0), 64);
        for (char &ch : name) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        std::uint32_t n = 0;
        for (const auto &[id, m] : modules()) {
            std::string a = m.name;
            for (char &ch : a) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            if (a != name) continue;
            if (n < arg(c, 2)) write32(arg(c, 1) + 4 * n, static_cast<std::uint32_t>(id));
            ++n;
        }
        if (arg(c, 3)) write32(arg(c, 3), n);
        c.r[2] = 0;
    });
    def("modload", 17, "ReferModuleStatus", [](Cpu &c) {
        auto it = modules().find(static_cast<int>(arg(c, 0)));
        if (it == modules().end()) { c.r[2] = static_cast<std::uint32_t>(kErrorUnknownModule); return; }
        const std::uint32_t p = arg(c, 1);
        fill_ram("modload ReferModuleStatus", p, 0, 0x50);
        put_ram("modload ReferModuleStatus", p, it->second.name.c_str(), std::min<std::size_t>(it->second.name.size(), 55));
        write32(p + 0x38, static_cast<std::uint32_t>(it->first));
        write32(p + 0x40, it->second.entry);
        write32(p + 0x44, it->second.gp);
        write32(p + 0x48, it->second.base);
        write32(p + 0x4C, it->second.size);
        c.r[2] = 0;
    });
    def("modload", 22, "SearchModuleByName", [](Cpu &c) {
        std::string name = ram_string(arg(c, 0), 64);
        for (const auto &[id, m] : modules()) {
            std::string a = m.name, b = name;
            for (char &ch : a) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            for (char &ch : b) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            if (a == b) { c.r[2] = static_cast<std::uint32_t>(id); return; }
        }
        c.r[2] = static_cast<std::uint32_t>(kErrorUnknownModule);
    });
}

void install_vblank() {
    static constexpr auto wait = [](Cpu &c, int edge) {
        c.r[2] = 0;
        queue_wait(c, kWaitVblank, edge, g_vblank_waiters[edge]);
    };
    def("vblank", 4, "WaitVblankStart", [](Cpu &c) { wait(c, 0); });
    def("vblank", 5, "WaitVblankEnd", [](Cpu &c) { wait(c, 1); });
    dynamic_export("vblank", 6, "WaitVblank", [](Cpu &c) { wait(c, 0); });
    dynamic_export("vblank", 7, "WaitNonVblank", [](Cpu &c) { wait(c, 1); });
    dynamic_export("vblank", 8, "RegisterVblankHandler", [](Cpu &c) {
        g_vblank_handlers.push_back(VblankHandler{static_cast<int>(arg(c, 0)), arg(c, 2), arg(c, 3)});
        c.r[2] = 0;
    });
    dynamic_export("vblank", 9, "ReleaseVblankHandler", [](Cpu &c) {
        g_vblank_handlers.erase(std::remove_if(g_vblank_handlers.begin(), g_vblank_handlers.end(), [&](const VblankHandler &h) {
            return h.edge == static_cast<int>(arg(c, 0)) && h.handler == arg(c, 1);
        }), g_vblank_handlers.end());
        c.r[2] = 0;
    });
}

void install_timrman() {
    def("timrman", 4, "AllocHardTimer", [](Cpu &c) {
        if constexpr (has_dynamic_modules) {
            IrqTimer &t = g_irq_timers[g_next_hard_timer];
            t.source = arg(c, 0);
            t.prescale = arg(c, 2);
            t.line = arg(c, 1) == 16 ? 4 + (g_irq_timers_16++ % 3) : 14 + (g_irq_timers_32++ % 3);
        }
        c.r[2] = g_next_hard_timer++;
    });
    dynamic_export("timrman", 5, "ReferHardTimer", fixed_result<1>);
    def("timrman", 6, "FreeHardTimer", [](Cpu &c) {
        const auto id = arg(c, 0);
        g_hard_timers.erase(id);
        g_hard_timer_start.erase(id);
        g_irq_timers.erase(id);
        g_irq_timer_reached.erase(id);
        c.r[2] = 0;
    });
    dynamic_export("timrman", 7, "SetTimerMode", [](Cpu &c) {
        if (const auto it = g_irq_timers.find(arg(c, 0)); it != g_irq_timers.end()) {
            it->second.mode = arg(c, 1);
            g_hard_timer_start[arg(c, 0)] = now();
            arm_irq_timer(arg(c, 0));
        }
        c.r[2] = 0;
    });
    // GetTimerStatus: the mode register, with the flag that the counter reached the compare value; reading clears the flag
    // (follows upstream 309e03f; the mode bits are those of ps2sdk's timrman.h, AFL-2.0)
    dynamic_export("timrman", 8, "GetTimerStatus", [](Cpu &c) {
        const auto it = g_irq_timers.find(arg(c, 0));
        c.r[2] = it == g_irq_timers.end() ? 0u : it->second.mode | g_irq_timer_reached[arg(c, 0)];
        g_irq_timer_reached[arg(c, 0)] = 0;
    });
    dynamic_export("timrman", 9, "SetTimerCounter", [](Cpu &c) {
        const auto it = g_hard_timers.find(arg(c, 0));
        if (it != g_hard_timers.end()) g_hard_timer_start[arg(c, 0)] = now() - std::min<std::uint64_t>(now(), static_cast<std::uint64_t>(arg(c, 1)) * timer_cycles(it->second, 1));
        c.r[2] = 0;
    });
    dynamic_export("timrman", 10, "GetTimerCounter", [](Cpu &c) { c.r[2] = hard_timer_counter(arg(c, 0)); });
    dynamic_export("timrman", 11, "SetTimerCompare", [](Cpu &c) {
        if (const auto it = g_irq_timers.find(arg(c, 0)); it != g_irq_timers.end()) {
            it->second.compare = arg(c, 1);
            arm_irq_timer(arg(c, 0));
        }
        c.r[2] = 0;
    });
    dynamic_export("timrman", 16, "GetHardTimerIntrCode", [](Cpu &c) {
        const auto it = g_irq_timers.find(arg(c, 0));
        c.r[2] = it == g_irq_timers.end() ? 14u : it->second.line;
    });
    def("timrman", 20, "SetTimerHandler", [](Cpu &c) {
        HardTimer &t = g_hard_timers[arg(c, 0)];
        t.compare = arg(c, 1);
        t.handler = arg(c, 2);
        t.common = arg(c, 3);
        if (t.running) arm_hard_timer(arg(c, 0));
        c.r[2] = 0;
    });
    def("timrman", 22, "SetupHardTimer", [](Cpu &c) {
        HardTimer &t = g_hard_timers[arg(c, 0)];
        t.source = arg(c, 1);
        t.prescale = arg(c, 3);
        c.r[2] = 0;
    });
    def("timrman", 23, "StartHardTimer", [](Cpu &c) {
        g_hard_timers[arg(c, 0)].running = true;
        if constexpr (has_dynamic_modules) g_hard_timer_start[arg(c, 0)] = now();
        arm_hard_timer(arg(c, 0));
        c.r[2] = 0;
    });
    def("timrman", 24, "StopHardTimer", [](Cpu &c) {
        HardTimer &t = g_hard_timers[arg(c, 0)];
        t.running = false;
        ++t.generation;
        c.r[2] = 0;
    });
}

std::uint32_t dma_register(std::uint32_t ch, std::uint32_t reg) {
    return (ch < 7 ? 0x1F801080u + ch * 0x10u : 0x1F801500u + (ch - 7) * 0x10u) + reg * 4u;
}

std::uint32_t g_dma_direction[16];

void install_dmacman() {
    dynamic_export("dmacman", 16, "dmac_set_dpcr2", fixed_result<0>);
    dynamic_export("dmacman", 17, "dmac_get_dpcr2", fixed_result<0>);
    def("dmacman", 28, "sceSetSliceDMA", [](Cpu &c) {
        const std::uint32_t ch = arg(c, 0) & 15u;
        write32(dma_register(ch, 0), arg(c, 1));
        write32(dma_register(ch, 1), (arg(c, 3) << 16) | (arg(c, 2) & 0xFFFFu));
        g_dma_direction[ch] = arg(c, 4);
        c.r[2] = 1;
    });
    def("dmacman", 32, "sceStartDMA", [](Cpu &c) {
        const std::uint32_t ch = arg(c, 0) & 15u;
        write32(dma_register(ch, 2), 0x01000200u | (g_dma_direction[ch] & 1u));
        c.r[2] = 1;
    });
    def("dmacman", 33, "sceSetDMAPriority", fixed_result<1>);
    def("dmacman", 34, "sceEnableDMAChannel", fixed_result<1>);
    def("dmacman", 35, "sceDisableDMAChannel", fixed_result<1>);
}

void install_heaplib() {
    def("heaplib", 4, "CreateHeap", [](Cpu &c) {
        c.r[2] = kernel_alloc(16);
        g_heaps[c.r[2]];
    });
    def("heaplib", 5, "DeleteHeap", [](Cpu &c) {
        auto it = g_heaps.find(arg(c, 0));
        if (it != g_heaps.end()) {
            for (std::uint32_t block : it->second) free(block);
            g_heaps.erase(it);
        }
        c.r[2] = 0;
    });
    def("heaplib", 6, "AllocHeapMemory", [](Cpu &c) {
        c.r[2] = alloc(arg(c, 1));
        if (c.r[2]) g_heaps[arg(c, 0)].insert(c.r[2]);
    });
    def("heaplib", 7, "FreeHeapMemory", [](Cpu &c) {
        free(arg(c, 1));
        g_heaps[arg(c, 0)].erase(arg(c, 1));
        c.r[2] = 0;
    });
}

void install_misc() {
    for (std::uint32_t i : {4u, 5u}) def("secrman", i, "secrman", fixed_result<0>);
    def("secrman", 6, "SecrAuthCard", fixed_result<1>);
}

}

void vblank_edge(bool start) {
    const int edge = start ? 0 : 1;
    auto &waiters = g_vblank_waiters[edge];
    for (int id : waiters)
        if (Thread *t = waiter(id, kWaitVblank, edge)) wake(*t, 0);
    if (!waiters.empty()) reschedule();
    waiters.clear();
    for (const VblankHandler h : std::vector<VblankHandler>(g_vblank_handlers))
        if ((h.edge == 0) == start) call_guest(h.handler, h.arg);
}

void install_libraries() {
    g_semas.clear();
    g_events.clear();
    g_mbxs.clear();
    g_fpls.clear();
    g_heaps.clear();
    g_vblank_handlers.clear();
    for (auto &queue : g_vblank_waiters) queue.clear();
    std::fill_n(g_dma_direction, std::size(g_dma_direction), 0u);
    reset_alarm_jobs();
    g_hard_timers.clear();
    g_irq_timers.clear();
    g_irq_timer_reached.clear();
    g_irq_timers_16 = g_irq_timers_32 = 0;
    g_hard_timer_start.clear();
    g_vpls.clear();
    g_next_object = 1;
    g_rotate_order = 1ull << 40;
    g_strtok_next = 0;
    g_next_hard_timer = 1;
    register_job(kJobHardTimer, [](const Job &j) { fire_hard_timer(j.a, j.b | (static_cast<std::uint64_t>(j.c) << 32)); });
    register_job(kJobAlarm, [](const Job &j) {
        const auto alarm = take_alarm(j);
        if (!alarm) return;
        if (const auto again = call_guest(alarm->a, alarm->b))
            schedule(now() + again, alarm_job(alarm->a, alarm->b));
    });
    if constexpr (has_dynamic_modules) register_job(kJobDeleteThread, [](const Job &j) { delete_thread(static_cast<int>(j.a)); });
    register_job(kJobDelayWake, [](const Job &j) {
        auto *t = waiter(static_cast<int>(j.a), kWaitDelay, 0);
        const auto order = j.b | (std::uint64_t{j.c} << 32);
        if (t && (!order || order == t->order)) wake(*t, 0);
    });
    if constexpr (has_dynamic_modules) {
        register_hle_library("sysmem", 0x0101);
        register_hle_library("loadcore", 0x0101);
        register_hle_library("intrman", 0x0102);
        register_hle_library("thbase", 0x0101);
        register_hle_library("thsemap", 0x0101);
        register_hle_library("thevent", 0x0101);
        register_hle_library("thmsgbx", 0x0101);
        register_hle_library("thfpool", 0x0101);
        register_hle_library("thvpool", 0x0101);
        register_hle_library("sysclib", 0x0103);
        register_hle_library("stdio", 0x0102);
        register_hle_library("modload", 0x0102);
        register_hle_library("vblank", 0x0101);
        register_hle_library("timrman", 0x0101);
        register_hle_library("dmacman", 0x0101);
        register_hle_library("heaplib", 0x0101);
        register_hle_library("secrman", 0x0101);
    }
    install_sysmem();
    install_loadcore();
    install_intrman();
    install_thbase();
    install_thsemap();
    install_thevent();
    if (has_dynamic_modules) install_thmsgbx();
    if (has_dynamic_modules) install_thfpool();
    if (has_dynamic_modules) install_thvpool();
    install_sysclib();
    install_stdio();
    if (has_dynamic_modules) install_modload();
    install_vblank();
    install_timrman();
    install_dmacman();
    if (has_dynamic_modules) install_heaplib();
    install_misc();
}

void sync_objects(ps2::state::Stream &s) {
    s.tag("ioplibs");
    s.map(g_semas, [&s](Sema &v) {
        s.fields(v.count, v.max, v.attr, v.option);
        s.deque(v.waiters);
    });
    s.map(g_events, [&s](EventFlag &v) {
        s.fields(v.bits, v.attr, v.option);
        s.deque(v.waiters);
    });
}

} // namespace ps2::iop::kernel

namespace ps2::iop {

void vblank(bool start) {
    hw::raise_interrupt(start ? 0u : 11u);
    kernel::vblank_edge(start);
}

}

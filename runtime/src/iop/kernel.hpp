#pragma once

#include "iop.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace ps2::state {
class Stream;
}

namespace ps2::iop::kernel {

void state(ps2::state::Stream &s);
void libs_state(ps2::state::Stream &s);
void cdvd_state(ps2::state::Stream &s);
void cdvdfsv_state(ps2::state::Stream &s);

enum Status { kRun = 1, kReady = 2, kWait = 4, kSuspend = 8, kWaitSuspend = 12, kDormant = 16 };
enum WaitKind { kWaitNone, kWaitSleep, kWaitDelay, kWaitSema, kWaitEvent, kWaitMbx, kWaitFpl, kWaitVblank, kWaitRpc, kWaitHle, kWaitVpl };

struct Thread {
    int id{};
    int status{kDormant};
    int priority{};
    int init_priority{};
    std::uint32_t entry{}, stack{}, stack_size{}, gp{}, attr{}, option{};
    int wakeups{};
    WaitKind wait{kWaitNone};
    int wait_id{};
    std::uint64_t order{};
    Cpu context{};
    std::uint32_t rpc_queue{};
    std::uint32_t rpc_call{};
    std::uint32_t event_bits{}, event_mode{}, event_result{};
    std::uint32_t message_out{};
    bool suspended{};
    std::function<void()> on_exit;

    bool waiting() const { return status == kWait || status == kWaitSuspend; }
    bool waiting(WaitKind kind, int object = 0) const {
        return waiting() && wait == kind && wait_id == object;
    }
};

void fault(const char *reason);
std::uint32_t fetch_special(std::uint32_t pc);
void syscall(Cpu &c, std::uint32_t pc);
void set_status(Cpu &c, std::uint32_t value);
extern bool g_switch;
extern bool g_slice_shortened;
extern int g_nesting;
extern bool g_nested_done;
bool preemption_allowed();
// A masked request stays pending, but must not end every instruction
// until the running thread resumes interrupts, blocks or exits.
inline bool switch_pending() {
    return g_nesting ? (g_switch || g_nested_done)
                     : (g_slice_shortened || (g_switch && preemption_allowed()));
}

inline constexpr std::int64_t kSlice = 512;
std::uint64_t now();
std::uint64_t usec_to_cycles(std::uint64_t usec);
enum JobKind : std::uint32_t {
    kJobNone,
    kJobHardTimer,
    kJobAlarm,
    kJobDeleteThread,
    kJobDelayWake,
    kJobSpuTick,
    kJobDmaDone,
    kJobCdRead,
    kJobFsvRead,
    kJobFsvIopRead,
    kJobSifDmaCallback,
    kJobSifBindRetry,
    kJobFsvComplete,
    kJobCdStream,
    kJobCount
};
struct Job {
    std::uint32_t kind = kJobNone;
    std::uint32_t a = 0, b = 0, c = 0, d = 0;
    std::uint32_t rpc = 0; // SIF call owning this completion, independent of the movie token in d.
    bool operator==(const Job &) const = default;
};
using JobHandler = void (*)(const Job &);
void register_job(std::uint32_t kind, JobHandler handler);
void schedule(std::uint64_t at, const Job &job);
void cancel_alarms(std::uint32_t handler, std::uint32_t arg);
std::vector<Job> scheduled_movie_reads();
std::vector<Job> scheduled_cdvd_calls();

void set_disc_error(std::uint32_t error);
std::uint32_t disc_error();

Thread *current();
Thread *thread(int id);
std::size_t thread_count();
std::vector<int> thread_ids();      // every thread id, ascending
std::uint64_t switch_count();      // how often the scheduler changed the running thread
void exit_thread(Cpu &c);
int create_thread(std::uint32_t entry, std::uint32_t stack_size, int priority, std::uint32_t gp, std::uint32_t attr, std::uint32_t option);
void start_thread(int id, std::uint32_t a0, std::uint32_t a1 = 0);
bool delete_thread(int id);
void ready(Thread &t);
void block(Cpu &c, WaitKind kind, int id);
void wake(Thread &t, std::uint32_t result);
void reschedule();
bool in_interrupt();

// Only publish a waiter after block accepted the call. A guest interrupt
// handler can run with a current thread but cannot put it to sleep.
inline Thread *queue_wait(Cpu &c, WaitKind kind, int id, auto &queue) {
    block(c, kind, id);
    Thread *t = current();
    if (!t || in_interrupt() || !t->waiting(kind, id)) return nullptr;
    queue.push_back(t->id);
    return t;
}

// Saved queues can still contain IDs of terminated or restarted threads.
inline Thread *waiter(int tid, WaitKind kind, int id) {
    auto *t = tid > 0 ? thread(tid) : nullptr;
    return t && t->waiting(kind, id) ? t : nullptr;
}

std::uint32_t call_guest(std::uint32_t address, std::uint32_t a0 = 0, std::uint32_t a1 = 0, std::uint32_t a2 = 0, std::uint32_t a3 = 0);

std::uint32_t alloc(std::uint32_t size, int mode = 0, std::uint32_t at = 0);
void free(std::uint32_t address);
std::uint32_t free_total();
std::uint32_t free_max();
std::uint32_t kernel_alloc(std::uint32_t size);
std::uint32_t hle_stub(HleFunction function);
void move_hle_stubs(const std::vector<std::pair<std::uint32_t, std::uint32_t>> &moves);  // state loading only: see sif.cpp
void plan_io_stubs(std::vector<std::pair<std::uint32_t, std::uint32_t>> &moves, std::uint32_t first);  // ditto: see io.cpp

void register_library(const std::string &name, std::uint32_t table);
void register_hle_library(const std::string &name, std::uint32_t version);
bool library_exists(const std::string &name);
std::uint32_t guest_export(const std::string &name, unsigned ordinal);

struct Module {
    int id;
    std::string name;
    std::string path;  // Guest argv[0], independent of the IRX name used for lookup.
    std::uint32_t base, size, entry, gp;
};
const std::map<int, Module> &modules();
std::uint32_t module_buffer_size(std::uint32_t offset);

using HleModuleStart = std::function<void()>;
void register_hle_module(const std::string &name, HleModuleStart start);

void register_interrupt(unsigned line, std::uint32_t handler, std::uint32_t arg, std::uint32_t mode);
void release_interrupt(unsigned line);
void enable_interrupt(unsigned line, bool enabled);
void interrupt_state(bool suspended);
bool interrupts_suspended();
void deliver_interrupts();

void install_libraries();
void vblank_edge(bool start);
void install_sif();
void install_cdvdfsv();
void install_cdvd();
void install_io();
void install_io_stubs();

inline std::uint32_t arg(const Cpu &c, unsigned index) {
    return index < 4 ? c.r[4 + index] : read32(c.r[29] + 4 * index);
}

extern bool g_trace_modules;

// Constant exports with the same result share the handler type and dispatch
// code. Each import still carries its own ordinal and trace name.
template<int Result>
inline constexpr auto fixed_result = [](Cpu &c) { c.r[2] = static_cast<std::uint32_t>(Result); };

std::uint32_t def(const std::string &library, std::uint32_t ordinal, const char *name, HleFunction function);

}

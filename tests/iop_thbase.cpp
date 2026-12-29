// Link the thread and semaphore imports used by retail IRX, then run blocking callers in IOP threads.
#include "iop_module_fixture.hpp"
#include "iop/kernel.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <vector>

namespace {
namespace iop = ps2::iop;
namespace kernel = ps2::iop::kernel;

int failed = 0, checks = 0;
void check(bool ok, const char *message) {
    ++checks;
    if (!ok) { ++failed; std::fprintf(stderr, "FAIL: %s\n", message); }
}
void check_eq(std::int64_t got, std::int64_t want, const char *message) {
    ++checks;
    if (got != want) { ++failed; std::fprintf(stderr, "FAIL: %s (got %lld, want %lld)\n", message, static_cast<long long>(got), static_cast<long long>(want)); }
}

std::map<unsigned, std::uint32_t> g_thbase, g_thsemap;
std::uint32_t g_base = 0, g_scratch = 0;

std::uint32_t call(std::map<unsigned, std::uint32_t> &library, unsigned index, std::uint32_t a0 = 0, std::uint32_t a1 = 0, std::uint32_t a2 = 0, std::uint32_t a3 = 0) {
    iop::Cpu c{};
    c.r[4] = a0; c.r[5] = a1; c.r[6] = a2; c.r[7] = a3;
    iop::call_hle(c, library.at(index));
    return c.r[2];
}
std::int32_t th(unsigned index, std::uint32_t a0 = 0, std::uint32_t a1 = 0, std::uint32_t a2 = 0, std::uint32_t a3 = 0) {
    return static_cast<std::int32_t>(call(g_thbase, index, a0, a1, a2, a3));
}
std::uint32_t stub_address(const std::vector<unsigned> &list, unsigned index, std::uint32_t table_at) {
    const auto it = std::find(list.begin(), list.end(), index);
    return g_base + table_at + 0x14 + static_cast<std::uint32_t>(it - list.begin()) * 8;
}
int status(int id) { return kernel::thread(id)->status; }
void run() { iop::run(65536); }

// ids written by GetThreadmanIdList
std::vector<int> id_list(int type, std::uint32_t *count = nullptr) {
    const std::uint32_t buf = g_scratch + 0x100, count_at = g_scratch + 0x1F0;
    iop::set_ram32(count_at, 0xDEADBEEFu);
    const int n = th(47, static_cast<std::uint32_t>(type), buf, 16, count_at);
    std::vector<int> ids;
    for (int i = 0; i < n; ++i) ids.push_back(static_cast<int>(iop::ram32(buf + 4u * i)));
    if (count) *count = iop::ram32(count_at);
    return ids;
}
bool has(const std::vector<int> &v, int id) { return std::find(v.begin(), v.end(), id) != v.end(); }

void check_extended_threads(const std::vector<unsigned> &thbase) {
    // 42 GetThreadCurrentPriority: no thread running means the idle thread (127)
    check_eq(th(42), 127, "GetThreadCurrentPriority with no thread running");

    // 44 ReferSystemStatus
    for (unsigned i = 0; i < 0x50; i += 4) iop::set_ram32(g_scratch + i, 0xEEEEEEEEu);
    check_eq(th(44, g_scratch, 0x3C), -1, "ReferSystemStatus refuses a size below 0x40");
    check_eq(th(44, g_scratch, 0x40), 0, "ReferSystemStatus succeeds with size 0x40");
    check_eq(iop::ram32(g_scratch + 0), 0, "ReferSystemStatus: status is 0 in a thread");
    check_eq(iop::ram32(g_scratch + 4), 32, "ReferSystemStatus: the low timer is 32 bits wide");
    check_eq(iop::ram32(g_scratch + 0x3C), 0, "ReferSystemStatus clears the reserved words");
    check_eq(iop::ram32(g_scratch + 0x40), 0xEEEEEEEEu, "ReferSystemStatus writes no more than size bytes");

    // threads: A spins, B stays dormant
    const std::uint32_t spin = g_base + 0x1C0;
    const int A = kernel::create_thread(spin, 0x1000, 20, 0, 0, 0);
    const int B = kernel::create_thread(spin, 0x1000, 30, 0, 0, 0);
    kernel::start_thread(A, 0);
    run();
    check_eq(status(A), kernel::kRun, "thread A runs");
    check_eq(th(42), 20, "GetThreadCurrentPriority inside thread A");

    // 45 ReferThreadRunStatus
    check_eq(th(45, A, g_scratch, 0x2C), 0, "ReferThreadRunStatus on a running thread");
    check_eq(iop::ram32(g_scratch + 0), 1, "ReferThreadRunStatus: status RUN");
    check_eq(iop::ram32(g_scratch + 4), 20, "ReferThreadRunStatus: current priority");
    check_eq(th(45, A, g_scratch, 0x2B), -432, "ReferThreadRunStatus: size too small");
    check_eq(th(45, 9999, g_scratch, 0x2C), -407, "ReferThreadRunStatus: unknown thread");
    check_eq(th(45, static_cast<std::uint32_t>(-5), g_scratch, 0x2C), -407, "ReferThreadRunStatus: negative id");
    check_eq(th(45, B, g_scratch, 0x2C), 0, "ReferThreadRunStatus on a dormant thread");
    check_eq(iop::ram32(g_scratch + 0), 0x10, "ReferThreadRunStatus: status DORMANT");

    // 46 GetThreadStackFreeSize
    check_eq(th(46, B), 0x1000, "GetThreadStackFreeSize of a dormant thread is the whole stack");
    check_eq(th(46, 9999), -407, "GetThreadStackFreeSize: unknown thread");

    // 29 / 30 / 31 / 32 SuspendThread, ResumeThread
    check_eq(th(29, 0), -406, "SuspendThread(TH_SELF) is refused");
    check_eq(th(29, 9999), -407, "SuspendThread: unknown thread");
    check_eq(th(29, B), -413, "SuspendThread of a dormant thread");
    check_eq(th(31, B), -415, "ResumeThread of a thread that is not suspended");
    check_eq(th(31, 0), -406, "ResumeThread(TH_SELF) is refused");
    check_eq(th(29, A), 0, "SuspendThread of the running thread");
    check_eq(status(A), kernel::kSuspend, "thread A is suspended");
    run();
    check_eq(status(A), kernel::kSuspend, "a suspended thread does not run");
    check_eq(th(42), 127, "nothing runs while the only thread is suspended");
    check_eq(th(29, A), -1, "SuspendThread of a suspended thread");
    check(has(id_list(1), A) && has(id_list(1), B), "GetThreadmanIdList(thread) lists suspended and dormant threads");
    check_eq(th(31, A), 0, "ResumeThread");
    run();
    check_eq(status(A), kernel::kRun, "a resumed thread runs again");
    check_eq(th(30, A), 0, "iSuspendThread");
    check_eq(status(A), kernel::kSuspend, "iSuspendThread suspends");
    check_eq(th(32, A), 0, "iResumeThread");
    run();
    check_eq(status(A), kernel::kRun, "iResumeThread resumes");

    // a sleeping thread S (priority 10, above A)
    const int S = kernel::create_thread(stub_address(thbase, 24, 0), 0x1000, 10, 0, 0, 0);
    kernel::start_thread(S, 0);
    run();
    check_eq(status(S), kernel::kWait, "thread S sleeps");
    check(has(id_list(7), S), "GetThreadmanIdList(sleeping threads) lists S");
    check(!has(id_list(7), A), "GetThreadmanIdList(sleeping threads) leaves out A");
    check(has(id_list(9), B) && !has(id_list(9), S), "GetThreadmanIdList(dormant threads)");
    check_eq(th(22, S, g_scratch), 0, "ReferThreadStatus");
    check_eq(iop::ram32(g_scratch + 36), 1, "ReferThreadStatus: wait type SLEEP");
    check_eq(th(46, S), 0x1000 - 0x10, "GetThreadStackFreeSize of a sleeping thread");
    check_eq(th(29, S), 0, "SuspendThread of a sleeping thread");
    check_eq(status(S), kernel::kWaitSuspend, "S is WAIT-SUSPEND");
    check_eq(th(45, S, g_scratch, 0x2C), 0, "ReferThreadRunStatus on a WAIT-SUSPEND thread");
    check_eq(iop::ram32(g_scratch + 0), 0x0C, "ReferThreadRunStatus: status WAIT-SUSPEND");
    check_eq(iop::ram32(g_scratch + 8), 1, "ReferThreadRunStatus: wait type SLEEP");
    check(has(id_list(7), S), "a WAIT-SUSPEND sleeper is still in the sleeping list");
    check_eq(th(31, S), 0, "ResumeThread of a WAIT-SUSPEND thread");
    check_eq(status(S), kernel::kWait, "S waits again");
    check_eq(th(29, S), 0, "SuspendThread again");
    check_eq(th(25, S), 0, "WakeupThread of a WAIT-SUSPEND sleeper");
    check_eq(status(S), kernel::kSuspend, "the wake-up ends the wait but S stays suspended");
    run();
    check_eq(status(S), kernel::kSuspend, "S does not run while suspended");
    check_eq(th(31, S), 0, "ResumeThread after the wake-up");
    run();
    check_eq(status(S), kernel::kDormant, "S runs on and exits");

    // a thread that suspends itself (the SuspendThread import is its entry; the thread's own id is the argument)
    const int T = kernel::create_thread(stub_address(thbase, 29, 0), 0x1000, 10, 0, 0, 0);
    kernel::start_thread(T, static_cast<std::uint32_t>(T));
    run();
    check_eq(status(T), kernel::kSuspend, "SuspendThread on itself from inside the thread");
    check_eq(th(31, T), 0, "ResumeThread of the self-suspended thread");
    run();
    check_eq(status(T), kernel::kDormant, "the self-suspended thread goes on and exits");
}

void check_module_wait(int module, const std::vector<unsigned> &modload, std::uint32_t rotate) {
    // A is still running the spin loop. Park the two real module entry
    // threads before their first instruction to control completion order.
    auto *caller = kernel::current();
    if (!caller) return check(false, "StartModule needs a running thread");
    const int tid = caller->id;
    const auto load = stub_address(modload, 7, 0x160), start = stub_address(modload, 8, 0x160);
    constexpr std::uint32_t sentinel = 0xfeed1234;
    const auto old_result = g_scratch + 0x200, new_result = old_result + 4;
    constexpr char path[] = "rom0:SYNCTEST";
    kernel::register_hle_module("SYNCTEST", {});
    std::memcpy(iop::ram_ptr(g_scratch), path, sizeof path);
    iop::set_ram32(old_result, sentinel);
    std::map<unsigned, std::uint32_t> imports{{7, iop::ram32(load) & 0x03ffffffu}};
    const auto loaded = call(imports, 7, g_scratch, 0, 0, old_result);
    check(kernel::modules().contains(static_cast<int>(loaded)) && status(tid) == kernel::kRun,
          "native LoadStartModule returns without blocking");
    check_eq(iop::ram32(old_result), 0, "native LoadStartModule publishes its immediate result");
    const auto count = kernel::thread_count();
    check_eq(kernel::call_guest(start, module), static_cast<std::uint32_t>(-100),
             "an interrupt cannot wait for StartModule");
    check_eq(kernel::thread_count(), count, "rejected StartModule creates no entry thread");
    const auto running_order = caller->order;
    kernel::call_guest(rotate, 0);
    check(caller->order != running_order, "iRotate moves a running thread");
    run();

    const auto begin = [&](std::uint32_t result) {
        iop::set_ram32(result, sentinel);
        auto &c = iop::g_cpu;
        c.r[4] = module;
        c.r[5] = c.r[6] = c.r[7] = 0;
        c.r[29] = g_scratch + 0x300;
        iop::set_ram32(c.r[29] + 16, result);
        iop::call_hle(c, iop::ram32(start) & 0x03ffffffu);
        const int child = kernel::thread_ids().back();
        check_eq(status(tid), kernel::kWait, "StartModule blocks the caller");
        const auto waiting_order = caller->order;
        kernel::call_guest(rotate, 0); // interrupt before the first scheduler switch
        check(caller->order == waiting_order, "iRotate cannot invalidate an outstanding wait");
        check_eq(th(29, child), 0, "hold module entry");
        run();
        return child;
    };
    const int old = begin(old_result);
    check_eq(th(29, tid), 0, "suspend first module wait");
    check_eq(th(18, tid), 0, "release first module wait");
    check_eq(status(tid), kernel::kSuspend, "release does not resume a suspended caller");
    check_eq(th(31, tid), 0, "resume released caller");
    run();
    const int next = begin(new_result);
    check_eq(th(29, tid), 0, "suspend the replacement wait");
    check_eq(th(31, old), 0, "allow the abandoned start to finish");
    run();
    check_eq(status(old), kernel::kDormant, "the abandoned entry actually returned");
    check_eq(status(tid), kernel::kWaitSuspend, "old module exit cannot wake the new wait");
    check_eq(iop::ram32(old_result), sentinel, "old module exit cannot overwrite the released address");
    check_eq(iop::ram32(new_result), sentinel, "the current result is still pending");
    check_eq(th(31, tid), 0, "resume while still waiting");
    check_eq(status(tid), kernel::kWait, "resume keeps the same module wait");
    check_eq(th(29, tid), 0, "suspend again before the matching completion");
    check_eq(th(31, next), 0, "allow the replacement start to finish");
    run();
    check_eq(status(tid), kernel::kSuspend, "matching completion preserves suspension");
    check_eq(caller->context.r[2], module, "matching completion returns the module id");
    check_eq(iop::ram32(new_result), 0, "matching completion publishes the entry result");
    check_eq(th(31, tid), 0, "resume the completed caller");
    run();
}

void check_semaphore_list(int W, int sema) {
    check_eq(th(45, W, g_scratch, 0x2C), 0, "ReferThreadRunStatus on a semaphore waiter");
    check_eq(iop::ram32(g_scratch + 8), 3, "wait type SEMA");
    check_eq(iop::ram32(g_scratch + 12), sema, "wait id is the semaphore");
    std::uint32_t count = 0;
    auto waiters = id_list(sema, &count);
    check(waiters.size() == 1 && waiters[0] == W && count == 1, "GetThreadmanIdList(semaphore id) lists its waiters");
    auto semas = id_list(2, &count);
    check(semas.size() == 10 && count == 10 && has(semas, sema), "GetThreadmanIdList(semaphores)");
    check_eq(th(47, 2, g_scratch + 0x100, 3, g_scratch + 0x1F0), 3, "GetThreadmanIdList writes at most bufsize ids");
    check_eq(iop::ram32(g_scratch + 0x1F0), 10, "GetThreadmanIdList still counts all objects");
    check_eq(th(47, 2, g_scratch + 0x100, 3, 0), 3, "GetThreadmanIdList accepts a NULL count");
    check_eq(th(47, 12345, g_scratch + 0x100, 4, 0), -431, "GetThreadmanIdList: an id that is no object");
}

}  // namespace

int main() {
    const std::vector<unsigned> thbase{6, 10, 17, 18, 22, 24, 25, 26, 29, 30, 31, 32, 33, 42, 44, 45, 46, 47};
    const std::vector<unsigned> thsemap{4, 6, 8, 9};
    const std::vector<unsigned> modload{7, 8};
    const iop_fixture::Imports imports[]{{0, "thbase", thbase}, {0x100, "thsemap", thsemap}, {0x160, "modload", modload}};
    auto module = iop_fixture::module(0x200, 0x1E0, imports);
    const std::uint32_t spin = 0x1000FFFFu;  // 0x1C0 in the image: beq zero, zero, .
    std::memcpy(&module.at(0x2C0), &spin, sizeof spin);

    iop::reset();
    const int module_id = iop::load_module_buffer(module, "thbase-test.irx", "");
    check(module_id > 0, "synthetic IOP module loads");
    if (module_id <= 0) return 1;
    g_base = kernel::modules().at(module_id).base;
    for (unsigned index : thbase) {
        const std::uint32_t op = iop::ram32(stub_address(thbase, index, 0));
        check(op >> 26 == iop::kHleOpcode, "thbase import links to an HLE function");
        g_thbase[index] = op & 0x03FFFFFFu;
    }
    for (unsigned index : thsemap) {
        const auto op = iop::ram32(stub_address(thsemap, index, 0x100));
        check(op >> 26 == iop::kHleOpcode, "thsemap import links to an HLE function");
        g_thsemap[index] = op & 0x03FFFFFFu;
    }
    run();  // finish the module's start thread
    g_scratch = kernel::alloc(0x1000);

    check_extended_threads(thbase);

    const int S = kernel::create_thread(stub_address(thbase, 24, 0), 0x1000, 10, 0, 0, 0);
    kernel::start_thread(S, 0);
    run();
    check_eq(status(S), kernel::kWait, "thread S sleeps");
    check_eq(th(22, S, g_scratch), 0, "ReferThreadStatus");
    check_eq(iop::ram32(g_scratch + 36), 1, "ReferThreadStatus: wait type SLEEP");
    check_eq(th(26, S), 0, "iWakeupThread releases the sleeper");
    run();
    check_eq(status(S), kernel::kDormant, "the sleeper returns after waking");

    // a thread waiting for a semaphore; object ids above 9 so they cannot be taken for a TMID_ type
    int sema = 0;
    for (int i = 0; i < 10; ++i) {
        iop::set_ram32(g_scratch + 0, 0); iop::set_ram32(g_scratch + 4, 0);
        iop::set_ram32(g_scratch + 8, 0); iop::set_ram32(g_scratch + 12, 1);
        sema = static_cast<int>(call(g_thsemap, 4, g_scratch));
    }
    check(sema > 9, "tenth semaphore has an id above 9");
    const int W = kernel::create_thread(stub_address(thsemap, 8, 0x100), 0x1000, 10, 0, 0, 0);
    kernel::start_thread(W, static_cast<std::uint32_t>(sema));
    run();
    check_eq(status(W), kernel::kWait, "thread W waits for the semaphore");
    check_eq(th(22, W, g_scratch), 0, "ReferThreadStatus on a semaphore waiter");
    check_eq(iop::ram32(g_scratch + 36), 3, "wait type SEMA");
    check_eq(iop::ram32(g_scratch + 40), sema, "wait id identifies the semaphore");
    check_semaphore_list(W, sema);

    // Each run advances ~222 us. The 300 us timer from the old execution
    // expires during the second run, well before the restarted thread is due.
    const int delayed = kernel::create_thread(stub_address(thbase, 33, 0), 0x1000, 10, 0, 0, 0);
    kernel::start_thread(delayed, 300);
    run();
    check_eq(status(delayed), kernel::kWait, "first delay is pending");
    check_eq(th(10, delayed), 0, "terminate a delayed thread");
    check_eq(th(6, delayed, 600), 0, "restart with a longer delay");
    run();
    check_eq(status(delayed), kernel::kWait, "an older delay cannot wake the new execution");
    run();
    run();
    check_eq(status(delayed), kernel::kDormant, "the current delay returns once");

    check_eq(call(g_thsemap, 6, sema), 0, "SignalSema releases the waiter");
    run();
    check_eq(status(W), kernel::kDormant, "the semaphore waiter returns");
    check_eq(th(6, W, sema), 0, "start a second wait");
    run();
    check_eq(status(W), kernel::kWait, "no token before termination");
    check_eq(th(10, W), 0, "terminate a semaphore waiter");
    check_eq(call(g_thsemap, 6, sema), 0, "signal after termination retains one token");
    check_eq(th(6, W, sema), 0, "restart the waiter");
    run();
    check_eq(status(W), kernel::kDormant, "restarted thread consumes the retained token");

    // A handler may call an import, but cannot block the interrupted thread.
    kernel::call_guest(stub_address(thsemap, 8, 0x100), sema);
    check_eq(call(g_thsemap, 6, sema), 0, "signal after a rejected interrupt wait");
    check_eq(call(g_thsemap, 9, sema), 0, "failed wait leaves no waiter that could steal a permit");
    check_eq(call(g_thsemap, 6, sema), 0, "restore the permit consumed by PollSema");
    check_eq(th(6, W, sema), 0, "start after a rejected interrupt wait");
    run();
    check_eq(status(W), kernel::kDormant, "the permit is still available to the next waiter");

    check_module_wait(module_id, modload, stub_address(thbase, 17, 0));
    std::printf("thbase: %d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}

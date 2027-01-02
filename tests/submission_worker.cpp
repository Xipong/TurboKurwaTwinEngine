// Match the include order of a renderer that has already seen generated.hpp.
// The guest entry must not hide Linux's host syscall in queue_wait.hpp.
#include <cstdint>
namespace ps2 { struct Cpu; void syscall(Cpu &, std::uint32_t); }

#include "concurrent_submissions.hpp"
#include "submission_worker.hpp"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <semaphore>

using namespace ps2::renderer::gpu;
using namespace std::chrono_literals;
#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "%d: %s\n", __LINE__, #expr); std::abort(); } } while (false)

namespace {
using Signal = std::binary_semaphore;
void await(Signal &s) { CHECK(s.try_acquire_for(5s)); }

template<class Exception>
void rejects(auto action) {
    try { action(); CHECK(false); } catch (const Exception &) {}
}

struct Ledger {
    std::uint64_t last{};
    unsigned executions{};
    Signal entered{0}, resume{0};
};
struct Job {
    Ledger *ledger{};
    std::shared_ptr<int> lease;
    std::uint64_t value{};
    bool hold{}, fail{};
};
struct Broken {};
using Worker = SubmissionWorker<Job, 2>;

void execute(Job &job) {
    auto &ledger = *job.ledger;
    ++ledger.executions;
    CHECK(job.value == ledger.last + 1);
    ledger.last = job.value; // not visible via published_fence while held
    if (job.hold) {
        ledger.entered.release();
        await(ledger.resume);
    }
    if (job.fail) throw Broken{};
}
Signal waking{0}, finish_wake{0};
unsigned wakes{};
void held_wake() {
    waking.release();
    await(finish_wake);
    ++wakes;
}
void count_wake() { ++wakes; }

void ownership() {
    Ledger ledger;
    Worker worker(ledger.last, execute);
    CHECK(!worker.outstanding());
    Job unrelated;
    rejects<std::logic_error>([&] { worker.publish(unrelated); });
    ledger.last = 17; // synchronous submission while the recorder owns the queue
    auto &abandoned = worker.slot();
    std::weak_ptr<int> discarded = abandoned.lease = std::make_shared<int>();
    auto &first = worker.slot();
    CHECK(discarded.expired() && !first.lease && !worker.outstanding());
    first = {&ledger, std::make_shared<int>(), 18, true};
    std::weak_ptr<int> lease = first.lease;
    worker.publish(first, held_wake);
    await(ledger.entered);
    CHECK(worker.outstanding() == 1 && worker.published_fence() == 17 && !lease.expired());
    auto &second = worker.slot();
    second = {&ledger, {}, 19};
    worker.publish(second, count_wake);
    rejects<std::logic_error>([&] { worker.slot(); });
    CHECK(worker.outstanding() == 2 && worker.published_fence() == 17);
    ledger.resume.release();
    await(waking);
    CHECK(worker.outstanding() == 1 && worker.published_fence() == 18 && lease.expired());
    // Reuse the first slot while its saved notification is still executing.
    auto &third = worker.slot();
    CHECK(!third.hold && !third.lease);
    third = {&ledger, {}, 20};
    worker.publish(third);
    finish_wake.release();
    worker.drain();
    CHECK(worker.published_fence() == 20 && ledger.executions == 3);
    for (unsigned i = 1; i <= 4096; ++i) {
        auto &slot = worker.slot();
        slot = {&ledger, {}, 20 + i};
        worker.publish(slot);
        if (!(i % 2)) worker.drain();
    }
    CHECK(ledger.last == 4116 && ledger.executions == 4099);
    worker.shutdown();
    worker.shutdown();
    CHECK(wakes == 2);
    rejects<std::logic_error>([&] { worker.slot(); });
}

void shutdown_and_failure() {
    for (bool fail : {false, true}) {
        Ledger ledger;
        std::weak_ptr<int> lease;
        {
            Worker worker(ledger.last, execute);
            auto &first = worker.slot();
            first = {&ledger, {}, 1, true, fail};
            worker.publish(first);
            await(ledger.entered);
            auto &second = worker.slot();
            second = {&ledger, std::make_shared<int>(), 2};
            lease = second.lease;
            worker.publish(second, count_wake);
            ledger.resume.release();
            if (fail) {
                rejects<Broken>([&] { worker.drain(); });
                CHECK(lease.expired());
                rejects<Broken>([&] { worker.slot(); });
                rejects<Broken>([&] { worker.shutdown(); });
            }
            // Success intentionally leaves both handoffs to the destructor.
        }
        CHECK(lease.expired() && ledger.executions == (fail ? 1u : 2u));
    }
    CHECK(wakes == 4);
    Ledger ledger;
    Worker idle(ledger.last, execute);
    std::weak_ptr<int> abandoned = idle.slot().lease = std::make_shared<int>();
    idle.shutdown();
    CHECK(abandoned.expired() && !ledger.executions);
}
} // namespace

// Synchronous recorders use a real SubmissionQueue with a synthetic timeline.
struct At1VkDeviceImpl {
    std::atomic<At1VkSubmissionIndex> completed{};
    At1VkSubmissionIndex next{};
    Signal polling{0}, release{0};
};
extern "C" At1VkSubmissionIndex at1VkDeviceGetCompletedSubmissionIndex(At1VkDevice device) {
    return device->completed.load();
}
extern "C" At1VkSubmissionIndex at1VkDeviceObserveCompletedPrefix(At1VkDevice device, At1VkSubmissionIndex target) {
    return std::min(device->completed.load(), target);
}
extern "C" At1VkBool at1VkDevicePoll(At1VkDevice device, At1VkBool wait, const At1VkSubmissionIndex *target) {
    if (!wait) return false;
    CHECK(target && *target == 1);
    device->polling.release();
    await(device->release);
    return false; // first waiter must cancel its turn even on a poll failure
}
extern "C" At1VkSubmissionIndex at1VkSubmit(At1VkDevice device, size_t, const At1VkCommandBuffer *) {
    return ++device->next;
}
extern "C" At1VkSubmissionIndex at1VkSubmitWithAdmission(At1VkDevice, size_t, const At1VkCommandBuffer *,
                                                          At1VkSubmissionAdmissionCallback, void *) {
    std::abort();
}

static void concurrent_recorders() {
    using Work = SubmissionTurns::Work;
    At1VkDeviceImpl device;
    ConcurrentSubmissions<1> queue;
    queue.bind(&device);
    const auto live = [] {};
    const auto record = [](auto &ledger) { return ledger.submit({}, [](auto fence) { CHECK(fence); }); };
    CHECK(queue.submit(Work::source, live, record) == 1);
    std::thread source([&] {
        rejects<std::runtime_error>([&] { queue.submit(Work::source, live, record); });
    });
    await(device.polling);
    device.completed = 1;
    Signal entered{0};
    unsigned visits{};
    std::thread visual([&] {
        CHECK(queue.submit(Work::visual, [&] { if (!visits++) entered.release(); }, record) == 2);
    });
    await(entered); // the turn lock is free while the other recorder polls
    device.release.release();
    source.join();
    visual.join();
    CHECK(visits >= 2); // one credit, queued peer first, retry after cancellation
    device.completed = 2;
    rejects<Broken>([&] {
        queue.submit(Work::visual, live, [](auto &) -> At1VkSubmissionIndex { throw Broken{}; });
    });
    CHECK(queue.submit(Work::source, live, record) == 3);
}

int main() {
    ownership();
    shutdown_and_failure();
    concurrent_recorders();
}

#include "submission_queue.hpp"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>

using Queue = ps2::renderer::gpu::SubmissionQueue<2>;
using Fence = At1VkSubmissionIndex;

#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "%d: %s\n", __LINE__, #expr); std::abort(); } } while (false)

struct At1VkCommandBufferImpl {} first, second;
struct At1VkDeviceImpl {
    Fence next{}, completed{}, observed{}, waited{};
    unsigned submits{}, polls{}, waits{}, queries{};
    bool reject{}, timeout{}, lost{};
};

extern "C" Fence at1VkSubmitWithAdmission(At1VkDevice device, size_t count, const At1VkCommandBuffer *commands,
                                          At1VkSubmissionAdmissionCallback admitted, void *context) {
    CHECK(commands && count && commands[0] == &first);
    if (admitted) {
        CHECK(count == 2 && commands[1] == &second);
        admitted(device->next, context); // Reservation can precede a driver rejection.
    } else CHECK(count == 1);
    ++device->submits;
    return device->reject ? 0 : device->next;
}
extern "C" Fence at1VkSubmit(At1VkDevice device, size_t count, const At1VkCommandBuffer *commands) {
    return at1VkSubmitWithAdmission(device, count, commands, nullptr, nullptr);
}
extern "C" Fence at1VkDeviceGetCompletedSubmissionIndex(At1VkDevice device) { return device->completed; }
extern "C" Fence at1VkDeviceObserveCompletedPrefix(At1VkDevice device, Fence target) {
    ++device->queries;
    return std::min(target, device->observed);
}
extern "C" At1VkBool at1VkDevicePoll(At1VkDevice device, At1VkBool wait, const Fence *target) {
    if (wait) {
        CHECK(target && *target);
        ++device->waits;
        device->waited = *target;
        if (device->timeout) return false;
        device->completed = *target;
        return true;
    }
    CHECK(!target);
    ++device->polls;
    device->completed = std::max(device->completed, device->observed);
    return device->completed >= device->next;
}

static void admitted(Fence value, void *context) { *static_cast<Fence *>(context) = value; }

int main() try {
    Queue queue;
    At1VkDeviceImpl device;
    queue.bind(&device);
    const At1VkCommandBuffer batch[]{&first, &second};
    const auto one = std::span(batch).first(1);
    const auto live = [&] { if (device.lost) throw std::runtime_error("loss callback"); };
    const auto validate = [&](Fence fence) { CHECK(fence == device.next); live(); };
    unsigned services{};
    const auto service = [&] { ++services; };
    CHECK(queue.available(2, live, service) == 2 && !services && !device.polls);
    device.next = 4;
    CHECK(queue.submit(one, validate) == 4);
    device.next = 7;
    Fence reserved{};
    CHECK(queue.submit(batch, [&](Fence fence) {
        CHECK(reserved == fence && queue.last == 4 && queue.size() == 1);
        validate(fence);
    }, admitted, &reserved) == 7);
    CHECK(queue.oldest() == 4 && !queue.credits() && !queue.credits(1));
    try { (void)queue.submit(one, validate); CHECK(false); } catch (const std::logic_error &) {}
    CHECK(device.submits == 2 && queue.last == 7);
    CHECK(!queue.available(2, live, service) && services == 2 && device.polls == 1);
    device.observed = 4;
    CHECK(Queue::handoff_credits(&device, 2, 1, 7) == 0);
    CHECK(Queue::handoff_credits(&device, 2, 1, 4) == 1);
    const auto queries = device.queries;
    CHECK(Queue::handoff_credits(&device, 1, 1, 4) == 0 && device.queries == queries);
    CHECK(queue.size() == 2 && !device.completed); // observation does not reclaim the worker's ring
    CHECK(queue.available(2, live, service) == 1 && services == 4 && device.polls == 2);
    CHECK(queue.oldest() == 7 && queue.partial_retirements == 1);
    device.completed = 3;
    queue.collect();
    CHECK(queue.partial_retirements == 1 && queue.oldest() == 7);
    device.next = 9;
    CHECK(queue.submit(one, validate) == 9); // wrap around
    unsigned spans{};
    queue.admit(1, live, service, [&](Fence oldest, auto wait) {
        CHECK(oldest == (spans++ ? 9 : 7));
        wait();
        CHECK(device.waited == oldest);
    });
    CHECK(spans == 2 && device.waits == 2 && services == 8 && queue.partial_retirements == 2);
    CHECK(queue.size() == 0 && queue.last == 9 && !queue.oldest());

    device.next = 12;
    CHECK(queue.submit(one, validate) == 12);
    const auto target = queue.oldest(); // copied before dropping the turn lock
    device.timeout = true;
    CHECK(!Queue::wait_for(&device, target) && queue.size() == 1 && device.waits == 3);
    device.observed = 15;
    CHECK(Queue::wait_for(&device, target) && device.waits == 3);
    queue.collect();
    CHECK(!queue.size() && queue.last == 12 && queue.partial_retirements == 2);

    device = {};
    queue.bind(&device);
    CHECK(!queue.last && !queue.size() && queue.partial_retirements == 2);
    device.next = 1;
    CHECK(queue.submit(one, validate) == 1);
    device.next = 2;
    device.reject = true;
    try { (void)queue.submit(batch, [](Fence fence) { CHECK(!fence); }, admitted, &reserved); CHECK(false); }
    catch (const std::runtime_error &) {}
    CHECK(reserved == 2 && queue.last == 1 && queue.size() == 1);
    try { (void)queue.submit(one, validate); CHECK(false); } catch (const std::logic_error &) {}
    CHECK(device.submits == 2); // a rejected batch may have consumed uploads

    device = {};
    queue.bind(&device);
    device.next = 1;
    try {
        (void)queue.submit(one, [&](Fence fence) { device.lost = true; validate(fence); });
        CHECK(false);
    } catch (const std::runtime_error &) {}
    CHECK(!queue.last && !queue.size() && device.submits == 1);

    // The producer can observe the preceding fence just after the worker's
    // last poll. The next admitted encoder must not overwrite the full ring.
    device = {};
    queue.bind(&device);
    device.next = 1;
    CHECK(queue.submit(one, validate) == 1);
    device.next = 2;
    CHECK(queue.submit(one, validate) == 2);
    queue.poll(live, service);
    device.observed = 1;
    CHECK(Queue::handoff_credits(&device, 2, 1, 1) == 1);
    queue.collect();
    CHECK(!device.completed && queue.size() == 2);
    device.next = 3;
    CHECK(queue.submit(one, validate) == 3);
    CHECK(queue.size() == 2 && queue.oldest() == 2 && !device.waits && device.polls == 1);

    // A transient timeout on the blocking path is not a completion. Retry
    // the same oldest receipt only while the device is still live.
    device.timeout = true;
    queue.admit(2, live, service, [&](Fence oldest, auto wait) {
        CHECK(oldest == 2 && device.waits < 2);
        wait();
        if (device.timeout) CHECK(queue.size() == 2);
        device.timeout = false;
    });
    CHECK(device.waits == 2 && queue.oldest() == 3 && queue.credits() == 1);
    try { (void)queue.submit(one, [](Fence fence) { CHECK(!fence); }); CHECK(false); }
    catch (const std::runtime_error &) {}
    CHECK(queue.last == 3 && queue.size() == 1); // duplicate receipt was not published
} catch (const std::exception &error) {
    std::fprintf(stderr, "%s\n", error.what());
    return 1;
}

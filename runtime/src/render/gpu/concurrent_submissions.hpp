#pragma once

#include "submission_queue.hpp"
#include "submission_turns.hpp"
#include <condition_variable>
#include <mutex>
#include <stdexcept>

namespace ps2::renderer::gpu {

// Two independent synchronous recorders (one per work class). Unlike a
// SubmissionWorker, each caller finishes its own encoder and needs the actual
// submission receipt before returning. Share the same FIFO and turn policy.
template<unsigned Capacity>
class ConcurrentSubmissions {
    using Queue = SubmissionQueue<Capacity>;
    At1VkDevice device_{};
    Queue queue_;
    SubmissionTurns turns_;
    std::mutex mutex_;
    std::condition_variable changed_;

public:
    // Bind before starting either recorder; rebind only after both stop.
    void bind(At1VkDevice device) {
        device_ = device;
        queue_.bind(device);
        turns_ = {};
    }

    // Keep admission, finish, submit and publication in one turn. A device
    // wait uses only a copied fence so the other recorder can register its
    // request or make progress. Check the ledger anew after every wake.
    template<class RequireLive, class Record>
    At1VkSubmissionIndex submit(SubmissionTurns::Work work, RequireLive require_live, Record record) {
        std::unique_lock lock(mutex_);
        struct Request {
            ConcurrentSubmissions &owner;
            SubmissionTurns::Work work;
            ~Request() {
                owner.turns_.cancel(work);
                owner.changed_.notify_all();
            }
        } request{*this, work};
        for (;;) {
            require_live();
            queue_.collect();
            const auto free = queue_.credits();
            if (turns_.admit(work, free)) return record(queue_);
            if (free) {
                changed_.wait(lock);
                continue;
            }
            const auto target = queue_.oldest();
            lock.unlock();
            const bool ok = Queue::wait_for(device_, target);
            lock.lock();
            if (!ok) throw std::runtime_error("Cannot retire oldest Vulkan submission");
        }
    }
};

} // namespace ps2::renderer::gpu

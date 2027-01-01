#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <memory>
#include <mutex>
#include <thread>
#include <stdexcept>
#include <utility>
#include <vector>

namespace ps2::audio::source_work {

// Each lane owns its worker(s) and a replaceable request per slot. Workers
// select the oldest runnable request. Shared-prefix work can release the
// lock for the prefix read without removing the replaceable request.
// Work::read() must finish or cancel its private work before destruction.
template<class Work, std::size_t Slots, std::size_t Readers = 1, bool SharedPrefix = false>
class ReplaceableLoader {
    static_assert(Slots > 0 && Readers > 0);
public:
    void start() {
        for (auto &reader : readers_)
            if (!reader.joinable()) reader = std::jthread([this] { run(); });
    }

    ~ReplaceableLoader() {
        {
            std::lock_guard lock(mutex);
            stopped_ = true;
        }
        changed.notify_all();
    }

    void set(unsigned index, std::shared_ptr<Work> request) {
        if (index >= Slots) throw std::out_of_range("audio source slot");
        {
            std::lock_guard lock(mutex);
            if (queue_[index].work == request) return;
            queue_[index].work.swap(request);
            queue_[index].order = order_++;
        }
        changed.notify_all();
    }

    // Prefix completion and source replacement can both unblock a reader.
    std::mutex mutex;
    std::condition_variable changed;

private:
    struct Request {
        std::shared_ptr<Work> work;
        std::uint64_t order{};
    };

    void run() {
        for (;;) {
            std::unique_lock lock(mutex);
            Request *next = nullptr;
            changed.wait(lock, [&] {
                if (stopped_) return true;
                for (auto &entry : queue_) {
                    if (!entry.work) continue;
                    if constexpr (SharedPrefix) {
                        if (!entry.work->runnable()) continue;
                    }
                    if (!next || entry.order < next->order) next = &entry;
                }
                return next != nullptr;
            });
            if (stopped_) return;
            if constexpr (SharedPrefix) {
                // A prefix may serve multiple requests. Leave their requests
                // replaceable until the prefix has actually arrived.
                if (auto prefix = next->work->claim_prefix()) {
                    lock.unlock();
                    prefix->read_claimed_prefix();
                    continue;
                }
            }
            auto work = std::move(next->work);
            lock.unlock();
            work->read();
        }
    }

    std::array<Request, Slots> queue_{};
    std::uint64_t order_{};
    bool stopped_{};
    std::array<std::jthread, Readers> readers_; // join before releasing queue or locks
};


// An immutable source lease and one demand-shared initial window. Source
// supplies size and checked positional read; the owner keeps identity and
// playback caches separate. Shared-prefix reads never hold the lane lock.
template<class Source, std::size_t WindowBytes>
class WarmPrefix {
    static_assert(WindowBytes > 0);
public:
    WarmPrefix(std::mutex &mutex, std::condition_variable &changed)
        : mutex_(mutex), changed_(changed) {}
    Source source{};
    bool primed{};

    enum class Prefix { cold, reading, ready };
    // Writers still own mutex_. The play command can acquire
    // immutable ready bytes without contending for an unrelated voice.
    std::atomic<Prefix> prefix_state{Prefix::cold};
    std::vector<std::uint8_t> prefix;
    // Called under the supplied mutex. Only the caller that observes cold performs
    // I/O. A consumer seeing reading leaves its request replaceable in its slot.
    bool claim_prefix() {
        if (prefix_state != Prefix::cold) return false;
        prefix_state = Prefix::reading;
        return true;
    }

    void read_claimed_prefix() {
        try {
            prefix.resize(std::min<std::uint64_t>(WindowBytes, source.size));
            source.read(0, prefix.data(), prefix.size());
        } catch (const std::exception &) {
            prefix.clear();
        }
        {
            std::lock_guard lock(mutex_);
            prefix_state.store(Prefix::ready, std::memory_order_release);
        }
        changed_.notify_all();
    }

    void read() {
        {
            std::lock_guard lock(mutex_);
            if (!claim_prefix()) return; // another reader owns it
        }
        read_claimed_prefix();
    }

    bool wait_for_prefix(const std::atomic<bool> *canceled = nullptr) {
        if (canceled && canceled->load(std::memory_order_acquire)) return false;
        read();
        std::unique_lock lock(mutex_);
        changed_.wait(lock, [&] {
            return prefix_state == Prefix::ready ||
                (canceled && canceled->load(std::memory_order_acquire));
        });
        return !canceled || !canceled->load(std::memory_order_acquire);
    }

    void cancel(std::atomic<bool> &canceled) {
        {
            // Share the prefix waiter's mutex so retirement cannot arrive
            // between its predicate check and going to sleep.
            std::lock_guard lock(mutex_);
            canceled.store(true, std::memory_order_release);
        }
        changed_.notify_all();
    }

private:
    std::mutex &mutex_;
    std::condition_variable &changed_;
};

} // namespace ps2::audio::source_work

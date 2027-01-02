#pragma once

#include "ps2/audio_source_work.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <future>
#include <memory>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

namespace ps2 {

// One owner, one FIFO worker and at most one waiting range per slot. Source
// must retain its backing and provide an exact, worker-safe positional read
// (throw on failure). Only the owner sees destinations, polls and deadlines.
template<class Source, std::size_t Slots>
class RangeReader {
    using Bytes = std::vector<std::uint8_t>;
    struct Job {
        Source source;
        std::uint64_t offset;
        std::size_t count;
        std::promise<Bytes> completion{};

        void read() noexcept {
            try {
                Bytes bytes(count);
                static_assert(std::is_void_v<decltype(source.read(offset, bytes.data(), count))>);
                source.read(offset, bytes.data(), count);
                completion.set_value(std::move(bytes));
            } catch (...) {
                completion.set_exception(std::current_exception());
            }
        }
    };

public:
    void submit(unsigned slot, Source source, std::uint64_t offset, std::size_t count) {
        auto &result = results_.at(slot);
        if (offset > source.size || count > source.size - offset)
            throw std::out_of_range("read outside source extent");
        auto job = std::make_shared<Job>(std::move(source), offset, count);
        auto next = job->completion.get_future();
        if (count) {
            worker_.start();
            worker_.set(slot, std::move(job));
        } else {
            job->completion.set_value(Bytes{});
            worker_.set(slot, {});
        }
        result = std::move(next);
    }

    // Replacing or dropping a promise future never joins the worker. A read
    // already underway can only complete its own detached result; a queued
    // read releases its source without running.
    void cancel(unsigned slot) {
        results_.at(slot) = {};
        worker_.set(slot, {});
    }

    const std::future<Bytes> &result(unsigned slot) const { return results_.at(slot); }

    Bytes take(unsigned slot) {
        auto &result = results_.at(slot);
        if (!result.valid()) throw std::logic_error("no pending range");
        return result.get();
    }

private:
    std::array<std::future<Bytes>, Slots> results_;
    audio::source_work::ReplaceableLoader<Job, Slots> worker_;
};

} // namespace ps2

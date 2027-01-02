#pragma once

#include "ps2/audio_source_work.hpp"
#include <functional>
#include <span>

namespace ps2::audio::source_work {

struct MonoClip {
    std::uint32_t sample_rate{};
    std::vector<std::uint8_t> encoded;
    std::vector<std::int16_t> pcm;
    std::size_t footprint() const { return encoded.capacity() + pcm.capacity() * sizeof(std::int16_t); }
};

// A completely prefetched clip can serve multiple plays. A partial prefix
// is shared for I/O only; replay still compares the complete encoded bytes.
template<class Source, std::size_t WindowBytes>
struct ClipPrefix : WarmPrefix<Source, WindowBytes> {
    using WarmPrefix<Source, WindowBytes>::WarmPrefix;
    bool decoding{}; // protected by the owning lane's mutex
    std::weak_ptr<const MonoClip> prefetched_clip;
};

template<class Member, class Candidate, auto Decode, std::size_t ReplayBudget>
class MonoLoad {
    std::mutex &mutex_;
    std::condition_variable &changed_;
public:
    MonoLoad(std::mutex &mutex, std::condition_variable &changed, std::shared_ptr<Member> source, Candidate candidate)
        : mutex_(mutex), changed_(changed), member(std::move(source)), previous(std::move(candidate)) {}
    std::shared_ptr<Member> member;
    Candidate previous;
    std::shared_ptr<const MonoClip> clip;
    std::atomic<bool> ready{false};

    bool runnable() const {
        return member->prefix_state != Member::Prefix::reading && !member->decoding;
    }

    std::shared_ptr<Member> claim_prefix() {
        if (!member->primed) return {};
        if (member->claim_prefix()) return member;
        if (member->prefix.size() == member->source.size) {
            clip = member->prefetched_clip.lock();
            member->decoding = !clip;
        }
        return {};
    }

    void read() noexcept {
        if (!clip) {
            decode();
            if (member->primed && member->prefix.size() == member->source.size) {
                {
                    std::lock_guard lock(mutex_);
                    member->decoding = false;
                    member->prefetched_clip = clip;
                }
                changed_.notify_all();
            }
        }
        ready.store(true, std::memory_order_release);
        ready.notify_all();
    }

private:
    void decode() noexcept {
        try {
            std::vector<std::uint8_t> storage;
            std::span<const std::uint8_t> encoded = member->prefix;
            if (encoded.size() != member->source.size) {
                storage.resize(member->source.size);
                std::copy(encoded.begin(), encoded.end(), storage.begin());
                member->source.read(encoded.size(), storage.data() + encoded.size(),
                                    storage.size() - encoded.size());
                encoded = storage;
            }
            clip = previous.match(encoded);
            if (clip) return;
            auto result = std::make_shared<MonoClip>();
            result->sample_rate = Decode(encoded, result->pcm);
            if (!result->sample_rate) return;
            if (encoded.size() + result->footprint() <= ReplayBudget)
                result->encoded = storage.empty() ? member->prefix : std::move(storage);
            clip = std::move(result);
        } catch (const std::exception &) {
            clip.reset();
        }
    }
};

// One optional scan owns the retained bank only until the scan completes.
// A failed, canceled or replaced prefix never blocks a demand read.
template<class Source, std::size_t Count, std::size_t Extent>
class PrefixScan {
    static_assert(Count && Extent);
    using Open = std::function<Source(std::uint32_t)>;
    Open open_;
    struct Entry {
        std::atomic<bool> ready{};
        std::uint64_t size{};
        std::vector<std::uint8_t> bytes;
    };
    std::array<Entry, Count> entries_;
public:
    PrefixScan(std::uint64_t revision, Open open) : open_(std::move(open)), mount(revision) {}
    const std::uint64_t mount;
    std::atomic<bool> canceled{};

    void read() noexcept {
        auto open = std::exchange(open_, {});
        if (!open) return;
        for (std::uint32_t index = 0; index < Count && !canceled.load(); ++index) {
            try {
                auto source = open(index);
                if (!source.read || source.mount != mount || !source.size) continue;
                auto &entry = entries_[index];
                entry.size = source.size;
                entry.bytes.resize(std::min<std::uint64_t>(source.size, Extent));
                source.read(0, entry.bytes.data(), entry.bytes.size());
                entry.ready.store(true, std::memory_order_release);
            } catch (const std::exception &) {
                // Optional miss. A real request still owns its full read.
            }
        }
    }

    std::span<const std::uint8_t> find(std::size_t ordinal, const Source &source) const {
        if (ordinal >= Count || mount != source.mount) return {};
        const auto &entry = entries_[ordinal];
        if (!entry.ready.load(std::memory_order_acquire) || entry.size != source.size) return {};
        return entry.bytes;
    }
};

} // namespace ps2::audio::source_work

#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <iosfwd>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace host_window { int list_audio_outputs(std::ostream &out); }

namespace ps2sound {
// Device identities are exact SDL UTF-8, not display labels. Never trim, replace
// invalid bytes or pass a truncated identity to SDL (empty means default).
constexpr bool valid_output_request(std::string_view name) noexcept {
    if (name.empty()) return true;
    if (name.size() > 1024 || name.front() == ' ' || name.back() == ' ') return false;
    for (std::size_t i = 0; i < name.size();) {
        const auto first = static_cast<unsigned char>(name[i++]);
        if (first < 0x20 || first == 0x7f) return false;
        if (first < 0x80) continue;
        if (first < 0xc2 || first > 0xf4) return false;
        const std::size_t extra = first < 0xe0 ? 1 : first < 0xf0 ? 2 : 3;
        if (name.size() - i < extra) return false;
        const auto second = static_cast<unsigned char>(name[i]);
        // Exclude overlong sequences, surrogates and values above U+10FFFF.
        if ((first == 0xe0 && second < 0xa0) || (first == 0xed && second >= 0xa0) ||
            (first == 0xf0 && second < 0x90) || (first == 0xf4 && second >= 0x90)) return false;
        for (std::size_t n = 0; n < extra; ++n)
            if ((name[i++] & 0xc0) != 0x80) return false;
    }
    return true;
}

// Enumeration supplies validated names. Keep the explicit default first,
// and omit every occurrence of ambiguous identities, including the first.
inline std::vector<std::string> output_choices(std::vector<std::string> names) {
    std::sort(names.begin(),names.end());
    std::vector<std::string> result{std::string()};
    for(std::size_t first=0;first<names.size();) {
        auto end=first+1;
        while(end<names.size() && names[end]==names[first])++end;
        if(end==first+1 && !names[first].empty())result.push_back(std::move(names[first]));
        first=end;
    }
    return result;
}

// Window-owner cache, never touched by the audio callback. Polling retries
// failed enumeration after one second; hotplug/explicit selection refresh sooner.
class OutputChoiceCache {
public:
    void invalidate(){valid_=false;}
    template<class Enumerate> void refresh(std::uint64_t now,Enumerate enumerate,bool force=false) {
        if(!force&&valid_&&now>=updated_&&now-updated_<1000)return;
        std::vector<std::string> names;
        listed_=enumerate(names);
        if(!listed_)names.clear();
        choices_=output_choices(std::move(names));
        updated_=now;valid_=true;
    }
    const std::vector<std::string>& choices()const{return choices_;}
    bool listed()const{return listed_;}
private:
    std::vector<std::string> choices_{std::string()};
    std::uint64_t updated_{};
    bool valid_{},listed_{};
};

// Log completed window-owner spans at shutdown only,
// so the trace's file I/O cannot become part of the hotplug stall we measure.
class OutputOwnerTrace {
    using Clock = std::chrono::steady_clock;
public:
    struct Entry {
        const char* kind{};
        std::uint64_t frame{};
        std::uint32_t which{},before{},after{},event_ms{};
        bool capture{};
        Clock::time_point begin{},end{};
    };
    class Scope {
    public:
        Scope(OutputOwnerTrace* trace,Entry entry):trace_(trace),entry_(entry) {
            if(trace_)entry_.begin=Clock::now();
        }
        Scope(const Scope&)=delete;
        Scope& operator=(const Scope&)=delete;
        ~Scope() {
            if(!trace_)return;
            entry_.end=Clock::now();
            if(trace_->count_<trace_->entries_.size())trace_->entries_[trace_->count_++]=entry_;
            else ++trace_->dropped_;
        }
        void result(std::uint32_t value){entry_.after=value;}
    private:
        OutputOwnerTrace* trace_;
        Entry entry_;
    };
    void reset(bool enabled){enabled_=enabled;count_=0;dropped_=0;}
    bool enabled()const{return enabled_;}
    void dump(std::FILE* stream,bool named,unsigned requested_frames) const {
        if(!enabled_)return;
        const auto ns=[](Clock::time_point time){
            return static_cast<long long>(std::chrono::duration_cast<std::chrono::nanoseconds>(time.time_since_epoch()).count());
        };
        std::fprintf(stream,"[audio-owner] route=%s requested_frames=%u wasapi_internal_rebind=unobserved recorded=%zu dropped=%llu\n",
            named?"named":"default",requested_frames,count_,static_cast<unsigned long long>(dropped_));
        for(std::size_t i=0;i<count_;++i){
            const auto& e=entries_[i];
            std::fprintf(stream,"[audio-owner] kind=%s frame=%llu begin_ns=%lld end_ns=%lld which=%u capture=%u sdl_event_ms=%u before=%u after=%u\n",
                e.kind,static_cast<unsigned long long>(e.frame),ns(e.begin),ns(e.end),
                unsigned(e.which),unsigned(e.capture),unsigned(e.event_ms),unsigned(e.before),unsigned(e.after));
        }
    }
private:
    std::array<Entry,512> entries_{};
    std::size_t count_{};
    std::uint64_t dropped_{};
    bool enabled_{};
};

// Lifecycle is window-owner only; id() is also read by emulation pacing.
// Ops::open returns a PAUSED output; close must wait for its
// callback to finish. Never invoke this lifecycle from the audio callback.
class OutputDeviceRecovery {
public:
    std::uint32_t id() const { return id_.load(std::memory_order_acquire); }
    bool retry_due(std::uint64_t now)const{return enabled_&&!id()&&now>=retry_at_;}
    template<class Ops> bool start(std::uint64_t now,Ops& ops) {
        stop(ops);enabled_=true;retry_at_=now;return poll(now,ops);
    }
    template<class Ops> bool poll(std::uint64_t now,Ops& ops) {
        if(!retry_due(now))return false;
        earliest_retry_=later(now,250);retry_at_=later(now,2000);
        const auto opened=ops.open();if(!opened)return false;
        id_=opened;
        // Discard sound accumulated while output was absent before its first
        // callback. The producer and original game transport never restart.
        ops.flush();ops.resume(id_);return true;
    }
    template<class Ops> void removed(std::uint32_t which,bool capture,std::uint64_t now,Ops& ops) {
        if(capture||!id_||which!=id_)return;
        const auto old=id();id_=0;ops.close(old);ops.flush();
        // ADDED can shorten a failed-open backoff, not this drain before ID reuse.
        retry_at_=earliest_retry_=later(now,250);
    }
    void added(bool capture,std::uint64_t now) {
        if(capture||!enabled_||id_)return;
        retry_at_=std::min(retry_at_,std::max(now,earliest_retry_));
    }
    template<class Ops> void stop(Ops& ops) {
        enabled_=false;const auto old=id();id_=0;if(old)ops.close(old);
    }
private:
    static std::uint64_t later(std::uint64_t now,std::uint64_t ms) {
        return now>std::numeric_limits<std::uint64_t>::max()-ms?std::numeric_limits<std::uint64_t>::max():now+ms;
    }
    std::atomic<std::uint32_t> id_{};
    std::uint64_t retry_at_{},earliest_retry_{};
    bool enabled_{};
};
} // namespace ps2sound

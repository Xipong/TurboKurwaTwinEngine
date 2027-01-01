#include "ps2/audio_mix.hpp"
#include "ps2/audio_sequence.hpp"
#include "ps2/audio_source_work.hpp"
#include "ps2/native_stereo_stream.hpp"
#include "iop/native_sample_voice.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cstring>
#include <memory>
#include <span>
#include <stdexcept>
#include <vector>

namespace {
namespace work = ps2::audio::source_work;
namespace audio = ps2::audio::stream;

struct Encoded {
    std::shared_ptr<const std::vector<std::uint8_t>> bytes;
    std::uint64_t size{};
    std::shared_ptr<unsigned> reads;
    void read(std::uint64_t at, std::uint8_t *out, std::size_t n) const {
        if (at > size || n > size-at) throw std::runtime_error("short test source");
        ++*reads;
        std::copy_n(bytes->data()+at, n, out);
    }
};
using Prefix = work::WarmPrefix<Encoded, 128>;
struct Input {
    std::shared_ptr<Prefix> member;
    std::uint64_t size() const { return member->source.size; }
    std::span<const std::uint8_t> prefix() const { return member->prefix; }
    bool prime(std::span<std::uint8_t>, std::size_t &) const {
        return member->prefix_state.load(std::memory_order_acquire) == Prefix::Prefix::ready &&
               !member->prefix.empty();
    }
    bool await_prefix(const std::atomic<bool> &canceled) const { return member->wait_for_prefix(&canceled); }
    void read(std::uint64_t at, std::uint8_t *out, std::size_t n) const { member->source.read(at, out, n); }
    void cancel(std::atomic<bool> &canceled) const { member->cancel(canceled); }
};

void stream() {
    // Synthetic 100-frame, 48 kHz stereo ADX. No original audio is used.
    constexpr unsigned header = 40, frames = 100;
    std::vector<std::uint8_t> bytes(header + 4*36);
    const std::uint8_t fixed[]{0x80,0,0,header-4,3,18,4,2,0,0,0xbb,0x80,0,0,0,frames,1,0xf4,4,0};
    std::copy(std::begin(fixed),std::end(fixed),bytes.begin());
    std::memcpy(bytes.data()+header-6,"(c)CRI",6);
    for (unsigned i=header; i<bytes.size(); ++i) bytes[i] = static_cast<std::uint8_t>(i*31+17);
    for (unsigned i=header; i<bytes.size(); i+=18) bytes[i] &= 0x7f;
    audio::Decoder reference;
    assert(reference.open({bytes.size(), [&](auto at, auto) { return std::span<const std::uint8_t>(bytes).subspan(at); }}));
    std::array<std::int16_t, frames*2> expected{};
    assert(reference.render(expected) == frames);

    std::mutex mutex, catalog_mutex;
    std::condition_variable changed;
    auto member = std::make_shared<Prefix>(mutex, changed);
    const auto reads = std::make_shared<unsigned>();
    member->source = {std::make_shared<const std::vector<std::uint8_t>>(bytes),bytes.size(),reads};
    member->read();
    assert(*reads == 1 && member->prefix.size() == 128);
    const auto key = audio::TrackKey{17,300}; // adapter-selected, not an AT archive/member
    using Stream = audio::StereoStream<Input,32,128>;
    Stream producer(Input{member},audio::MusicSource::original,0,false,{},key,catalog_mutex);
    assert(*reads == 1 && producer.front().ready); // nonblocking initial publication
    std::vector<std::int16_t> pcm;
    bool last = false;
    while (!last) {
        producer.read();
        auto &chunk = producer.front();
        assert(chunk.ready && chunk.offset == 0 && chunk.frames <= 32);
        pcm.insert(pcm.end(),chunk.pcm.begin(),chunk.pcm.begin()+chunk.frames*2);
        last = chunk.last;
        chunk.ready.store(false,std::memory_order_release);
        producer.advance();
    }
    assert(std::equal(pcm.begin(),pcm.end(),expected.begin(),expected.end()));
    Stream restored(Input{member},audio::MusicSource::original,53,true,{},key,catalog_mutex);
    restored.read();
    assert(restored.await_restore());
    const auto &chunk = restored.front();
    assert(chunk.ready && chunk.frames == 32);
    assert(std::equal(chunk.pcm.begin(),chunk.pcm.begin()+64,expected.begin()+106));
    Stream canceled(Input{member},audio::MusicSource::original,53,true,{},key,catalog_mutex);
    canceled.cancel(); canceled.read();
    assert(!canceled.await_restore() && !canceled.front().ready);
}

struct Job {
    std::atomic<unsigned> *counter;
    void read() { ++*counter; counter->notify_all(); }
};
void lanes() {
    // One slot is replaceable before start, not an unbounded request queue.
    std::atomic<unsigned> stale{}, current{};
    work::ReplaceableLoader<Job,1> lane;
    lane.set(0,std::make_shared<Job>(Job{&stale}));
    auto request = std::make_shared<Job>(Job{&current});
    lane.set(0,request);
    lane.set(0,request);
    lane.start();
    current.wait(0);
    assert(current == 1 && stale == 0);
}

class Wire final : public ps2::state::Stream {
public:
    Wire() : Stream(true) {}
    explicit Wire(std::vector<std::uint8_t> data) : Stream(false), data(std::move(data)) {}
    void bytes(void *p, std::size_t n) override {
        if (saving()) {
            auto *b = static_cast<const std::uint8_t *>(p);
            data.insert(data.end(),b,b+n);
        } else {
            assert(at <= data.size() && n <= data.size()-at);
            std::memcpy(p,data.data()+at,n); at += n;
        }
    }
    std::vector<std::uint8_t> data;
    std::size_t at{};
};
void sequence() {
    using namespace ps2::audio::sequence;
    assert(wave_pitch(48000, 0, 0) == 4096 && wave_pitch(44100, 0, 0) == 3763);
    assert(wave_pitch(48000, 0, -1) == 4094 && wave_pitch(48000, 0, 128) == 4340);
    assert(wave_pitch(48000, -360, 0) == 0 && wave_pitch(48000, 24, 0) == 0x3fff);
    assert(bent_pitch(48000, 0, 0, 4096, 128, 256) == 3979);
    assert(bent_pitch(48000, 0, 0, 12288, 128, 256) == 4340);
    const auto reflected = position_voice(-120, 16, true);
    assert(reflected.offset == 56 && !reflected.negative_phase);
    const auto inverted = position_voice(1, -2, true);
    assert(inverted.offset == -63 && inverted.negative_phase);
    const auto clipped = output_gain(20000, 256, inverted);
    assert(clipped[0] == -32766 && clipped[1] == 0);
    const auto centered = output_gain(channel_level(8192, 64, 128), 128, Pan{});
    assert(centered[0] == 4096 && centered[1] == 4096);

    Modulation motion;
    motion.reset(10, Pan{56, false});
    motion.ramp_gain(8, 3, 3);
    motion.ramp_pan(9, 8, 4, Direction::increasing);
    assert(!motion.active(7) && !motion.advance(8) && motion.level() == 10);
    assert(motion.advance(9) && motion.gain_q16 == 10 * 65536 - 152917);
    assert(motion.pan_q12 == 120 * 4096);
    Wire save;
    motion.state(save);
    // Build the pre-extraction wire layout independently: level and pan,
    // then the two ordered (start, from, target, velocity, duration) records.
    Wire reference;
    std::int32_t gain = 502443, pan = 491520;
    std::uint64_t gain_start = 8, pan_start = 9;
    std::int32_t gain_from = 655360, gain_to = 3, gain_step = -152917;
    std::int32_t pan_to = 8, pan_step = 147456;
    std::uint32_t gain_ticks = 3, pan_ticks = 4;
    reference.fields(gain, pan, gain_start, gain_from, gain_to, gain_step, gain_ticks);
    reference.fields(pan_start, pan, pan_to, pan_step, pan_ticks);
    assert(save.data == reference.data);
    Wire load(reference.data);
    Modulation restored;
    restored.state(load);
    assert(restored.advance(11) && restored.level() == 3 && restored.pan_q12 == -63 * 4096);
    const auto wrapped = modulated_gain(128, 256, restored.pan_q12);
    assert(wrapped[0] == 256 && wrapped[1] == 260);
    assert(restored.advance(13) && restored.pan_q12 == 8 * 4096 && !restored.active(14));
    restored.ramp_pan(14, 8, 2, Direction::decreasing);
    assert(restored.advance(15) && restored.pan_q12 == -120 * 4096);
    // Replacing an in-flight gain ramp drops the previous fractional residue.
    motion.ramp_gain(9, 1, 2);
    assert(motion.advance(10) && motion.gain_q16 == 4 * 65536);

    QuantumClock<10> clock;
    clock.start(7);
    assert(clock.next(10) == 7 && clock.next(11) == 8);
    assert(clock.advance(6, 4, 6) == 0 && clock.advance(6, 4, 8) == 3);
    Wire time;
    clock.state(time);
    Wire resume(time.data);
    QuantumClock<10> copy;
    copy.state(resume);
    assert(copy.quantum == 8 && copy.next(2) == 8 && copy.next(3) == 9);
    assert(copy.advance(6, 1, 100) == 1 && copy.quantum == 9 && copy.unused_credit == 6);
}

void mono() {
    using namespace ps2::audio;
    assert(cri_gain(1) == 255 && cri_gain(-60) == 128 && cri_gain(-999) == 0);
    assert(cri_center_gain(0) == 180 && cri_center_gain(-60) == 90);
    constexpr std::array<std::int16_t, 3> samples{100, -101, 300};
    MonoCursor cursor;
    std::int32_t bus[8][2]{};
    assert(!cursor.configure(samples.size(), 0, 48000));
    assert(cursor.configure(samples.size(), 24000, 48000));
    assert(cursor.mix(bus, std::span(samples).first(2), 256) == 0 && cursor.frame == 0);
    assert(cursor.mix(std::span(bus).first(3), samples, 256) == 3);
    MonoCursor resumed;
    resumed.frame = cursor.frame; // only the frame is checkpointed
    assert(resumed.configure(samples.size(), 24000, 48000));
    assert(resumed.mix(std::span(bus).subspan(3), samples, 256) == 4 && resumed.finished());
    constexpr int expected[]{0, 50, 100, -1, -101, 99, 300, 0};
    for (unsigned i = 0; i < 8; ++i) assert(bus[i][0] == expected[i] && bus[i][1] == expected[i]);
    assert(!resumed.configure(samples.size(), 24000, 48000));
    std::int32_t fractional[5][2]{};
    cursor = {};
    assert(cursor.configure(samples.size(), 44100, 48000));
    assert(cursor.mix(fractional, samples, 256) == 4 && cursor.finished());
    assert(fractional[1][0] == 91 && fractional[2][1] == -69 && fractional[3][0] == 202);
}

void voice() {
    namespace sample = ps2::audio::sample_voice;
    // Unaligned immutable wave view. Block 0 marks repeat start, block 1
    // loops; the predictor and phase must survive a mid-block checkpoint.
    std::array<std::uint8_t,33> bytes{};
    for (std::size_t i=1;i<bytes.size();++i) bytes[i] = static_cast<std::uint8_t>(17+i*11);
    bytes[1]=0x14; bytes[2]=4;
    bytes[17]=0x24; bytes[18]=3;
    sample::WaveBlocks wave{std::span(bytes).subspan(1)};
    assert(wave.size()==2 && wave[0][0]==0x0414);
    sample::Voice original, restored;
    const sample::VoiceParameters p{3763,33023,24527,12700,-12700,0x0f};
    original.start(wave,p);
    std::int32_t dry[187][2]{},wet[187][2]{},dry_restored[144][2]{},wet_restored[144][2]{};
    original.mix(wave,dry,wet,43);
    Wire save; original.state(save);
    Wire load(save.data); restored.state(load);
    assert(load.at==save.data.size() && restored.matches(wave));
    original.update(1881,14650,200);
    restored.update(1881,14650,200);
    original.mix(wave,dry+43,wet+43,144);
    restored.mix(wave,dry_restored,wet_restored,144);
    assert(std::memcmp(dry+43,dry_restored,sizeof dry_restored)==0);
    assert(std::memcmp(wet+43,wet_restored,sizeof wet_restored)==0);
    assert(std::any_of(std::begin(dry),std::end(dry),[](const auto &frame) { return frame[0] || frame[1]; }));
    Wire first, second; original.state(first); restored.state(second);
    assert(first.data==second.data);
}
}
int main() { stream(); lanes(); voice(); sequence(); mono(); }

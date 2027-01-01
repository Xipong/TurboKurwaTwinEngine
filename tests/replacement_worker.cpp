#include "../runtime/src/render/gpu/replacement_worker.hpp"

#include <chrono>
#include <atomic>
#include <latch>
#include <vector>
#include <array>
#include <numeric>
#include <cstdio>
#include <cstdlib>
#include <future>
#include <memory>

namespace {
constexpr std::size_t MiB = 1u << 20;
struct Gate {
    std::promise<void> entered, resume;
};
struct Source {
    std::size_t bytes;
    Gate *gate = nullptr;
};
struct Intake {
    std::unique_ptr<int> image;
    std::size_t bytes{};

    static Intake read(const Source &source, const auto &admit) {
        if (source.gate) {
            source.gate->entered.set_value();
            source.gate->resume.get_future().wait();
        }
        // Account like the real decoder, without allocating megabytes of pixels.
        if (!admit(source.bytes)) return {nullptr, source.bytes};
        return {std::make_unique<int>(42), source.bytes};
    }
};
}

// Even on a large host a reader with shared mutable state can request isolation.
void isolated_reader() {
    Gate first, second;
    const Source sources[]={{1,&first},{1,&second}};
    ps2::renderer::gpu::replacement::Worker<Source, Intake> worker(MiB,1);
    if (!worker.enqueue(sources[0])) std::abort();
    first.entered.get_future().wait();
    if (!worker.enqueue(sources[1])) std::abort();
    auto next=second.entered.get_future();
    if (next.wait_for(std::chrono::milliseconds(200)) != std::future_status::timeout) {
        std::fputs("Isolated reader entered a second source before the first returned\n",stderr);
        std::abort();
    }
    first.resume.set_value();
    next.wait();
    second.resume.set_value();
}

void default_reader() {
    using ps2::renderer::gpu::replacement::reader_count;
    static_assert(reader_count(0)==1 && reader_count(11)==1 && reader_count(12)==2 &&
                  reader_count(15)==2 && reader_count(16)==3 && reader_count(256)==3);
    const unsigned expected=reader_count(std::thread::hardware_concurrency());
    std::array<Gate,4> gates;
    const Source sources[]={{1,&gates[0]},{1,&gates[1]},{1,&gates[2]},{1,&gates[3]}};
    ps2::renderer::gpu::replacement::Worker<Source, Intake> worker(MiB);
    for (const auto &source:sources) if (!worker.enqueue(source)) std::abort();
    for (unsigned i=0;i<expected;++i) {
        if (gates[i].entered.get_future().wait_for(std::chrono::seconds(2)) != std::future_status::ready) {
            std::fprintf(stderr,"Default intake started only %u of %u readers\n",i,expected);
            std::abort();
        }
    }
    if (gates[expected].entered.get_future().wait_for(std::chrono::milliseconds(100)) != std::future_status::timeout)
        std::abort();
    for (auto &gate:gates) gate.resume.set_value();
}

void serial_order() {
    Gate gate;
    constexpr auto limit = 6 * MiB;
    const Source sources[] = {
        {limit + 1}, {5 * MiB}, {limit + 1},
        {2 * MiB}, {3 * MiB}, {MiB}, {1}, {1, &gate}
    };
    ps2::renderer::gpu::replacement::Worker<Source, Intake> worker(limit,1);
    for (const auto &source : sources)
        if (!worker.enqueue(source)) std::abort();

    // The single reader has committed the entire prefix and is still busy
    // on the final source. No scheduling assumptions about readiness.
    if (gate.entered.get_future().wait_for(std::chrono::seconds(5)) != std::future_status::ready)
        std::abort();
    std::size_t next = 0;
    const auto publish = [&](const Source &source, Intake &&intake) {
        if (&source != &sources[next++] || intake.bytes != source.bytes ||
            bool(intake.image) != (source.bytes <= limit)) std::abort();
        auto retained = std::move(intake.image);
        if (retained && *retained != 42) std::abort();
    };
    // Refusals charge zero even before/after an oversized first image.
    if (!worker.drain_ready(publish) || next != 3) std::abort();
    // No skipping the 3 MiB head to fit its smaller successor.
    if (!worker.drain_ready(publish) || next != 4) std::abort();
    if (!worker.drain_ready(publish) || next != 6) std::abort(); // exactly 4 MiB
    if (!worker.drain_ready(publish) || next != 7) std::abort();
    if (worker.drain_ready(publish) || next != 7) std::abort();
    gate.resume.set_value();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!worker.drain_ready(publish)) {
        if (std::chrono::steady_clock::now() >= deadline) std::abort();
        std::this_thread::yield();
    }
    if (next != 8 || worker.drain_ready(publish)) std::abort();
    std::puts("Replacement FIFO publication PASS");
}


namespace {
struct ParallelGate {
    std::latch header{1}, release_header{1}, admitted{1}, release_body{1}, finished{1};
};
struct ParallelSource {
    unsigned id;
    std::size_t bytes;
    ParallelGate *gate=nullptr;
    bool bad_header=false, bad_body=false;
};
struct ParallelIntake {
    std::unique_ptr<unsigned> image;
    std::size_t bytes{};
    static ParallelIntake read(const ParallelSource &s,const auto &admit) {
        if (s.gate) {s.gate->header.count_down();s.gate->release_header.wait();}
        if (s.bad_header) {
            if(s.gate)s.gate->finished.count_down();
            return {nullptr,0};
        }
        const bool ok=admit(s.bytes);
        if (s.gate) {s.gate->admitted.count_down();s.gate->release_body.wait();s.gate->finished.count_down();}
        return {ok && !s.bad_body ? std::make_unique<unsigned>(s.id) : nullptr,s.bytes};
    }
};
using ParallelWorker=ps2::renderer::gpu::replacement::Worker<ParallelSource,ParallelIntake>;

// Three headers may prepare in advance. Even if the two tail headers finish
// first, their allocations cannot consume the front's staging credit. Once
// admitted, later bodies can complete while the front is still reading. Draw
// publication remains an ordered prefix; no result can escape its boundary.
void parallel_frontier() {
    ParallelGate a,b,c;
    const ParallelSource sources[]={{0,12*MiB,&a},{1,4*MiB,&b},{2,4*MiB,&c}};
    ParallelWorker worker(32*MiB,3);
    for(auto &s:sources)if(!worker.enqueue(s))std::abort();
    a.header.wait();b.header.wait();c.header.wait();
    b.release_header.count_down();c.release_header.count_down();
    // Neither tail may reserve before source zero; otherwise a 12MiB front
    // can never progress because its own publication owns the ordered prefix.
    if(b.admitted.try_wait() || c.admitted.try_wait())std::abort();
    a.release_header.count_down();a.admitted.wait();b.admitted.wait();
    if(c.admitted.try_wait())std::abort();
    b.release_body.count_down();b.finished.wait();
    unsigned next=0;
    const auto publish=[&](const ParallelSource &s, ParallelIntake &&i) {
        if(s.id!=next++ || i.bytes!=s.bytes || !i.image || *i.image!=s.id)std::abort();
    };
    if(worker.drain_ready(publish) || next!=0)std::abort();
    a.release_body.count_down();a.finished.wait();
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    while(next==0) {
        worker.drain_ready(publish);
        if(std::chrono::steady_clock::now()>=deadline)std::abort();
        std::this_thread::yield();
    }
    if(next!=1)std::abort(); // oversized first image consumes its interval alone
    c.admitted.wait();c.release_body.count_down();c.finished.wait();
    while(next<3) {
        worker.drain_ready(publish);
        if(std::chrono::steady_clock::now()>=deadline)std::abort();
        std::this_thread::yield();
    }
}
void failures_and_oversize() {
    // A header failure does not call admit. A rejected body still releases
    // the full reservation, otherwise a later oversized request deadlocks.
    std::array<ParallelSource,9> sources{{
        {0,0,nullptr,true}, {1,33*MiB}, {2,16*MiB,nullptr,false,true},
        {3,20*MiB}, {4,4*MiB}, {5,0,nullptr,true}, {6,1}, {7,8*MiB}, {8,4*MiB}}};
    ParallelWorker worker(32*MiB,3);
    for(auto &s:sources)if(!worker.enqueue(s))std::abort();
    unsigned next=0;
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    while(next<sources.size()) {
        worker.drain_ready([&](const ParallelSource &s,ParallelIntake &&i) {
            if(s.id!=next++ || i.bytes!=(s.bad_header ? 0:s.bytes) ||
               bool(i.image)!=(!s.bad_header && !s.bad_body && s.bytes<=32*MiB) ||
               (i.image && *i.image!=s.id))std::abort();
        });
        if(std::chrono::steady_clock::now()>=deadline)std::abort();
        std::this_thread::yield();
    }
}
void stop_with_blocked_credit() {
    // No render publication follows shutdown. Waiting lanes must abandon
    // staging reservations and join; no orphan work holds source identity.
    ParallelGate a,b;
    const ParallelSource sources[]={{0,24*MiB,&a},{1,4*MiB,&b}};
    auto worker=std::make_unique<ParallelWorker>(32*MiB,3);
    for(auto &s:sources)if(!worker->enqueue(s))std::abort();
    a.header.wait();b.header.wait();
    a.release_header.count_down();a.admitted.wait();b.release_header.count_down();
    b.release_body.count_down();a.release_body.count_down();
    // The second body cannot take credit before the first is retired;
    // destroying the owner must wake it even though no publish is possible.
    worker.reset();
}
void bounded_fifo_stress() {
    // Many turns reuse deque endpoints while other lanes may hold pointers.
    constexpr unsigned count=3000;
    std::vector<ParallelSource> sources;
    sources.reserve(count);
    for(unsigned i=0;i<count;++i)sources.push_back({i,(i%7+1)*65536,nullptr,i%19==0,i%31==0});
    for(unsigned lanes=1;lanes<=3;++lanes) {
        ParallelWorker worker(8*MiB,lanes);
        unsigned posted=0,next=0;
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
        while(next<count) {
            while(posted<count && worker.enqueue(sources[posted]))++posted;
            worker.drain_ready([&](const ParallelSource &s,ParallelIntake &&i) {
                if(&s!=&sources[next++] || bool(i.image)!=(!s.bad_header && !s.bad_body) ||
                   (i.image && *i.image!=s.id))std::abort();
            });
            if(std::chrono::steady_clock::now()>=deadline)std::abort();
            std::this_thread::yield();
        }
    }
}
}
int main() {
    default_reader();
    isolated_reader();
    serial_order();
    parallel_frontier();
    failures_and_oversize();
    stop_with_blocked_credit();
    bounded_fifo_stress();
    std::puts("Replacement ordered parallel work PASS");
}

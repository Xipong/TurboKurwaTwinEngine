#include "replay_queue.hpp"
#include <latch>
#include <vector>
#include <thread>
#include <limits>

using namespace ps2::quick;

struct Sample {
    std::size_t extra{};
    std::size_t retained_bytes() const { return extra; }
};

struct Writer {
    std::string &events;
    explicit Writer(std::string &log) : events(log) {}

    void write(std::FILE *,const std::optional<Sample> &sample,const std::string &text,
               std::optional<ReplayDrain> flush) {
        if(text=="error") {
            errno=ENOSPC;
            replay_io_error("write");
        }
        events+=sample ? "frame:" : "boundary:";
        events+=text;
        if(flush)events+=*flush==ReplayDrain::available ? '+' : '!';
    }
};

// Block the actual storage consumer, publish a full burst, then close before
// it can detach the rest. The single wake of the nonempty batch must not lose
// a job, reorder a close, or leave the empty consumer asleep.
static bool ordered_burst() {
    struct Job { Job *next{}; unsigned n{}; };
    ps2::OrderedJobInbox<Job> inbox;
    std::latch entering(1), resume(1);
    std::vector<unsigned> received;
    std::thread consumer([&] {
        inbox.consume([&](Job &job) {
            if(job.n==0) {entering.count_down();resume.wait();}
            received.push_back(job.n);
        });
    });
    inbox.post(std::make_unique<Job>(Job{nullptr,0}));
    entering.wait();
    for(unsigned i=1;i<20000;++i)inbox.post(std::make_unique<Job>(Job{nullptr,i}));
    inbox.close();resume.count_down();consumer.join();
    if(received.size()!=20000)return false;
    for(unsigned i=0;i<received.size();++i)if(received[i]!=i)return false;
    return true;
}
int main() {
    if(!ordered_burst())return 9;
    std::string events;
    ReplayQueue<Sample,Writer> sink(std::tmpfile(),events);
    try {
        if(sink.post({128u<<20},"over budget",false))return 1;
        return 2;
    } catch(const std::system_error &error) {
        if(error.code()!=std::errc::no_buffer_space || sink.pending_bytes())return 3;
    }
    if(!sink.post({},"a",false) || !sink.post({},"b",true) || !sink.flush("end"))return 4;
    if(events!="frame:aframe:b+boundary:end!" || sink.pending_bytes())return 5;
    sink.close();
    if(sink.failed() || sink.post({},"late",false) || sink.flush())return 6;

    ReplayQueue<Sample,Writer> broken(std::tmpfile(),events);
    if(broken.flush("error"))return 7;
    broken.close();
    const auto failure=broken.failure();
    if(!failure || failure->code!=std::errc::no_space_on_device || broken.pending_bytes())return 8;
    return 0;
}

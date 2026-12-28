#include "replay_queue.hpp"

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

int main() {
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

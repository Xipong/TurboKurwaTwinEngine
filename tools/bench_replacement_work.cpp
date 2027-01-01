// Standalone host work A/B: generated DDS (no retail assets), exact file read,
// XXH3, and optional SHA256 as used by authored texture style verification.
// This measures completion of the background intake queue, not game FPS.
#include "replacement_worker.hpp"
#include "ordered_job_inbox.hpp"
#include "at1_dds_file.hpp"
#include "at1_hd_xxhash.h"
#include "at1_sha256.hpp"
#ifdef TKTE_OLD_REPLACEMENT_HEADER
#include TKTE_OLD_REPLACEMENT_HEADER
#endif
#ifdef TKTE_OLD_INBOX_HEADER
#include TKTE_OLD_INBOX_HEADER
#endif
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <latch>
#include <memory>
#include <random>
#include <vector>
using Clock=std::chrono::steady_clock;
using Hash=at1::identity::Hash;
namespace {
struct Scratch {
    std::filesystem::path path;
    Scratch() {
        std::random_device random;
        for(unsigned i=0;i<32;++i) {
            path=std::filesystem::temp_directory_path()/("tkte-work-"+std::to_string(random())+"-"+std::to_string(random()));
            if(std::filesystem::create_directory(path))return;
        }
        throw std::runtime_error("cannot create benchmark scratch directory");
    }
    ~Scratch() {std::error_code error;std::filesystem::remove_all(path,error);}
};
struct Source {
    std::filesystem::path path;
    unsigned id;
    bool style;
    Hash sha;
    std::uint64_t digest;
};
struct Intake {
    std::shared_ptr<std::uint32_t[]> image;
    std::size_t bytes{};
    Hash sha{};
    std::uint64_t digest{};
    static Intake read(const Source &s,const auto &admit) {
        Intake x;
        std::uint64_t delivered=0;
        at1::dds::File in(s.path,delivered);
        x.bytes=in.layout().bytes;
        if(!admit(x.bytes))return x;
        x.image=std::make_shared_for_overwrite<std::uint32_t[]>(x.bytes/4);
        in.read_base({x.image.get(),x.bytes/4});
        x.digest=XXH3_64bits(x.image.get(),x.bytes);
        if(s.style)x.sha=at1::identity::sha256({reinterpret_cast<const std::uint8_t*>(x.image.get()),x.bytes});
        return x;
    }
};
void header(std::vector<std::uint32_t> &v,unsigned width,unsigned height) {
    v[0]=0x20534444;v[1]=124;v[2]=6|8;v[3]=height;v[4]=width;v[5]=width*4;
    v[19]=32;v[20]=0x41;v[22]=32;v[23]=0xff;v[24]=0xff00;v[25]=0xff0000;v[26]=0xff000000;
}
std::vector<Source> fixture(const Scratch &dir,bool style) {
    std::vector<Source> sources;
    constexpr unsigned width=512,height=512;
    for(unsigned i=0;i<24;++i) {
        std::vector<std::uint32_t> data(32+width*height);
        header(data,width,height);
        for(unsigned j=32;j<data.size();++j)data[j]=j*0x9e3779b9u+i;
        auto path=dir.path/(std::to_string(i)+".dds");
        std::ofstream file(path,std::ios::binary);
        file.write(reinterpret_cast<const char*>(data.data()),data.size()*4);
        if(!file)throw std::runtime_error("benchmark DDS write failed");
        const auto *pixels=reinterpret_cast<const std::uint8_t*>(data.data()+32);
        const auto bytes=(data.size()-32)*4;
        sources.push_back({path,i,style,at1::identity::sha256({pixels,bytes}),XXH3_64bits(pixels,bytes)});
    }
    return sources;
}
template<class Worker> double run(Worker &worker,const std::vector<Source> &sources) {
    unsigned posted=0,next=0;
    const auto begin=Clock::now();
    while(next<sources.size()) {
        while(posted<sources.size()&&worker.enqueue(sources[posted]))++posted;
        worker.drain_ready([&](const Source &s,Intake &&v) {
            if(s.id!=next++||!v.image||v.bytes!=512u*512u*4u||v.digest!=s.digest||
               (s.style&&v.sha!=s.sha))std::abort();
        });
        if(Clock::now()-begin>std::chrono::seconds(30))std::abort();
        if(next<sources.size())std::this_thread::sleep_for(std::chrono::microseconds(20));
    }
    return std::chrono::duration<double,std::milli>(Clock::now()-begin).count();
}
struct Job {Job *next{};unsigned n{};};
template<class Inbox> double burst() {
    Inbox inbox;
    std::latch entered(1),resume(1);
    unsigned next=0;
    std::thread consumer([&] {
        inbox.consume([&](Job &job) {
            if(job.n!=next++)std::abort();
            if(job.n==0){entered.count_down();resume.wait();}
        });
    });
    inbox.post(std::make_unique<Job>(Job{nullptr,0}));entered.wait();
    const auto begin=Clock::now();
    for(unsigned i=1;i<=200000;++i)inbox.post(std::make_unique<Job>(Job{nullptr,i}));
    const auto elapsed=std::chrono::duration<double,std::milli>(Clock::now()-begin).count();
    inbox.close();resume.count_down();consumer.join();
    if(next!=200001)std::abort();
    return elapsed;
}
}
int main() {
    Scratch dir;
    using Worker=ps2::renderer::gpu::replacement::Worker<Source,Intake>;
#ifdef TKTE_OLD_REPLACEMENT_HEADER
    using Old=ps2::renderer::gpu::oldreplacement::Worker<Source,Intake>;
    constexpr unsigned modes=4;
#else
    constexpr unsigned modes=3;
#endif
    std::puts("DDS queue: profile round [baseline_ms] 1_lane_ms 2_lanes_ms 3_lanes_ms");
    for(bool style:{false,true}) {
        const auto sources=fixture(dir,style);
        for(unsigned r=0;r<12;++r) {
            double values[modes]{};
            for(unsigned j=0;j<modes;++j) {
                const auto mode=(r+j)%modes;
#ifdef TKTE_OLD_REPLACEMENT_HEADER
                if(mode==0){Old w(64u<<20);values[0]=run(w,sources);continue;}
                const auto lanes=mode;
#else
                const auto lanes=mode+1;
#endif
                Worker w(64u<<20,lanes);values[mode]=run(w,sources);
            }
            std::printf("%s %u",style?"style_sha":"dds_xxh",r);
            for(double value:values)std::printf(" %.3f",value);
            std::puts("");std::fflush(stdout);
        }
    }
#ifdef TKTE_OLD_INBOX_HEADER
    std::puts("inbox round baseline_ms candidate_ms");
    for(unsigned i=0;i<15;++i) {
        double a,b;
        if(i%2){b=burst<ps2::OrderedJobInbox<Job>>();a=burst<oldps2::OrderedJobInbox<Job>>();}
        else{a=burst<oldps2::OrderedJobInbox<Job>>();b=burst<ps2::OrderedJobInbox<Job>>();}
        std::printf("inbox %u %.4f %.4f\n",i,a,b);
    }
#endif
}

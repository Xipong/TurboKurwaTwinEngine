#include "replacement_residency.hpp"
#include "replacement_intake.hpp"
#include "replacement_worker.hpp"
#include <array>
#include <cassert>
#include <chrono>
#include <fstream>

namespace {
using namespace ps2::renderer::gpu::replacement;
struct Source {
    std::filesystem::path path;
    int tag{};
    std::shared_ptr<at1::asset_input::File> bank{};
    std::uint32_t offset{},bytes{},bank_bytes{};
};
// A 4x4 BC1 block costs eight packed bytes, or 64 decoded bytes.
void save(const Source &source,unsigned color,unsigned width=4) {
    std::vector<std::uint32_t> words(32+width/2);
    words[0]=0x20534444; words[1]=124; words[2]=6; words[3]=4; words[4]=width;
    words[19]=32; words[20]=4; words[21]=0x31545844;
    for (unsigned i=32;i<words.size();i+=2) words[i]=color;
    std::ofstream out(source.path,std::ios::binary);
    out.write(reinterpret_cast<const char *>(words.data()),words.size()*4);
    assert(out);
}
struct Image : at1::image::Data { int tag{}; };
void describe(Image &image,const Source &source) {
    image.tag=source.tag;
    if (source.tag==-2) throw std::bad_alloc{};
    if (source.tag<0) throw std::runtime_error("invalid metadata");
}
using Packed=ResidentBudget<Source,Image,PackedIntake<Image,Source,describe>,at1::image::BlockPayload>;
using Decoded=ResidentBudget<Source,at1::image::Rgba,RgbaIntake>;
constexpr ResidencyPolicy packed{Pinned::skip,Arrivals::completed_frame,PressureRetry::when_reclaimable};
constexpr ResidencyPolicy decoded{Pinned::barrier,Arrivals::next_frame,PressureRetry::next_publication};

void aliases(const Source &a,const Source &b,const Source &c,const Source &large) {
    Packed pool(16,packed);
    Source alias{a.path,9};
    const auto get=[&](const Source &s) { return pool.lookup(s,false); };
    auto pin=get(a);
    auto second=get(b);
    auto same=get(alias); // no space for a second base: compare in place
    assert(pin && same && second && pin!=same && same->tag==9 && pin->tag==1);
    assert(pin->blocks.data()==same->blocks.data() && pool.stats.cachebytes==16);
    pin.reset();
    assert(!get(c));
    const auto reads=pool.stats.dds_read_bytes;
    assert(!get(c) && pool.stats.dds_read_bytes==reads && pool.stats.evict==0);
    second.reset();
    assert(!get(large) && pool.stats.evict==0); // smaller unpinned prefix survives
    assert(get(a) && get(b));
    assert(get(c) && pool.stats.evict==1); // skip the entire pinned oldest group
    assert(get(a)->blocks.data()==same->blocks.data());
    same.reset();
    assert(get(large) && pool.stats.evict==4 && pool.stats.cachebytes==16);
    pool.clear();
    assert(!pool.stats.cachebytes && pool.empty());

    Packed one(8,packed);
    Source other{b.path,10};
    pin=one.lookup(a,false);
    assert(!one.lookup(other,false));
    pin.reset();
    auto resident=one.lookup(b,false);
    auto retry=one.lookup(other,false); // changed byte group despite no free space
    assert(resident && retry && retry->blocks.data()==resident->blocks.data());
    bool refused=false;
    assert(!one.lookup(large,false,&refused) && refused);
    assert(!one.lookup(large,false) && one.stats.over_budget==1);
    one.clear();
    assert(resident->blocks[0]==0x7e0 && retry->tag==10); // leases outlive the directory
}

void startup(const Source &a,const Source &b,const Source &c) {
    Packed pool(8,packed);
    Source alias{a.path,7};
    const std::array first{&a,&b};
    assert(pool.prepare(first,8,0,false,[]{})==&b);
    assert(pool.empty() && pool.stats.load==0 && !pool.stats.cachebytes);
    unsigned checks=0;
    try {
        pool.prepare(first,16,0,true,[&] { if (++checks==2) throw std::runtime_error("changed"); });
        assert(false);
    } catch (const std::runtime_error &) {}
    assert(checks==2 && pool.empty() && pool.stats.load==0);
    const std::array<const Source *,3> all{&a,&b,&alias};
    assert(!pool.prepare(all,16,0,false,[]{}));
    assert(pool.stats.load==3 && pool.stats.cachebytes==16);
    assert(pool.lookup(c,false) && pool.stats.cachebytes==24 && !pool.stats.evict);
    pool.clear();
    assert(!pool.prepare(all,16,8,false,[]{}));
    assert(!pool.lookup(c,false) && pool.stats.cachebytes==16 && !pool.stats.evict);
}

void failures(const Source &a) {
    Source missing{"budget-retry.dds"},invalid{a.path,-1},allocation{a.path,-2};
    assert(!std::filesystem::exists(missing.path));
    Packed pool(8,packed);
    bool refused=false;
    assert(!pool.lookup(missing,false,&refused) && refused);
    pool.publish_ready(0);
    assert(!pool.lookup(missing,false) && pool.stats.io_errors==1);
    pool.publish_ready();
    assert(!pool.lookup(missing,false) && pool.stats.io_errors==2);
    save(missing,1);
    pool.publish_ready();
    assert(!pool.lookup(missing,false));
    pool.publish_ready();
    assert(pool.lookup(missing,false));
    std::filesystem::remove(missing.path);
    assert(!pool.lookup(invalid,false) && !pool.lookup(invalid,false));
    assert(pool.stats.bad_dds==1 && !pool.stats.evict && pool.lookup(missing,false));
    assert(!pool.lookup(allocation,false) && !pool.lookup(allocation,false));
    assert(pool.stats.cache_pressure==2 && !pool.stats.evict && pool.lookup(missing,false));
    assert(pool.lookup(a,false) && pool.stats.evict==1);
}

template<class Pool,class Done>
void publish(Pool &pool,Done done) {
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    while (!done()) {
        assert(std::chrono::steady_clock::now()<deadline);
        pool.publish_ready();
        std::this_thread::yield();
    }
}
void background(const Source &a,const Source &b,const Source &c,const Source &large) {
    Decoded pool(192,decoded);
    pool.start_reader();
    for (int i=0;i<32;++i) assert(!pool.lookup(a,true));
    pool.publish_ready(0);
    assert(!pool.lookup(a,true) && !pool.stats.streamed);
    publish(pool,[&] {return pool.stats.streamed==1;});
    auto pin=pool.lookup(a,true);
    assert(pin && !pool.lookup(b,true));
    publish(pool,[&] {return pool.stats.streamed==2;});
    std::weak_ptr<const at1::image::Rgba> second=pool.lookup(b,true);
    pool.publish_ready();
    assert(!pool.lookup(large,true) && !pool.lookup(c,true));
    publish(pool,[&] {return pool.stats.streamed==3;});
    assert(!second.expired() && pool.stats.cache_pressure==1 && pool.stats.cachebytes==192);
    pin.reset();
    auto witness=pool.lookup(c,true);
    assert(witness && !pool.lookup(large,true));
    publish(pool,[&] {pool.lookup(large,true); return pool.stats.streamed==4;});
    assert(second.expired() && pool.stats.evict==2 && pool.lookup(c,true)==witness);
    assert(pool.lookup(large,true)->width==8 && pool.stats.cachebytes==192);

    Source bad{a.path,-1};
    Packed ready(8,packed);
    ready.start_reader();
    bool refused=true;
    assert(!ready.lookup(a,true,&refused) && !refused);
    publish(ready,[&] {return ready.stats.streamed==1;});
    assert(ready.lookup(a,true) && !ready.lookup(b,true));
    publish(ready,[&] {return ready.stats.cache_pressure!=0;});
    const auto reads=ready.stats.dds_read_bytes;
    for (int i=0;i<10;++i) {
        assert(!ready.lookup(b,true,&refused) && !refused && ready.lookup(a,true));
        ready.publish_ready();
    }
    ready.publish_ready(std::uint64_t{1}<<32);
    assert(ready.stats.dds_read_bytes==reads && !ready.stats.evict);
    publish(ready,[&] {return bool(ready.lookup(b,true));});
    assert(ready.stats.evict==1);
    assert(!ready.lookup(bad,true,&refused) && !refused);
    publish(ready,[&] {return ready.stats.bad_dds==1;});
    assert(!ready.lookup(bad,true,&refused) && refused);
    assert(ready.lookup(b,true) && !ready.lookup(c,true));
    ready.clear(); // join before the directory goes away, including pending jobs
    assert(ready.empty() && ready.lookup(a,false)->tag==1);
}
} // namespace

int main() {
    const Source a{"budget-a.dds",1},b{"budget-b.dds",2},c{"budget-c.dds",3},large{"budget-large.dds",4};
    for (auto *s:{&a,&b,&c,&large}) assert(!std::filesystem::exists(s->path));
    save(a,0xf800); save(b,0x7e0); save(c,0x1f); save(large,0xffff,8);
    LeaseMemo<unsigned,unsigned,int,std::hash<unsigned>,8> memo;
    const int address=3;
    std::shared_ptr<const int> first(&address,[](auto *){}),second(&address,[](auto *){});
    memo.get(1,first)=7;
    assert(first.use_count()==1 && *memo.find(1,first)==7 && !memo.find(1,second));
    first.reset();
    assert(!memo.get(1,second));
    aliases(a,b,c,large);
    startup(a,b,c);
    failures(a);
    background(a,b,c,large);
    for (auto *s:{&a,&b,&c,&large}) std::filesystem::remove(s->path);
}

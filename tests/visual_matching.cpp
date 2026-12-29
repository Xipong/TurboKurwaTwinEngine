#include "ps2/visual_matching.hpp"
#include "ps2/visual_order.hpp"
#include "native_parameter_cache.hpp"
#include <array>
#include <cstdlib>
#include <numeric>
#include <stdexcept>

using namespace ps2::visual_state;
static void check(bool passed) {if(!passed)std::abort();}

static void index_cases() {
    auto hint=[](unsigned){return 42u;};
    unsigned calls=0;
    const auto full=[&](unsigned i){++calls;return i%128;};
    for(unsigned count:{0u,2u,8u}) {
        CandidateIndex small(count,hint);
        check(small.candidates(42,[]{return 0;},full).size()==count && calls==0);
    }
    CandidateIndex index(512,hint);
    for(unsigned key=0;key<128;++key) {
        const auto group=index.candidates(42,[&]{return key;},full);
        check(group.size()==4 && calls==512);
        for(auto row:group)check(row.index%128==key);
    }
    check(index.candidates(42,[]{return 129;},full).empty());

    MutualMatches matches(3,3,.35f);
    matches.offer(0,0,.2f);matches.offer(0,1,.3f);matches.offer(1,0,.1f);
    matches.offer(2,2,.35f);
    check(matches.match(0)==~0u && matches.match(1)==0 && matches.match(2)==~0u);
    matches.offer(2,0,.1f);
    check(matches.match(1)==~0u && matches.match(2)==~0u);

    std::array<ps2::scene_source::Vector,7> left{},right{};
    for(unsigned i=0;i<left.size();++i) {
        left[i]={float(i),1,0,float(i)};
        right[i]={float(i)+1,3,7,-float(i)};
    }
    float expected=0;
    for(unsigned i=1;i<left.size();++i)expected+=(3.f+2.f*i)/i;
    check(mean_clip_distance(left,right)==expected/left.size());
    check(std::isinf(mean_clip_distance(left,{})));
}

static void invalid_positions() {
    using Vector=ps2::scene_source::Vector;
    constexpr float inf=std::numeric_limits<float>::infinity();
    constexpr float nan=std::numeric_limits<float>::quiet_NaN();
    // The same bad point must reject a match in every SIMD lane, the
    // scalar suffix and a one-point comparison, in either frame order.
    for(float w:{0.f,1.f})for(float invalid:{nan,inf,-inf}) {
        std::array<Vector,5> left{},right{};
        left.fill({1,2,0,w});
        right.fill({1,2,0,-w});
        for(unsigned point=0;point<left.size();++point)for(unsigned axis:{0u,1u,3u}) {
            const auto prior=left[point][axis];
            left[point][axis]=invalid;
            check(mean_clip_distance(left,right)==inf && mean_clip_distance(right,left)==inf);
            if(point<4)check(mean_clip_distance(std::span(left).first(4),std::span(right).first(4))==inf);
            const auto a=std::span(left).subspan(point,1),b=std::span(right).subspan(point,1);
            check(mean_clip_distance(a,b)==inf && mean_clip_distance(b,a)==inf);
            left[point][axis]=prior;
        }
        for(auto &p:left)p[2]=invalid;
        check(mean_clip_distance(left,right)==(w==0 ? 0.f : 2.f));
    }
}

static void finite_positions() {
    std::array<ps2::scene_source::Vector,64> a,b;
    float sum=0;
    for(unsigned i=0;i<a.size();++i) {
        a[i]={float(i)*.27f,3,0,float(i%7)};
        b[i]={1,float(i)*.33f,2,-float(i%5)};
        const float w=std::max(std::abs(a[i][3]),std::abs(b[i][3]));
        if(w>0)sum+=(std::abs(a[i][0]-b[i][0])+std::abs(a[i][1]-b[i][1])+std::abs(a[i][3]-b[i][3]))/w;
        check(mean_clip_distance(std::span(a).first(i+1),std::span(b).first(i+1))==sum/(i+1));
    }
}

template<unsigned Buckets> void order_case() {
    std::array<unsigned,9> keys{0,Buckets-1,63,64,63,0,Buckets-1,1,63};
    std::array<std::uint32_t,9> links,expected,actual;
    std::iota(expected.begin(),expected.end(),0);
    std::sort(expected.begin(),expected.end(),[&](unsigned i,unsigned j) {
        return keys[i]==keys[j] ? i>j : keys[i]<keys[j];
    });
    unsigned next=0;
    prepend_order<Buckets>(links,[&](unsigned i){return keys[i];},[&](unsigned i){actual[next++]=i;});
    check(next==actual.size() && actual==expected);
    keys.back()=Buckets;
    try {
        prepend_order<Buckets>(links,[&](unsigned i){return keys[i];},[](auto){});
        check(false);
    } catch(const std::out_of_range &) {}
}

template<unsigned Slots> void reuse() {
    using U=std::array<float,56>;
    ps2::renderer::gpu::hw::NativeParameterCache<U,unsigned,Slots> cache;
    unsigned uploads=0;
    const auto upload=[&]{return ++uploads;};
    U a{},b{};
    b.back()=-0.f;
    check(cache.acquire(a,upload)==1 && cache.acquire(a,upload)==1);
    try {
        cache.acquire(b,[]()->unsigned{throw std::runtime_error("upload failed");});
        check(false);
    } catch(const std::runtime_error &) {}
    check(cache.acquire(a,upload)==1 && cache.acquire(b,upload)==2);
    if constexpr(Slots==2)check(cache.acquire(a,upload)==1);
    a[0]=std::bit_cast<float>(0x7fc00001u);
    check(cache.acquire(a,upload)==3 && cache.acquire(a,upload)==3);
    a[0]=std::bit_cast<float>(0x7fc00002u);
    check(cache.acquire(a,upload)==4);
}

static void failed_eviction() {
    using U=std::array<unsigned,56>;
    ps2::renderer::gpu::hw::NativeParameterCache<U,unsigned,16> cache;
    std::array<U,16> values{};
    unsigned seen=0,id=0;
    while(seen!=0xffff && id<65536) {
        U key{++id};
        const auto slot=XXH3_64bits(&key,sizeof(key))%16;
        seen|=1u<<slot;
        values[slot]=key;
    }
    check(seen==0xffff);
    unsigned uploads=0;
    for(const auto &key:values)cache.acquire(key,[&]{return ++uploads;});
    check(uploads==16);
    const U next{++id};
    try {
        cache.acquire(next,[]()->unsigned{throw std::runtime_error("page failed");});
        check(false);
    } catch(const std::runtime_error &) {}
    for(unsigned i=0;i<16;++i)
        check(cache.acquire(values[i],[&]{return ++uploads;})==i+1);
    check(cache.acquire(next,[&]{return ++uploads;})==17);
    const auto evicted=XXH3_64bits(&next,sizeof(next))%16;
    check(cache.acquire(values[evicted],[&]{return ++uploads;})==18);
}

int main() {
    failed_eviction();
    index_cases();
    invalid_positions();
    finite_positions();
    order_case<1024>();
    order_case<4096>();
    reuse<1>();reuse<2>();reuse<16>();
}

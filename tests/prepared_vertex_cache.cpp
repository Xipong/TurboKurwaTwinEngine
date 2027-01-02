#include "prepared_vertex_cache.hpp"

#include <cstdio>
#include <stdexcept>

// Exercise the real slab's reservation, generation and publication protocol
// with a small host-visible device. No driver, shader or game data required.
struct At1VkEncoderImpl { std::uint64_t id; bool refuse{}; };
struct At1VkBufferImpl { std::vector<std::byte> bytes; };
constexpr std::uint64_t page_size=64;
extern "C" At1VkStatus at1VkDeviceGetLimits(At1VkDevice,At1VkLimits *limits) {
    limits->maxBufferSize=limits->maxStorageBufferBindingSize=page_size;
    return At1VkStatus_Success;
}
extern "C" std::uint64_t at1VkEncoderGetRecordingId(At1VkEncoder encoder) {return encoder->id;}
extern "C" At1VkBuffer at1VkDeviceCreateBuffer(At1VkDevice,const At1VkBufferDescriptor *desc) {
    return new At1VkBufferImpl{std::vector<std::byte>(desc->size)};
}
extern "C" void at1VkBufferRelease(At1VkBuffer buffer) {delete buffer;}
extern "C" std::uint64_t at1VkBufferGetSize(At1VkBuffer buffer) {return buffer->bytes.size();}
extern "C" void *at1VkEncoderReserveUpload(At1VkEncoder,At1VkBuffer buffer,std::uint64_t capacity) {
    return capacity<=buffer->bytes.size() ? buffer->bytes.data() : nullptr;
}
extern "C" At1VkBool at1VkEncoderSealUpload(At1VkEncoder encoder,At1VkBuffer buffer,std::uint64_t used) {
    return !encoder->refuse && used<=buffer->bytes.size();
}

namespace {
using namespace ps2::renderer::gpu::hw;
using Word=std::uint32_t;
struct Rows {
    std::vector<Word> vertices;
    std::uint64_t identity{};
    std::size_t bytes() const {return vertices.size()*sizeof(Word);}
};
using Lease=std::shared_ptr<const Rows>;
struct Input {Lease rows; NativeUploadSlab *recording;};
using Cache=PreparedVertexCache<Word,Word,Rows,4>;
void check(bool ok,const char *reason) {
    if(!ok)throw std::runtime_error(reason);
}
struct Fixture {
    PreparedVertexPages pages;
    Cache cache{pages,128};
    std::shared_ptr<const Word> mesh=std::make_shared<Word>(1);
    Lease get(Word key,std::uint64_t recording,unsigned count=1) {
        return cache.acquire(mesh,key,key,recording,[&](auto &v){v.assign(count,key);});
    }
    Lease admit(Word key,unsigned count=1) {
        check(!get(key,1),"cold observation");
        auto rows=get(key,2,count);
        check(bool(rows),"recurring observation");
        return rows;
    }
    struct Result {NativeBufferSlice slice; std::uint64_t copied;};
    Result record(std::uint64_t id,const Lease &a,const Lease &b={},bool fail=false) {
        At1VkEncoderImpl encoder{id,fail};
        NativeUploadSlab slab(nullptr,&encoder,At1VkBufferUsage_Vertex,pages.writable,"test",pages.publications);
        const Input inputs[]{{a,&slab},{b,&slab}};
        const auto input=[&](std::size_t i)->const Input & {return inputs[i];};
        Cache::RunKey run;
        run.append(*a);
        if(b)run.append(*b);
        run.hash=0; // force all runs into the same set
        const auto first=cache.upload(b ? 2 : 1,input,run);
        const auto second=cache.upload(b ? 2 : 1,input,run);
        check(first.buffer==second.buffer && first.offset==second.offset && first.size==second.size,
              "in-recording repeat did not reuse the same receipt");
        check(first.size==run.bytes,"run size");
        const auto *out=first.buffer->bytes.data()+first.offset;
        check(!std::memcmp(out,a->vertices.data(),a->bytes()),"first row mismatch");
        if(b)check(!std::memcmp(out+a->bytes(),b->vertices.data(),b->bytes()),"second row mismatch");
        check(slab.finish()!=fail,"publication result");
        if(!fail)cache.promote_ready();
        return {first,slab.copy_bytes()};
    }
};
void recipes() {
    Fixture f;
    check(!f.get(1,1) && !f.get(1,1),"same recording admitted a cold key");
    const auto a=f.get(1,2);
    const auto same_address=std::shared_ptr<const Word>(f.mesh.get(),[](auto *){});
    const auto collide=[&](const auto &mesh,Word key,unsigned recording,Word value) {
        return f.cache.acquire(mesh,key,1,recording,[&](auto &v){v.assign(1,value);});
    };
    const auto b=collide(f.mesh,2,3,7),c=collide(same_address,1,4,9);
    check(a && b && c && a!=b && b!=c && a!=c && b->vertices[0]==7 && c->vertices[0]==9,
          "hash collision lost recipe or ownership identity");
    check(collide(f.mesh,1,5,0)==a && collide(f.mesh,2,5,0)==b,"colliding keys did not remain indexed");
    check(!f.get(3,5),"probation");
    try {
        f.cache.acquire(f.mesh,3,3,6,[](auto &v){v.resize(200);throw 1;});
        check(false,"missing build failure");
    } catch(int) {}
    check(f.get(3,6)->vertices[0]==3,"failed build was published or not retried");
    f.admit(4);f.admit(5);
    check(a.use_count()==1 && a->vertices[0]==1,"eviction rewrote a queued lease");
    const auto large=f.admit(6,64);
    check(large.use_count()==1 && f.cache.usage().cpu_bytes==0,"oversize CPU row retained");
}
void ordered_uploads() {
    Fixture f;
    const auto a=f.admit(3),b=f.admit(5);
    const auto ab=f.record(3,a,b);
    check(ab.copied==8 && !f.record(3,a,b).copied && !f.cache.usage().promotions,
          "same recording promoted a sealed page");
    const auto ba=f.record(4,b,a);
    check(ba.copied==8 && ab.slice.buffer==ba.slice.buffer,"fixture must recycle the reservation");
    check(f.record(5,a,b).copied==8 && f.cache.usage().promotions==1,"stale receipt reused overwritten bytes");
    check(!f.record(6,a,b).copied && f.record(7,a,a).copied==8,"order or duplicate omitted from run identity");
    const auto retained=f.pages.resident.front().storage;
    check(!f.record(8,a,a).copied && f.cache.usage().promotions==2,"sealed page not promoted");
    const auto usage=f.cache.usage();
    check(usage.resident_pages==1 && usage.resident_bytes==page_size && usage.run_bytes==48 &&
          usage.cpu_bytes==8 && retained.use_count()==1,"shared capacity budget or page eviction");
    const Word expected[]{3,5};
    check(!std::memcmp(retained->bytes.data(),expected,sizeof(expected)),"live reader lost its page");
    f.pages={};
    check(!f.cache.usage().resident_pages && f.record(9,a,b).copied==8,"reset retained a GPU receipt");
}
void failed_publication() {
    Fixture f;
    const auto row=f.admit(7);
    check(f.record(3,row,{},true).copied==4 && !f.cache.usage().promotions,"failed seal promoted");
    check(f.record(4,row).copied==4 && !f.record(5,row).copied,"failed seal was reusable or retry was lost");
}
void offsets_and_limits() {
    PreparedVertexPages pages;
    Cache cache(pages,12);
    const auto owner=std::make_shared<std::array<Word,2>>(std::array<Word,2>{13,17});
    const auto recipe=[&](unsigned index,unsigned id) {
        const std::shared_ptr<const Word> mesh(owner,&(*owner)[index]);
        return cache.acquire(mesh,1,1,id,[&](auto &v){v.assign(1,*mesh);});
    };
    check(!recipe(0,1),"alias probation");
    const auto a=recipe(0,2),b=recipe(1,3);
    check(a && b && a!=b && a->vertices[0]==13 && b->vertices[0]==17,"aliasing pointers conflated");
    At1VkEncoderImpl encoder{4};
    NativeUploadSlab slab(nullptr,&encoder,At1VkBufferUsage_Vertex,pages.writable,"test",pages.publications);
    const auto input=[&](std::size_t i){return Input{i ? b : a,&slab};};
    const auto ab=cache.upload(2,input); // two IDs alone exceed this cache's budget
    const auto one=cache.upload(1,input);
    const auto repeat=cache.upload(1,input);
    const Word expected[]{13,17,13};
    check(ab.offset==0 && one.offset==8 && repeat.offset==8 && slab.copy_bytes()==12 &&
          !std::memcmp(ab.buffer->bytes.data(),expected,sizeof(expected)),"wrong offset or streamed bytes");
    check(cache.usage().run_bytes==8 && cache.usage().cpu_bytes==4 && slab.finish(),"index capacity budget");
}
} // namespace

int main() try {
    recipes();ordered_uploads();failed_publication();offsets_and_limits();
    std::puts("PASS prepared vertex recipes, ordered receipts, promotion and retained readers");
    return 0;
} catch(const std::exception &error) {
    std::fprintf(stderr,"FAIL %s\n",error.what());return 1;
}

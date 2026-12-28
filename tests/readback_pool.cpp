#include "readback_pool.hpp"

int main() {
    using namespace ps2::renderer::gpu;
    ReadbackPool<std::uint64_t> pool;
    int count=0;
    auto create=[&](std::uint64_t size){++count;return std::make_shared<std::uint64_t>(size);};
    auto first=pool.acquire(20,create,64);
    auto second=pool.acquire(128,create);
    auto burst=pool.acquire(10,create,64);
    if(*first!=64 || *second!=128 || *burst!=10 || count!=3)return 1;
    auto *large=second.get();
    first.reset();
    second.reset();
    auto reuse=pool.acquire(100,create);
    if(reuse.get()!=large || count!=3)return 2;
    auto grow=pool.acquire(256,create);
    if(*grow!=256 || count!=4)return 3;
    pool.reset();
    if(*reuse!=128 || *grow!=256 || *burst!=10 || reuse.use_count()!=1)return 4;
    pool.acquire(1,create);
    return count==5 ? 0 : 5;
}

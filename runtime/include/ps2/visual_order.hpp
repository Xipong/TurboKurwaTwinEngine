#pragma once

#include <array>
#include <bit>
#include <stdexcept>
#include <cstdint>
#include <span>

namespace ps2::visual_state {

// Visit ascending buckets, with the most recent equal-key ordinal first.
// Sparse heads avoid both a comparison sort and a 4096-entry clear. Only
// occupied buckets are read; one scratch link per original ordinal is reused.
template<unsigned Buckets>
void prepend_order(std::span<std::uint32_t> links,auto key,auto visit) {
    static_assert(Buckets>0 && Buckets<=4096);
    constexpr std::uint32_t end=UINT32_MAX;
    if(links.size()>=end)throw std::length_error("Too many depth entries");
    std::array<std::uint32_t,Buckets> heads;
    std::array<std::uint64_t,(Buckets+63)/64> occupied{};
    std::uint64_t groups=0;
    for(std::uint32_t i=0;i<links.size();++i) {
        const auto depth=static_cast<std::uint64_t>(key(i));
        if(depth>=Buckets)throw std::out_of_range("Invalid depth bucket");
        const auto group=depth>>6;
        const auto bit=std::uint64_t{1}<<(depth&63);
        auto &mask=occupied[group];
        links[i]=(mask&bit) ? heads[depth] : end;
        heads[depth]=i;
        mask|=bit;
        groups|=std::uint64_t{1}<<group;
    }
    while(groups) {
        const auto group=std::countr_zero(groups);
        groups&=groups-1;
        auto mask=occupied[group];
        while(mask) {
            const auto bit=std::countr_zero(mask);
            mask&=mask-1;
            for(auto i=heads[group*64+bit];i!=end;i=links[i])
                visit(i);
        }
    }
}

} // namespace ps2::visual_state

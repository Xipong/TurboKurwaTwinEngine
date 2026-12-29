#include "iop/sio2.hpp"

#include <algorithm>
#include <array>
#include <vector>

int main() {
    namespace card=ps2::card;
    namespace device=ps2::iop::sio2;
    using card::Status;

    auto bytes=card::formatted_card();
    if(!device::card_problem(bytes.data(),bytes.size()).empty())return 1;
    card::Image live(std::move(bytes),true);
    constexpr card::Timestamp now{0,1,2,3,4,5,0xd0,7};
    if(card::create(live,"SAVE",card::EntryKind::directory,now)!=Status::ok ||
       card::create(live,"SAVE/slot",card::EntryKind::file,now)!=Status::ok)return 2;
    const auto available=card::free_clusters(live);
    std::array<std::uint8_t,1057> payload{},copy{};
    for(unsigned i=0;i<payload.size();++i)payload[i]=std::uint8_t(i*7+3);
    const auto written=card::write(live,"SAVE/slot",0,payload,now);
    if(written.status!=Status::ok || written.count!=payload.size() ||
       card::free_clusters(live).count+2!=available.count)return 3;

    // The disk writer holds the previous blocks while the live owner changes
    // a range crossing both a page and a cluster boundary.
    const auto sealed=live;
    constexpr std::array<std::uint8_t,4> patch{1,2,3,4};
    if(card::write(live,"SAVE/slot",1022,patch,now).count!=patch.size())return 4;
    if(card::read(sealed,"SAVE/slot",0,copy).count!=payload.size() || copy!=payload)return 5;
    std::copy(patch.begin(),patch.end(),payload.begin()+1022);
    if(card::read(live,"SAVE/slot",0,copy).count!=payload.size() || copy!=payload)return 6;

    // Verify the published bytes independently of the in-memory ECC proofs.
    std::vector<std::uint8_t> disk;
    disk.reserve(card::Image::page_bytes*card::Image::page_count);
    live.visit_regions([&](auto region) {
        disk.insert(disk.end(),region.begin(),region.end());
        return true;
    });
    if(!device::card_problem(disk.data(),disk.size()).empty())return 7;
    card::Image mounted(std::move(disk),false);
    if(card::read(mounted,"SAVE/slot",0,copy).count!=payload.size() || copy!=payload)return 8;
    if(card::erase(mounted,"SAVE",now)!=Status::denied ||
       card::erase(mounted,"SAVE/slot",now)!=Status::ok ||
       card::free_clusters(mounted).count!=available.count)return 9;

    // Unverified raw writes must invalidate a two-bit error. Erased blocks
    // remain valid and a fault in one image never changes a sealed revision.
    mounted.edit_page(0)[140]^=3;
    mounted.page_ecc_verified(0,false);
    if(device::card_problem(mounted).empty() || !device::card_problem(sealed).empty())return 10;
    mounted.erase_block(0);
    if(!device::card_problem(mounted).empty())return 11;
    return 0;
}

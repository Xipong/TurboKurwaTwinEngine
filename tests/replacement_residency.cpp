#include "replacement_residency.hpp"
#include "replacement_intake.hpp"
#include <array>
#include <cassert>
#include <cstdint>
#include <fstream>

using ps2::renderer::gpu::replacement::plan_eviction;
using Cost=std::optional<std::size_t>;

static void intake_cost() {
    using namespace ps2::renderer::gpu::replacement;
    // One 4x4 red BC1 block: eight bytes on disk but 64 as RGBA.
    struct Source { std::filesystem::path path; } source{"replacement-residency-test.dds"};
    assert(!std::filesystem::exists(source.path));
    std::array<std::uint32_t,34> words{};
    words[0]=0x20534444; words[1]=124; words[2]=6; words[3]=words[4]=4;
    words[19]=32; words[20]=4; words[21]=0x31545844; words[32]=0xf800;
    {
        std::ofstream file(source.path,std::ios::binary);
        file.write(reinterpret_cast<const char *>(words.data()),sizeof words);
        assert(file);
    }
    auto refused=RgbaIntake::read(source,[](auto cost) {return cost<=8;});
    assert(!refused.error && !refused.image && refused.bytes==64 && refused.read_bytes==128);
    auto decoded=RgbaIntake::read(source,[](auto cost) {return cost<=64;});
    assert(!decoded.error && decoded.image && decoded.read_bytes==136);
    assert(decoded.image->rgba==std::vector<std::uint32_t>(16,0xff0000ff));
    std::uint64_t delivered=0;
    {
        at1::dds::File input(source.path,delivered);
        auto blocks=read_blocks(input);
        assert(delivered==136 && blocks.size()==2 && blocks[0]==0xf800 && !blocks[1]);
        at1::dds::File again(source.path,delivered);
        using at1::image::BlockPayload;
        const auto wrong=BlockPayload(std::vector<std::uint32_t>{0xf800,1});
        auto match=match_blocks(again,{BlockPayload{},wrong,blocks});
        assert(match.data()==blocks.data() && delivered==272);
    }
    std::filesystem::remove(source.path);
    auto missing=RgbaIntake::read(source,[](auto) {assert(false);return true;});
    assert(missing.error && !missing.image && missing.read_bytes==0);
}

static void request_lifetime() {
    using namespace ps2::renderer::gpu::replacement;
    RequestState request;
    Failure reported=Failure::none;
    const auto report=[&](Failure failure,const char *message) {
        assert(message && *message);
        reported=failure;
    };
    unsigned attempts=0;
    const auto post=[&] { return ++attempts>1; };
    assert(request.enqueue(10,post)==Submission::full);
    assert(request.enqueue(10,post)==Submission::waiting);
    assert(request.enqueue(11,post)==Submission::queued);
    assert(request.enqueue(12,post)==Submission::waiting && attempts==2);
    const auto io=std::make_exception_ptr(std::system_error(std::make_error_code(std::errc::io_error)));
    std::uint64_t frame=12;
    for (unsigned delay:{1,2,4,8,16,32,60,60}) {
        assert(request.complete(frame,io,report)==Failure::io && reported==Failure::io);
        frame+=delay;
        assert(request.enqueue(frame-1,post)==Submission::waiting);
        assert(request.enqueue(frame,post)==Submission::queued);
    }
    assert(request.complete(frame,{},report)==Failure::none);
    request.defer(frame);
    assert(request.enqueue(frame,post)==Submission::waiting);
    assert(request.enqueue(++frame,post)==Submission::queued);
    assert(request.complete(frame,std::make_exception_ptr(std::bad_alloc{}),report)==Failure::allocation);
    assert(request.enqueue(frame,post)==Submission::waiting);
    assert(request.enqueue(++frame,post)==Submission::queued);
    assert(request.complete(frame,std::make_exception_ptr(std::runtime_error("invalid DDS")),report)==Failure::invalid);
    assert(reported==Failure::invalid && request.refused());
    assert(request.enqueue(frame+1000,post)==Submission::refused);
}

int main() {
    intake_cost();
    request_lifetime();
    const auto untouched=[]() -> Cost { assert(false); return {}; };
    assert(!plan_eviction(8,4,9,untouched));
    const auto fits=plan_eviction(8,4,4,untouched);
    assert(fits);
    fits->commit([] { assert(false); return 0u; });

    // Four groups in oldest-first order. One holds an external lease, the
    // last was visible this frame. Even the first must survive a failed probe.
    struct Group { std::size_t bytes; bool pinned,visible,retired; };
    std::array<Group,4> groups{{{4,false,false,false},{8,true,false,false},
                                {12,false,false,false},{4,false,true,false}}};
    const auto admit=[&](std::size_t incoming,bool skip_pinned) {
        auto cursor=groups.begin();
        return plan_eviction(28,28,incoming,[&]() -> Cost {
            if (cursor==groups.end() || cursor->visible) return {};
            const auto &group=*cursor++;
            if (group.pinned) return skip_pinned ? Cost{0} : Cost{};
            return group.bytes;
        });
    };
    assert(!admit(17,true));
    assert(!admit(5,false));
    const auto exact=admit(16,true);
    const auto prefix=admit(4,false);
    assert(exact && prefix);
    for (const auto &group:groups) assert(!group.retired);
    const auto retire=[&] {
        for (auto &group:groups) if (!group.retired && !group.pinned) {
            assert(!group.visible);
            group.retired=true;
            return group.bytes;
        }
        assert(false);
        return std::size_t{};
    };
    exact->commit(retire);
    assert(groups[0].retired && !groups[1].retired && groups[2].retired && !groups[3].retired);

    // A pin can be released after planning. Free enough bytes, not merely the
    // original number of groups: the newly eligible one is smaller.
    for (auto &group:groups) group.retired=false;
    const auto changed=admit(16,true);
    assert(changed);
    groups[1].pinned=false;
    changed->commit(retire);
    assert(groups[0].retired && groups[1].retired && groups[2].retired && !groups[3].retired);

    // Check subtraction at the host size boundary, and stop at first fit.
    unsigned probes=0;
    const auto large=plan_eviction(SIZE_MAX,SIZE_MAX-2,8,[&]() -> Cost { ++probes;return 7; });
    assert(large && probes==1);
    unsigned removed=0;
    large->commit([&] { ++removed; return 7u; });
    assert(removed==1);
}

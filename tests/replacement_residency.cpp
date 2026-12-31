#include "replacement_residency.hpp"
#include <array>
#include <cassert>
#include <cstdint>

using ps2::renderer::gpu::replacement::plan_eviction;
using Cost=std::optional<std::size_t>;

int main() {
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

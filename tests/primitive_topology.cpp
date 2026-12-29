#include "at1/model_vertex.hpp"
#include "ps2/primitive_topology.hpp"

#include <array>
#include <cstdint>
#include <stdexcept>

namespace {
using namespace ps2::mesh;

void check(bool ok) {
    if(!ok)throw std::runtime_error("incorrect primitive assembly");
}

void authored_triangles() {
    using T=Topology;
    constexpr std::array<std::array<unsigned,7>,8> counts{{
        {0,1,2,3,4,5,6}, {0,0,1,0,2,0,3}, {0,0,1,2,3,4,5}, {0,0,0,1,0,0,2},
        {0,0,0,1,2,3,4}, {0,0,0,1,2,3,4}, {0,0,1,0,2,0,3}, {0,0,0,0,0,0,0}
    }};
    for(unsigned t=0;t<counts.size();++t)
        for(unsigned n=0;n<counts[t].size();++n)
            check(primitive_count(topology(0x7f8u|t),n)==counts[t][n]);

    for(auto t:{T::triangles,T::strip,T::fan}) {
        unsigned reads=0,visits=0;
        // A mesh can be larger than one compact restart table.
        for_each_triangle(t,201,[&](unsigned i){check(i==reads++);return i;},
            [&](unsigned ordinal,unsigned a,unsigned b,unsigned c) {
                check(ordinal==visits++);
                check(triangle_indices(t,ordinal)==std::array{a,b,c});
                check(c==(t==T::triangles ? ordinal*3 : ordinal)+2);
                check(b==c-1 && a==(t==T::fan ? 0u : c-2));
                check(reverse_winding(t,ordinal)==(t==T::strip && (ordinal&1u)));
            });
        check(reads==201 && visits==(t==T::triangles ? 67u : 199u));
    }
}

void restarts() {
    StripFaces invalid;
    for(unsigned n:{0u,1u,2u,65u,~0u})check(!invalid.append(n));
    check(!invalid.faces && !invalid.odd);
    for(unsigned first=0;first<=61;++first) {
        if(first==1 || first==2)continue;
        for(unsigned length=3;length<=64-first;++length) {
            StripFaces strips;
            if(first)check(strips.append(first));
            check(strips.append(length));
            check(strips.count()==first+length);
            const auto before=strips;
            check(!strips.append(65-first-length));
            check(strips.faces==before.faces && strips.odd==before.odd);
            std::uint64_t faces=0,odd=0;
            for(unsigned i=0;i<first+length;++i) {
                const unsigned local=i<first ? i : i-first;
                if(local<2)continue;
                faces|=std::uint64_t{1}<<i;
                if(local&1u)odd|=std::uint64_t{1}<<i;
            }
            check(strips.faces==faces && strips.odd==odd);
            faces&=0xf5a33acb000000d8ull;
            unsigned end=0;
            for_each_strip_triangle(faces,[&](unsigned a,unsigned b,unsigned c) {
                check(c>end && c<64 && b==a+1 && c==a+2);
                const auto bit=std::uint64_t{1}<<c;
                check((faces&bit)!=0);
                faces^=bit;
                end=c;
            });
            check(!faces);
        }
    }
}

void streamed_kicks() {
    for(unsigned prim=0;prim<8;++prim) {
        int q[3]{},count=0,draws=0;
        const int needed=std::array{1,2,2,3,3,3,2,1}[prim];
        const int retained=std::array{0,0,1,0,2,2,0,0}[prim];
        for(int i=1;i<=12;++i) {
            q[count++]=i;
            const bool full=count==needed;
            const int prior=draws;
            // Suppressed kicks still advance the seed vertices.
            kick(topology(prim),q,count,i!=3,[&](const int *values,int n) {
                check(n==needed);
                for(int j=0;j<n;++j)
                    check(values[j]==(prim==5 && j==0 ? 1 : i-n+j+1));
                ++draws;
            });
            check(draws==prior+int(full && i!=3));
            if(full)check(count==retained);
        }
    }
}
} // namespace

int main() {
    authored_triangles();
    restarts();
    streamed_kicks();
}

#pragma once

#include <array>
#include <bit>
#include <cassert>
#include <cstdint>

namespace ps2::mesh {

// Keep the low three GS PRIM bits intact through decoding and shader setup.
enum class Topology : std::uint32_t {
    points=0, lines=1, line_strip=2, triangles=3, strip=4, fan=5, rectangle=6, reserved=7
};

constexpr Topology topology(std::uint32_t prim) noexcept {
    return Topology(prim&7u);
}

constexpr bool is_triangle(Topology t) noexcept {
    return t==Topology::triangles || t==Topology::strip || t==Topology::fan;
}

// A complete mesh owns whole primitives. Reject empty, partial or reserved
// input instead of silently truncating the trailing vertices.
constexpr unsigned primitive_count(Topology t,unsigned count) noexcept {
    switch(t) {
    case Topology::points: return count;
    case Topology::lines: case Topology::rectangle: return (count&1u) ? 0 : count/2;
    case Topology::line_strip: return count>=2 ? count-1 : 0;
    case Topology::triangles: return count%3 ? 0 : count/3;
    case Topology::strip: case Topology::fan: return count>=3 ? count-2 : 0;
    case Topology::reserved: return 0;
    }
    return 0;
}

// Preserve the provoking vertex and the original ordinal, even when earlier
// triangles were rejected. A restart resets the ordinal and winding.
constexpr std::array<unsigned,3> triangle_indices(Topology t,unsigned ordinal) noexcept {
    assert(is_triangle(t));
    const unsigned base=t==Topology::triangles ? ordinal*3 : ordinal;
    return {t==Topology::fan ? 0u : base,base+1,base+2};
}

constexpr bool reverse_winding(Topology t,unsigned ordinal) noexcept {
    return t==Topology::strip && (ordinal&1u);
}

template<class Vertex>
constexpr void advance_triangle(Topology t,Vertex &a,Vertex &b,const Vertex &c) {
    assert(t==Topology::strip || t==Topology::fan);
    if(t==Topology::strip)a=b;
    b=c;
}

// Read each source vertex once in authored order. The reader can collect
// bounds and material ranges even for triangles discarded by the visitor.
template<class Read,class Visit>
constexpr void for_each_triangle(Topology t,unsigned count,Read read,Visit visit) {
    assert(is_triangle(t) && primitive_count(t,count));
    if(t==Topology::triangles) {
        for(unsigned i=0;i<count;i+=3) {
            const auto a=read(i),b=read(i+1),c=read(i+2);
            visit(i/3,a,b,c);
        }
    } else {
        auto a=read(0),b=read(1);
        for(unsigned i=2;i<count;++i) {
            const auto c=read(i);
            visit(i-2,a,b,c);
            advance_triangle(t,a,b,c);
        }
    }
}

// A streamed kick can also suppress the draw. Either way advance the
// assembly window, keeping the anchor for a fan. Reserved PRIM consumes
// one vertex on the GS stream but is never a valid mesh.
template<class Vertex,class Draw>
constexpr void kick(Topology t,Vertex (&queue)[3],int &count,bool draw,Draw emit) {
    const int needed=is_triangle(t) ? 3 : (t==Topology::points || t==Topology::reserved) ? 1 : 2;
    if(count<needed)return;
    if(draw)emit(queue,needed);
    switch(t) {
    case Topology::line_strip:
        queue[0]=queue[1];
        count=1;
        break;
    case Topology::strip: case Topology::fan:
        advance_triangle(t,queue[0],queue[1],queue[2]);
        count=2;
        break;
    default: count=0; break;
    }
}

// For small batches bit i represents (i-2,i-1,i). A validated strip adds
// two seed vertices with no face bit, so restarts are unambiguous. Winding
// is computed before visibility tests introduce any additional gaps.
struct StripFaces {
    std::uint64_t faces{},odd{};

    constexpr unsigned count() const noexcept {return std::bit_width(faces);}

    constexpr bool append(unsigned length) noexcept {
        const auto first=count();
        if(length<3 || length>64-first)return false;
        const auto mask=((std::uint64_t{1}<<(length-2))-1)<<(first+2);
        faces|=mask;
        odd|=mask & (0xaaaaaaaaaaaaaaaaull>>(first&1u));
        return true;
    }
};

template<class Visit>
constexpr void for_each_strip_triangle(std::uint64_t faces,Visit visit) {
    assert(!(faces&3));
    while(faces) {
        const unsigned last=std::countr_zero(faces);
        faces&=faces-1;
        visit(last-2,last-1,last);
    }
}

} // namespace ps2::mesh

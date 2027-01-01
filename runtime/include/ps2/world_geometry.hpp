#pragma once
#include "ps2/primitive_topology.hpp"
#include "ps2/visual_time.hpp"
#include "ps2/world_normal_prefix.hpp"
#include <cmath>
#include <cstring>
#include <span>

namespace ps2::scene_source {
// A resource owns local vertices independently of camera publications and
// source frames. Draws share this immutable allocation; only an actual source
// mutation produces a new revision. The render owner keeps the corresponding
// GPU buffer for the same lifetime, including interpolated presentations.
using WorldTopology=ps2::mesh::Topology;
inline constexpr unsigned world_vertex_capacity=16;
inline bool valid_vertex(const WorldVertex &vertex) noexcept {
    return finite(vertex.local) && std::isfinite(vertex.uv[0]) && std::isfinite(vertex.uv[1]) &&
        std::isfinite(vertex.q) && std::isfinite(vertex.uv_w) && finite(vertex.normal) &&
        finite(vertex.extra) && std::isfinite(vertex.fog) && vertex.fog>=0 && vertex.fog<=255;
}
struct WorldGeometry {
    using VertexView=WorldVertexView;
    std::uint64_t revision{};
    std::uint64_t variant{}; // preparation inputs, independent of source-byte revision
    std::uint32_t count{};
    WorldTopology topology{};
    // Ordinary geometry owns its local rows. indexed groups instead share the
    // immutable authored table, including their full non-raster source tail.
    std::vector<WorldVertex> vertices=std::vector<WorldVertex>(world_vertex_capacity);
    std::shared_ptr<const VertexView> vertex_view;
    bool source_vertices_valid{}; // set only by the immutable mesh importer
    WorldGeometry()=default;
    explicit WorldGeometry(std::shared_ptr<const VertexView> view):vertices{},vertex_view(std::move(view)) {}
    std::size_t vertex_extent() const noexcept {return vertex_view ? vertex_view->size() : vertices.size();}
    WorldVertex vertex(unsigned i) const {return vertex_view ? vertex_view->vertex(i) : vertices[i];}
    bool same_vertices(const WorldGeometry &other,bool resolve=true) const {
        if(count!=other.count)return false;
        if(vertex_view && other.vertex_view && vertex_view->identical(*other.vertex_view))return true;
        if(!resolve && ((vertex_view && !vertex_view->ready()) || (other.vertex_view && !other.vertex_view->ready())))return false;
        if(!vertex_view && !other.vertex_view)
            return !count || !std::memcmp(vertices.data(),other.vertices.data(),count*sizeof(WorldVertex));
        // A dirty descriptor can leave most of its windows unchanged. Compare
        // only those windows whose source identity no longer proves equality.
        for(unsigned i=0;i<count;++i) {
            const auto a=vertex(i),b=other.vertex(i);
            if(std::memcmp(&a,&b,sizeof(WorldVertex)))return false;
        }
        return true;
    }
    std::array<Vector,2> guard_previous{}; // most recent first, across authored descriptor boundaries
    struct GuardRef {
        std::shared_ptr<const VertexView> view;
        unsigned index{};
    };
    std::array<GuardRef,2> guard_sources{};
    std::uint32_t guard_count{};
    Vector guard_position(unsigned i) const {
        const auto &ref=guard_sources[i];
        return ref.view ? ref.view->vertex(ref.index).local : guard_previous[i];
    }
    std::array<Vector,2> guard_positions() const {return {guard_position(0),guard_position(1)};}
    bool same_guards(const WorldGeometry &other,bool resolve=true) const {
        if(guard_count!=other.guard_count)return false;
        for(unsigned i=0;i<guard_count;++i) {
            const auto &a=guard_sources[i],&b=other.guard_sources[i];
            if(a.view && b.view && a.index==b.index && a.view->identical(*b.view))continue;
            if(!resolve && ((a.view && !a.view->ready()) || (b.view && !b.view->ready())))return false;
            const auto x=guard_position(i),y=other.guard_position(i);
            if(std::memcmp(x.data(),y.data(),sizeof(Vector)))return false;
        }
        return true;
    }
    std::shared_ptr<const WorldNormalPrefixPlan> normal_plan;
    std::size_t normal_group{};
    std::span<const WorldNormalPrefix> normal_rows() const {
        return normal_plan ? normal_plan->resolve(normal_group).first(count) : std::span<const WorldNormalPrefix>{};
    }
    std::span<const WorldNormalPrefix> active_normal_rows() const {
        return normal_plan ? normal_plan->active_rows(normal_group,count) : std::span<const WorldNormalPrefix>{};
    }
    // Optional raster-only chart for unlit repeating relief. Model state,
    // clamps and ordered UV transfers still see the original geometry.
    std::shared_ptr<const WorldGeometry> repeat_surface;
    // Equal positions and appearance keep the base GPU allocation across
    // ordered revisions. Skin prefixes depend on the entire authored stream
    // and have their own binding.
    bool equivalent_ordered_vertices(const WorldGeometry &other) const {
        return vertex_view && other.vertex_view &&
           (vertex_view->deferred_order() || other.vertex_view->deferred_order()) &&
           topology==other.topology && same_guards(other) && same_vertices(other);
    }
};
struct WorldMeshResource {
    std::uint64_t resource{},lifetime{};
    std::shared_ptr<const WorldGeometry> geometry;
};

inline bool valid_lease(const WorldGeometry &geometry) noexcept {
    if(!geometry.revision || !geometry.count || geometry.count>geometry.vertex_extent() ||
       geometry.count>(1u<<20) || geometry.guard_count>2 ||
       (geometry.normal_plan && geometry.normal_plan->group_size(geometry.normal_group)<geometry.count))return false;
    return ps2::mesh::primitive_count(geometry.topology,geometry.count)!=0;
}
// Full vertex validation belongs to creation and dirty replacement only.
// Ordered frame publication validates the immutable lease without reading it.
inline bool valid(const WorldGeometry &geometry) {
    if(!valid_lease(geometry))return false;
    for(unsigned i=0;i<geometry.guard_count;++i) {
        const auto &ref=geometry.guard_sources[i];
        if(ref.view && ref.index>=ref.view->size())return false;
        if((!ref.view || !ref.view->validated()) && !finite(geometry.guard_position(i)))return false;
    }
    if(geometry.vertex_view && geometry.vertex_view->validated())return true;
    for(unsigned i=0;i<geometry.count;++i)if(!valid_vertex(geometry.vertex(i)))return false;
    return true;
}
inline bool valid(const WorldMeshResource &source) noexcept {
    return source.resource && source.lifetime && source.geometry && valid_lease(*source.geometry);
}
} // namespace ps2::scene_source

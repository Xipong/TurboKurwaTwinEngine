#pragma once
#include "render/packet_ring.hpp"

namespace ps2::packet_queue {

enum class Role { Emulation, Vu, Render };

inline Role &role() {
    static thread_local Role owner = Role::Emulation;
    return owner;
}

inline bool active() { return render().active(); }
inline bool vu_active() { return vector_unit().active(); }

// Every EE packet (including a barrier) must follow earlier VU kicks.
// Only the VU may produce directly into the render ring while it is active.
inline Ring &outbox() {
    return role() == Role::Emulation && vu_active() ? vector_unit() : render();
}

} // namespace ps2::packet_queue
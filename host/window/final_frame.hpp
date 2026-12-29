#pragma once

namespace host_window {

// An ordered queue either transfers the display back to the window owner
// or keeps readback on its graphics thread. A synchronous display has no
// outstanding queue. In every case the surface outlives the readback.
enum class FinalOwner { synchronous, window, graphics };

template<class Graphics, class Drain, class Snapshot>
void finish_display(FinalOwner owner, Graphics &graphics, Drain drain, Snapshot snapshot, int &status) {
    const auto finish = [&] {
        if (owner != FinalOwner::synchronous) drain();
        if (!snapshot() && status == 0) status = 1;
    };
    if (owner == FinalOwner::graphics) {
        graphics.invoke(finish);
        graphics.stop();
    } else {
        if (owner == FinalOwner::window) graphics.stop();
        finish();
    }
}

} // namespace host_window

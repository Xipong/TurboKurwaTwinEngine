#pragma once

namespace host_window {

// An ordered queue either transfers the display back to the window owner
// or keeps readback on its graphics thread. The surface outlives the readback.
enum class FinalOwner { window, graphics };

template<class Graphics, class Drain, class Snapshot>
void finish_display(FinalOwner owner, Graphics &graphics, Drain drain, Snapshot snapshot, int &status) {
    const auto finish = [&] {
        drain();
        if (!snapshot() && status == 0) status = 1;
    };
    if (owner == FinalOwner::graphics) {
        graphics.invoke(finish);
        graphics.stop();
    } else {
        graphics.stop();
        finish();
    }
}

} // namespace host_window

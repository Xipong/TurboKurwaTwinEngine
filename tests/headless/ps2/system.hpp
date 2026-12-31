#pragma once
#include "ps2/machine.hpp"

namespace ps2 {
struct Options : MachineOptions {};
void start_render_thread();
Rendered render_pending(bool surface, double budget_ms);
}
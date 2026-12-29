#pragma once
#include <functional>

// Complete pending mounts and other startup work after surface attachment,
// before the first guest instruction can run.
bool open_window(bool fullscreen);
int run_window(const std::function<int()> &emulate,
               const std::function<int()> &finish_startup = {});

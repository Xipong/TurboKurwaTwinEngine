#pragma once
#include "window/platform.hpp"
#include "graphics_thread.hpp"
namespace host_window {
// SDL owns the window. Only GraphicsThread invokes render-owner operations.
extern SDL_Window *g_window;
extern host_presentation::GraphicsThread g_graphics;
void window_pixels(int &width, int &height);
}

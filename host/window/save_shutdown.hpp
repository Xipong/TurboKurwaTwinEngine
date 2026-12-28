#pragma once

#include "window/platform.hpp"
#include "ps2/system.hpp"
#include <cstdio>

namespace host_window {

struct SaveShutdownText {
    const char *title;
    const char *card_error;
    const char *retry;
    const char *discard;
    const char *writer_error;
};

// Only the SDL owner can prompt. The EE may have changed the card after
// the close request, so retry the final image once emulation has stopped.
[[nodiscard]] inline bool finish_save_files(SDL_Window *window, const SaveShutdownText &text) {
    bool saved = ps2::flush_memory_card();
    while (!saved) {
        const SDL_MessageBoxButtonData buttons[] = {
            {SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, text.retry},
            {0, 0, text.discard},
        };
        SDL_MessageBoxData box{};
        box.flags = SDL_MESSAGEBOX_ERROR;
        box.window = window;
        box.title = text.title;
        box.message = text.card_error;
        box.numbuttons = 2;
        box.buttons = buttons;
        int choice = -1;
        if (SDL_ShowMessageBox(&box, &choice) != 0 || choice != 1) {
            std::fprintf(stderr, "[mc] shutdown with unsaved memory card\n");
            break;
        }
        saved = ps2::flush_memory_card();
    }
    if (!ps2::quick_file_shutdown_failed()) return saved;
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, text.title, text.writer_error, window);
    return false;
}

} // namespace host_window

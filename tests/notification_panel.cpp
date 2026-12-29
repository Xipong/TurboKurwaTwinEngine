#include "../host/window/notification_panel.hpp"

int main() {
    using namespace quickmenu;
    Picture picture;
    picture.panel(1280, 720, 20, 18, 4);
    if (picture.width != 80 || picture.height != 72 || picture.x != 600 || picture.y != 36) return 1;
    for (int y = 0; y < picture.height; ++y)
        for (int x = 0; x < picture.width; ++x) {
            const bool frame = x < 2 || x >= 78 || y < 2 || y >= 70;
            if (picture.rgba[y * picture.width + x] != (frame ? 0xff7c6860u : 0xd7140e0cu)) return 2;
        }
    picture.fill(-1, -1, 2, 2, kTitle);
    picture.fill(9999, 0, 3, 5, kPanel);
    if (picture.rgba[0] != 0xff6ec8f0u || picture.rgba[1] != kFrame) return 3;
    picture.panel(10, 20, 12, 8, 1);
    if (picture.x || picture.y != 1 || picture.rgba.size() != 96 || picture.rgba[0] != kFrame) return 4;
}

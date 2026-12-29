#pragma once
#include <string>
namespace host_window {
void set_speed_title(const std::string &title);
bool key_card_open();
// Drain pending events and publish the next controller sample.
void poll();
}

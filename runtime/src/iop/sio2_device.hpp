#pragma once

#include "ps2/os.hpp"
#include "ps2/state_stream.hpp"
#include <array>
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

namespace ps2::iop::sio2 {

constexpr std::uint8_t kDigital = 0x41, kAnalog = 0x73, kPressure = 0x79, kConfig = 0xF3;

struct Pad {
    std::uint8_t mode = kDigital;
    bool config = false;
    bool locked = false;
    std::uint8_t poll_mask[3] = {0xFF, 0xFF, 0x03};
    std::uint8_t motors[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
};

struct Dma {
    bool armed = false;
    std::uint32_t madr = 0, block_bytes = 0, blocks = 0;
};

// Hardware order: 16 SEND3 descriptors, then one CTRL1/CTRL2 pair per port.
// The consumer encodes the transport in its own checkpoint layout.
inline constexpr unsigned kDescriptors=16;
struct Transport {
    std::array<std::uint32_t,kDescriptors+8> config{};
    std::uint32_t index{},stat{};
    std::vector<std::uint8_t> in;
    std::deque<std::uint8_t> out;
    Pad pads[2];
    Dma dma[2];
};

// The mounted owner retains both locks until shutdown. An adapter may
// select another path only after the requested path has been locked.
enum class CardFile { missing, empty, good, unusable, damaged, empty_with_backups };
struct CardMount {
    os::FileLock &owner, &alternate;
    std::string file,why;
    std::vector<std::uint8_t> data;
    CardFile status=CardFile::missing;
    bool verified=true;

    CardMount(os::FileLock &primary,os::FileLock &secondary) :owner(primary),alternate(secondary) {}
    bool open(const std::string &named,bool no_links=false);
    bool preserve_damaged();
    bool open_alternate(const std::string &path);
    std::string sibling(const char *tag) const;
};

} // namespace ps2::iop::sio2

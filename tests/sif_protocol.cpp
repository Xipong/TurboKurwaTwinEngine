#include "../runtime/src/iop/sif_protocol.hpp"

#include <array>
#include <limits>

using namespace ps2::sif;

static_assert(quadword_bytes(0) == 0 && quadword_bytes(1) == 16);
static_assert(quadword_bytes(16) == 16 && quadword_bytes(17) == 32);
static_assert(quadword_bytes(std::numeric_limits<std::uint32_t>::max()) == 0x100000000ull);

// Validate the replacement before changing the running module set.
static_assert(!module_versions("PsIIfileio  3000"));
static_assert(!module_versions("PsIIloadfile300"));
static_assert(!module_versions("PsIIloadfileabcd"));
static_assert(module_versions("PsIIloadfile3000")->async_fileio);
static_assert(!module_versions("PsIIloadfile3123PsIIfileio  1999")->async_fileio);
static_assert(module_versions("PsIIfileio  2000PsIIloadfile2050")->async_fileio);
static_assert(module_versions("PsIIfileio  3000PsIIloadfile3123")->loadfile == std::array{'3', '1', '2', '3'});

int main() {
    // A second DMA can reuse the same IOP server buffer before the first
    // request runs. Preserve both the last quadword and the adjacent byte.
    std::array<std::uint8_t, 33> buffer{};
    buffer[16] = 0x12;
    buffer[31] = 0x34;
    Request queued{};
    queued.call.send_size = 17;
    queued.data.assign(buffer.begin(), buffer.begin() + quadword_bytes(queued.call.send_size));
    buffer.fill(0x55);
    if (restore_request(std::span(buffer).first(31), queued.data) || buffer[0] != 0x55) return 1;
    if (!restore_request(buffer, queued.data)) return 2;
    if (buffer[16] != 0x12 || buffer[31] != 0x34 || buffer[32] != 0x55) return 3;
    if (!restore_request(buffer, queued.data) || !restore_request({}, {})) return 4;
    return 0;
}

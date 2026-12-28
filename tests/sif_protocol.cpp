#include "../runtime/src/iop/sif_protocol.hpp"

#include <array>
#include <limits>

using namespace ps2::sif;

static_assert(quadword_bytes(0) == 0 && quadword_bytes(1) == 16);
static_assert(quadword_bytes(16) == 16 && quadword_bytes(17) == 32);
static_assert(quadword_bytes(std::numeric_limits<std::uint32_t>::max()) == 0x100000000ull);

constexpr DmaTiming immediate{}, timed{256, 2};
static_assert(immediate.completion(0, 100, 17) == 0);
static_assert(dma_status(1, 2, 0, 0) == -1);
// Charge requested bytes, including zero-length lists, in submission order.
constexpr auto first = timed.completion(0, 100, 17);
constexpr auto second = timed.completion(first, 150, 0);
static_assert(first == 390 && second == 646);
static_assert(timed.completion(second, 700, 1) == 958);
static_assert(dma_status(1, 3, 151, second) == -1);
static_assert(dma_status(2, 3, second - 1, second) == 0);
static_assert(dma_status(2, 3, second, second) == -1);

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

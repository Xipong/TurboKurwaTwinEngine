#include "ps2/fpu.hpp"
#include <cstdint>
#include <cstdio>
#include <string_view>

// Certify the returned mantissa directly, with no floating arithmetic or
// implementation of sqrt:  (2*r - 1)^2 < 4*n < (2*r + 1)^2.
static bool check(std::uint32_t x) {
    constexpr std::uint32_t saved = 0x8010u;
    std::uint32_t fcr = saved;
    const auto out = ps2::fp::ee::sqrt(fcr, x);
    const auto exp = (x >> 23) & 255u;
    const auto want_fcr = saved | ((exp && (x >> 31)) ? ps2::fp::ee::kFlagInvalid : 0u);
    if (fcr != want_fcr) return false;
    if (!exp) return out == 0;
    const int e = int(exp) - 127;
    if ((out >> 23) != static_cast<unsigned>((e >> 1) + 127)) return false;
    const std::uint64_t four_n = std::uint64_t(0x800000u | (x & 0x7fffffu)) << (25 + (e & 1));
    const std::uint64_t twice_r = 2ull * (0x800000u | (out & 0x7fffffu));
    return (twice_r - 1) * (twice_r - 1) < four_n && four_n < (twice_r + 1) * (twice_r + 1);
}

int main(int argc, char **argv) {
    std::uint32_t count = 0;
    auto run = [&](std::uint32_t x) {
        ++count;
        if (check(x)) return true;
        std::printf("wrong SQRT.S result or flags for %08x\n", x);
        return false;
    };
    for (unsigned exp = 0; exp <= 255; ++exp)
        for (auto sign : {0u, 0x80000000u})
            for (auto frac : {0u, 1u, 2u, 0x3fffffu, 0x400000u, 0x7ffffeu, 0x7fffffu})
                if (!run(sign | (exp << 23) | frac)) return 1;
    // Keep everyday CI small; release verification can exhaust all effective
    // radicands (the unbiased exponent matters only through its parity).
    const bool full = argc == 2 && std::string_view(argv[1]) == "--exhaustive";
    for (unsigned parity = 0; parity < 2; ++parity)
        for (unsigned frac = 0; frac < 0x800000u; frac += full ? 1u : 127u)
            if (!run(((127u + parity) << 23) | frac)) return 1;
    std::printf("%u integer SQRT.S certificates passed\n", count);
    return 0;
}

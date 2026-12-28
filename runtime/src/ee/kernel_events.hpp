#pragma once
#include <cstdint>

namespace ps2::kernel {
// The console profile uses screen type in bits 1..2 and the extended
// language flag, version and language number only for nonzero languages.
constexpr std::uint32_t console_profile(bool wide, unsigned language) noexcept {
    language &= 31u;
    return (wide ? 2u << 1 : 0u) |
           (language ? (1u << 4) | (2u << 13) | (language << 16) : 0u);
}

struct VSyncFlag {
    std::uint32_t flag{}, data{};
    void signal(auto store_word, auto store_doubleword, auto status) {
        if (!flag) return;
        store_word(flag, 1u);
        if (data) store_doubleword(data, status());
        *this = {};
    }
};

// A handler owns the live registers. Retain requests made by its syscalls
// until the interrupted thread has been restored.
inline bool begin_reschedule(bool in_handler, bool &pending) noexcept {
    pending = in_handler;
    return !in_handler;
}

} // namespace ps2::kernel

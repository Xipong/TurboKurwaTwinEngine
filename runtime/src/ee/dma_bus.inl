// Included inside ps2::dmac::bus. The adapter owns the VU1 queue and
// RAM write policy. A scratchpad or VU write must never trigger a RAM watch.
void write_ram(std::uint32_t at, const std::uint8_t *bytes, std::size_t n, const char *via);

std::uint8_t *vu_window(std::uint32_t address, bool write) {
    if ((address & 0x7FFF0000u) != 0x11000000u) return nullptr;
    const std::uint32_t area = (address >> 12) & 0xFu;
    if (area >= 0x8u) return vu1_window(address, write);
    switch (area) {
    case 0x0: if (write) vu::code_changed(); return g_vu0_code + (address & 0xFF0u);
    case 0x4: return g_vu0_mem + (address & 0xFF0u);
    default: return nullptr;
    }
}

const std::uint8_t *source(std::uint32_t address,std::size_t bytes=16) {
    if (address & 0x80000000u) return g_spr+(address & (kScratchpadSize - 1));
    if (const std::uint8_t *vu = vu_window(address, false)) [[unlikely]] return vu;
    return ram_access_range(address & (kRamSize - 16),bytes);
}

void write_qword(std::uint32_t address, const std::uint8_t *bytes, const char *via) {
    if (address & 0x80000000u) {
        std::memcpy(g_spr + (address & (kScratchpadSize - 1)), bytes, 16);
    } else if (auto *vu = vu_window(address, true)) [[unlikely]] {
        std::memcpy(vu, bytes, 16);
    } else {
        write_ram(address & (kRamSize - 16), bytes, 16, via);
    }
}

// Included inside ps2::dmac::bus. The adapter owns the VU1 queue and
// RAM write policy. A scratchpad or VU write must never trigger a RAM watch.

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
        copy_to_ram(address & (kRamSize - 16), bytes, 16, via);
    }
}

// Group only contiguous quadwords from the same mapping. In particular,
// a scratchpad or VU write never publishes a masked alias in EE RAM.
template<class Read, class Publish>
void read_image(std::uint32_t address, std::uint32_t qwc, Read read, Publish publish) {
    while (qwc) {
        std::uint32_t n = 1;
        if (address & 0x80000000u) {
            const auto offset = address & (kScratchpadSize - 16);
            n = std::min(qwc, (kScratchpadSize - offset) / 16);
            read(g_spr + offset, n);
        } else if (auto *vu = vu_window(address, true)) {
            const auto size = (address & 0x8000u) ? 16384u : 4096u;
            n = std::min(qwc, (size - (address & (size - 16))) / 16);
            read(vu, n);
        } else {
            const auto offset = address & (kRamSize - 16);
            // A mirror can reach a VU window. All device boundaries are
            // page aligned, so keep mirrored batches inside their page.
            const auto room = address < kRamSize ? kRamSize - offset : 4096u - (offset & 4095u);
            n = std::min(qwc, room / 16);
            read(ram_access_range(offset, n * 16), n);
            publish(offset, n * 16, "dma:read_image");
        }
        address += n * 16;
        qwc -= n;
    }
}

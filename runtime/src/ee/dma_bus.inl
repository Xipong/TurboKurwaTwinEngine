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

const std::uint8_t *source(std::uint32_t address, std::size_t bytes = 16) {
    if (address & 0x80000000u) return g_spr + (address & (kScratchpadSize - 16));
    if (const std::uint8_t *vu = vu_window(address, false)) [[unlikely]] return vu;
    return ram_access_range(address & (kRamSize - 16),bytes);
}

// A mirror can reach a VU window. All device boundaries are page
// aligned, so keep mirrored batches inside their page in both directions.
constexpr std::uint32_t ram_room(std::uint32_t address) {
    return address < kRamSize ? kRamSize - (address & ~15u) : 4096u - (address & 0xff0u);
}

const std::uint8_t *payload(int ch, std::uint32_t address, std::uint32_t qwc) {
    const auto bytes = static_cast<std::size_t>(qwc) * 16;
    // Snapshot aliasing SPR writes, VU memory and discontinuous mappings.
    // Never observe a RAM span beyond the first change of mapping.
    if (ch != 9) {
        if (address & 0x80000000u) {
            if (bytes <= kScratchpadSize - (address & (kScratchpadSize - 16))) return source(address, bytes);
        } else if ((address & 0xffff0000u) != 0x11000000u && bytes <= ram_room(address)) {
            return source(address, bytes);
        }
    }
    static std::vector<std::uint8_t> buffer;
    buffer.resize(bytes);
    for (std::uint32_t i = 0; i < qwc; ++i)
        std::memcpy(buffer.data() + i * 16, source(address + i * 16), 16);
    return buffer.data();
}

void write_qword(std::uint32_t address, const std::uint8_t *bytes, const char *via) {
    if (address & 0x80000000u) {
        std::memcpy(g_spr + (address & (kScratchpadSize - 16)), bytes, 16);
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
            n = std::min(qwc, ram_room(address) / 16);
            read(ram_access_range(offset, n * 16), n);
            publish(offset, n * 16, "dma:read_image");
        }
        address += n * 16;
        qwc -= n;
    }
}

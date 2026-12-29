// Included inside ps2 for a synchronous mapping with porting diagnostics.
// A watchpoint for porting work: PS2_WATCH=base,len makes every write into
// that range of main memory print itself, guest store or bulk copy, with the
// frame and the cpu state at the time.
bool g_watch_on = false;
static std::uint32_t g_watch_base = 0, g_watch_end = 0;

void init_watch() {
    g_watch_on = false;
    if (const char *spec = std::getenv("PS2_WATCH")) {
        std::uint32_t base = 0, len = 0;
        if (std::sscanf(spec, "%x,%x", &base, &len) == 2 && len) {
            g_watch_base = base & (kRamSize - 1);
            g_watch_end = g_watch_base + std::min(len, kRamSize - g_watch_base);
            g_watch_on = true;
            std::fprintf(stderr, "[watch] writes to 0x%08X..0x%08X will print\n", g_watch_base, g_watch_end);
        }
    }
}

// Keep diagnostics outside the generated EE store path. A wide store may
// begin before a watched word and still replace it, also via a RAM mirror.
[[gnu::cold, gnu::noinline]] void watch_store(std::uint32_t a, const void *value, std::uint32_t bytes, const char *via) {
    if (a >= g_watch_end || a + bytes <= g_watch_base) return;
    for (std::uint32_t off = 0; off < bytes && a + off < g_watch_end; off += 4) {
        const auto n = std::min({4u, bytes - off, kRamSize - a - off});
        if (a + off + n <= g_watch_base) continue;
        std::uint32_t v = 0, was = 0;
        std::memcpy(&v, static_cast<const std::uint8_t *>(value) + off, n);
        std::memcpy(&was, ram_access_range(a + off, n), n);
        std::fprintf(stderr, "[watch] frame %llu: write %08X = %08X (was %08X) via %s, pc 0x%08X ra 0x%08X\n",
                     static_cast<unsigned long long>(frame_count()), a + off, v, was, via, g_cpu.pc, g_cpu.r[31].w[0]);
    }
    static const bool regs = std::getenv("PS2_WATCH_REGS") != nullptr;  // PS2_WATCH_REGS=1: also a0-a3, s0-s7 and sp at each write
    if (regs) {
        std::fprintf(stderr, "[watch]   a0-a3");
        for (int i = 4; i < 8; ++i) std::fprintf(stderr, " %08X", g_cpu.r[i].w[0]);
        std::fprintf(stderr, " s0-s7");
        for (int i = 16; i < 24; ++i) std::fprintf(stderr, " %08X", g_cpu.r[i].w[0]);
        std::fprintf(stderr, " sp %08X\n", g_cpu.r[29].w[0]);
    }
}

void watch_span(std::uint32_t a, std::uint32_t n, const char *via) {
    if (!g_watch_on || !n) return;
    const std::uint32_t s = a & (kRamSize - 1);
    const auto first = std::max(s, g_watch_base);
    const auto end = std::min(s + std::min(n, kRamSize - s), g_watch_end);
    if (first >= end) return;
    for (std::uint32_t k = first & ~3u; k < end; k += 4) {
        std::uint32_t v;
        std::memcpy(&v, ram_access_range(k, 4), 4);
        std::fprintf(stderr, "[watch] frame %llu: span from %08X: word %08X = %08X via %s, pc 0x%08X\n",
                     static_cast<unsigned long long>(frame_count()), a, k, v, via, g_cpu.pc);
    }
}

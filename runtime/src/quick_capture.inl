// Included once inside ps2::quick after the graphics adapter.
// The display owner decides whether to queue a read or serve it synchronously.
constexpr unsigned kSave = 1, kLoad = 2, kReport = 4;

std::atomic<unsigned> g_requests{0};
std::int64_t g_asked_at = 0; // guarded by g_shot_lock

// A timed-out read can finish after the next keypress. Keep pixels and
// completion together so a late result can only reach its own report.
struct ReportShot {
    bool pending = true; // guarded by g_shot_lock until the graphics owner starts the read
    std::vector<std::uint32_t> pixels;
    std::uint32_t width{}, height{};
    std::promise<bool> done;

    void read(const ReportPicture &picture) {
        bool ok = false;
        try { ok = read_report_picture(picture, pixels, width, height); }
        catch (const std::exception &error) {
            std::fprintf(stderr, "[keys] report picture unavailable: %s\n", error.what());
        }
        done.set_value(ok);
    }
};

std::atomic<bool> g_shot_wanted{false};
std::mutex g_shot_lock;
std::shared_ptr<ReportShot> g_shot;

void post_request(unsigned bit) {
    std::lock_guard hold(g_shot_lock);
    if (bit & kReport) {
        g_shot = std::make_shared<ReportShot>();
        g_shot_wanted = true;
    }
    if (g_requests.fetch_or(bit) == 0) g_asked_at = now_ms();
}

// Claim the key and its picture together, before serializing RAM. Keep the
// current slot available for on_present and for a busy checkpoint's retry.
std::pair<unsigned, std::shared_ptr<ReportShot>> claim_locked() {
    const unsigned bits = g_requests.exchange(0);
    return {bits, bits & kReport ? g_shot : nullptr};
}

std::pair<unsigned, std::shared_ptr<ReportShot>> claim_requests() {
    std::lock_guard hold(g_shot_lock);
    return claim_locked();
}

// The watchdog runs on the window thread. If the window was blocked, give
// the game a full interval after it resumes. Check and claim under one lock
// so a new keypress cannot inherit the deadline of an already serviced key.
std::pair<unsigned, std::shared_ptr<ReportShot>> claim_expired(std::int64_t now) {
    static std::int64_t last_call = 0;
    const bool stalled = last_call && now - last_call > 1000;
    last_call = now;
    if (!g_requests.load(std::memory_order_relaxed)) return {};
    std::lock_guard hold(g_shot_lock);
    if (stalled) g_asked_at = now;
    if (now - g_asked_at < kGiveUpMs) return {};
    return claim_locked();
}

// The graphics owner can capture the next selected picture while EE is
// still working, even when only the window watchdog can finish the report.
void on_present(const ReportPicture &picture) {
    if (!g_shot_wanted.load(std::memory_order_relaxed) || !valid_picture(picture)) return;
    std::shared_ptr<ReportShot> shot;
    {
        std::lock_guard hold(g_shot_lock);
        if (!g_shot_wanted.exchange(false)) return;
        shot = g_shot;
        shot->pending = false;
    }
    shot->read(picture);
}

bool take_picture(const std::shared_ptr<ReportShot> &shot, std::vector<std::uint32_t> &pixels,
                  std::uint32_t &w, std::uint32_t &h, bool emergency) {
    if (!shot) return false;
    bool pending;
    {
        std::lock_guard hold(g_shot_lock);
        pending = shot->pending;
        if (shot == g_shot) {
            g_shot.reset();
            g_shot_wanted = false;
        }
    }
    if (pending) {
        // SDL owns neither the EE producer nor the GPU. Never wait for
        // another emulated frame while the EE is here writing its report.
        if (emergency) return false;
        if (!queue_picture([weak = std::weak_ptr(shot)](const auto &picture) {
                if (auto request = weak.lock()) request->read(picture);
            })) {
            return current_picture(pixels, w, h);
        }
    }
    auto done = shot->done.get_future();
    if (done.wait_for(std::chrono::milliseconds(500)) != std::future_status::ready || !done.get()) return false;
    pixels = std::move(shot->pixels);
    w = shot->width;
    h = shot->height;
    return true;
}

// A PNG with the pixels as they are: the data is stored in the zlib stream without compression, which needs no library. About
// 0.9 MB for a normal picture.
std::vector<std::uint8_t> make_png(const std::uint32_t *rgba, std::uint32_t w, std::uint32_t h) {
    // Check bounds before multiplying dimensions or looking at any pixels.
    if (!rgba || !w || !h || (std::uint64_t(w) * 3 + 1) > 0x7fffffffu / h)
        throw std::length_error("invalid report picture size");
    const std::size_t stride = std::size_t(w) * 3 + 1;
    const std::size_t raw = stride * h;
    const std::size_t idat = 2 + raw + 5 * ((raw + 65534) / 65535) + 4;
    if (idat > 0x7fffffffu) throw std::length_error("screenshot exceeds one PNG chunk");
    std::vector<std::uint8_t> png;
    png.reserve(57 + idat); // signature, IHDR, IDAT framing and IEND
    png.insert(png.end(), {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A});
    const auto be32 = [&](std::uint32_t v) {
        for (int shift = 24; shift >= 0; shift -= 8) png.push_back(static_cast<std::uint8_t>(v >> shift));
    };
    const auto chunk = [&](const char *type, std::uint32_t length, auto emit) {
        be32(length);
        const auto start = png.size();
        png.insert(png.end(), type, type + 4);
        emit();
        be32(crc32(std::span(png).subspan(start)));
    };
    chunk("IHDR", 13, [&] {
        be32(w);
        be32(h);
        png.insert(png.end(), {8, 2, 0, 0, 0});
    });
    chunk("IDAT", static_cast<std::uint32_t>(idat), [&] {
        png.insert(png.end(), {0x78, 0x01});
        std::vector<std::uint8_t> row(stride); // byte zero selects no filter
        std::uint64_t a = 1, b = 0;
        std::size_t left = raw, block = 0;
        for (std::size_t y = 0; y < h; ++y) {
            pack_rgb(row.data() + 1, reinterpret_cast<const std::uint8_t *>(rgba + y * w), w);
            for (std::size_t x = 0; x < stride;) {
                if (!block) {
                    block = std::min<std::size_t>(65535, left);
                    png.push_back(block == left);
                    for (auto v : {block, ~block}) {
                        png.push_back(static_cast<std::uint8_t>(v));
                        png.push_back(static_cast<std::uint8_t>(v >> 8));
                    }
                }
                const auto n = std::min(block, stride - x);
                const auto *src = row.data() + x;
                png.insert(png.end(), src, src + n);
                // At most 65535 bytes between reductions, safe in 64 bits.
                for (std::size_t i = 0; i < n; ++i) { a += src[i]; b += a; }
                a %= 65521;
                b %= 65521;
                left -= n;
                block -= n;
                x += n;
            }
        }
        be32(static_cast<std::uint32_t>((b << 16) | a));
    });
    chunk("IEND", 0, [] {});
    return png;
}

// Included by the EE owner inside ps2. Game resources and the scene surround
// one machine layout. Preflight never mutates the running timeline.
namespace {

template<class Layout>
void checkpoint_prefix(state::Stream &s, const Layout &layout, bool restore) {
    const char *tag = "PS2STATE";
    if constexpr (requires { layout.magic(); }) tag = layout.magic();
    s.tag(tag);
    auto version = state::current_version;
    s.pod(version);
    if (version != state::current_version)
        throw std::runtime_error("checkpoint version is unsupported by this player");
    if constexpr (requires { layout.resources(s, restore); }) layout.resources(s, restore);
    s.tag("ee");
}

void prepare_file_load() {
    // The external card is never rolled back with the machine.
    if (!iop::sio2::flush_cards_now(false))
        throw std::runtime_error("cannot persist memory card before load");
}

template<class Layout>
state::MemorySeed checkpoint_seed(const Layout &layout) {
    if constexpr (requires { layout.memory_seed(); }) return layout.memory_seed();
    return {};
}

template<class Layout>
void machine_state(state::Stream &s, Layout layout) {
    checkpoint_prefix(s, layout, true);
    layout.before_memory(s.loading());
    s.pod(g_cpu);
    const auto seed = checkpoint_seed(layout);
    if (s.loading()) replace_ram_image([&](auto *ram, auto bytes) { s.memory({ram, bytes}, seed); });
    else s.memory({ram_access_all(), kRamSize}, seed);
    s.memory({g_spr, kScratchpadSize});
    scheduling_state(s);
    if (s.loading()) {
        if constexpr (requires { layout.restored_clock(); }) layout.restored_clock();
        g_observed_frame.store(g_frames, std::memory_order_relaxed);
    }
    kernel::state(s);
    hw::state(s);
    dmac::state(s);
    if constexpr (requires { layout.before_vif(); }) layout.before_vif();
    vif::state(s);
    vu::state(s);
    if constexpr (requires { layout.before_ipu(s); }) layout.before_ipu(s);
    ipu::state(s);
    layout.graphics(s);
    iop::state(s);
    if constexpr (requires { layout.after_iop(s); }) layout.after_iop(s);
    sif::state(s);
    if constexpr (requires { layout.trailing(s); }) layout.trailing(s);
    s.tag("end");
    if constexpr (requires { layout.restored(); })
        if (s.loading()) layout.restored();
}

void preflight_state_load(const std::uint8_t *data, std::size_t size, MachineCheckpoint layout={}) {
    constexpr char end_tag[8] = "end";
    if (!data || size < sizeof end_tag) throw std::runtime_error("state file is truncated");
    if (std::memcmp(data + size - sizeof end_tag, end_tag, sizeof end_tag) != 0)
        throw std::runtime_error("state file is missing its end tag");
    // Parse the entire admission prefix without retiring live resources,
    // flushing a card or mutating the CPU. The full reader validates the tail.
    state::Reader prefix(data, size);
    checkpoint_prefix(prefix, layout, false);
    prefix.skip(sizeof(Cpu));
    prefix.skip_memory(kRamSize, checkpoint_seed(layout));
    prefix.skip_memory(kScratchpadSize);
    prefix.require_remaining(sizeof end_tag);
}

// All saves run on the EE owner. Reserve once even for --save-state.
void capture_checkpoint(state::Writer &w, MachineCheckpoint layout={}) {
    static std::size_t hint = 48u << 20;
    w.out.reserve(hint);
    machine_state(w, layout);
    hint = w.out.size() + (1u << 20);
}

bool restore_checkpoint(const std::uint8_t *data, std::size_t size, MachineCheckpoint layout={}) {
    try {
        state::Reader r(data, size);
        machine_state(r, layout);
        r.require_end();
        g_resumed = true;
        std::fprintf(stderr, "[state] loaded frame %llu\n", static_cast<unsigned long long>(g_frames));
        return true;
    } catch (const std::exception &e) {
        std::fprintf(stderr, "[state] cannot load: %s\n", e.what());
        return false;
    }
}

} // namespace

bool save_state(const std::string &path) {
    try {
        state::Writer w;
        capture_checkpoint(w);
        // temp file + rename: a crash, a kill or a full disk during the write keeps the state that was there before
        std::string why;
        if (!os::replace_file(path, w.out.data(), w.out.size(), &why)) throw std::runtime_error(why);
        std::fprintf(stderr, "[state] saved frame %llu to %s (%zu KB)\n", static_cast<unsigned long long>(g_frames), path.c_str(), w.out.size() >> 10);
        return true;
    } catch (const std::exception &e) {
        std::fprintf(stderr, "[state] cannot save: %s\n", e.what());
        return false;
    }
}

bool load_state(const std::uint8_t *data, std::size_t size) {
    try {
        preflight_state_load(data, size);
        prepare_file_load();
    } catch (const std::exception &e) {
        std::fprintf(stderr, "[state] cannot load: %s\n", e.what());
        return false;
    }
    return restore_checkpoint(data, size);
}

bool load_state(const std::string &path) {
    std::vector<std::uint8_t> data;
    if (!quick::read_whole(os::path(path), data)) {
        std::fprintf(stderr, "[state] cannot read %s\n", path.c_str());
        return false;
    }
    if (!load_state(data.data(), data.size())) return false;
    quick::card_note(os::path(path));  // a state made by a quick key has a copy of its memory card beside it; says so if the card differs
    return true;
}

bool load_elf(const std::string &path, std::uint32_t &entry) {
    std::vector<std::uint8_t> data;
    return quick::read_whole(os::path(path), data) && load_elf(data, entry);
}

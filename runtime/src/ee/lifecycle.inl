// Compiled once inside ps2, after the boot, controller and device bindings.
namespace {
void latch_pads() { latch_ports(ControllerPorts{}); }
void vblank() { publish_vblank<VideoHooks>(); }
} // namespace

bool preempt(Cpu &c) {
    if (g_restart_pending) return true;
    refill(c, run_due_events());
    return halted() || g_state_request || kernel::must_unwind();
}

bool load_program(ee::Program program, std::uint32_t &entry) {
    Boot hooks{};
    return !program.regions.empty() && ee::install_program(program, entry, hooks, ee::ImageMode::overlay);
}

bool load_elf(std::span<const std::uint8_t> data, std::uint32_t &entry) {
    Boot hooks{};
    return ee::install_program(data, entry, hooks, ee::ImageMode::overlay);
}

void boot(std::uint32_t entry, const std::vector<std::string> &args) {
    start_process(entry, args, Boot{}, ee::ImageMode::overlay);
}

int run() { return run_ee<MachineHooks>(); }

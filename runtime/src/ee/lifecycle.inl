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
    return !program.regions.empty() && install_program(program, entry, Boot{});
}

bool load_elf(std::span<const std::uint8_t> data, std::uint32_t &entry) {
    return install_program(data, entry, Boot{});
}

void boot(std::uint32_t entry, const std::vector<std::string> &args) {
    start_process(entry, args, Boot{});
}

int run() { return run_ee<MachineHooks>(); }

#pragma once

#include "ps2/cpu.hpp"

#include <cstdint>
#include <functional>
#include <stdexcept>

namespace ps2::state {
class Stream;
}

namespace ps2::kernel {

// A later EE frame can resolve this checkpoint failure.
struct CheckpointBusy final : std::runtime_error {
    explicit CheckpointBusy(const char *reason = "the EE is inside an interrupt handler") : std::runtime_error(reason) {}
};

void state(ps2::state::Stream &s);
std::function<void()> alarm_action(int id);

void reset();
void start_main_thread(std::uint32_t entry, std::uint32_t gp, std::uint32_t argc, std::uint32_t argv);
void handle_syscall(Cpu &c, std::uint32_t pc);
void service(Cpu &c);
bool must_unwind();
bool in_handler();
bool interruptible();
int current_thread();
// Host-only incarnation; does not serialize or reuse guest thread slots.
struct Incarnation { std::uint64_t machine{}, thread{}; };
Incarnation current_incarnation() noexcept;
void on_vblank_start();
void wake_idle();
void wait_for_sif_server(Cpu &c, std::uint32_t sid);
void wake_sif_server(std::uint32_t sid);
void wait_for_voice_transfer(Cpu &c);
void wake_voice_transfer();
void dump();

// Diagnostic display-buffer change counts. Neither call changes the native
// simulation clock or suspends game threads.
void pace_picture();
void pace_report();

}

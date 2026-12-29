// A trace names the RPC server behind each EE endpoint. The summary
// counts calls per registered server and excludes unknown endpoints.
#include "file_rpc.hpp"
#include "iop/iop.hpp"
#include "iop/kernel.hpp"
#include "iop/sif.hpp"
#include "ps2/memory.hpp"
#include "ps2/system.hpp"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

namespace {
namespace iop = ps2::iop;
namespace sif = ps2::sif;

int failed = 0;
void check(bool ok, const char *message) {
    // The test uses stderr to capture the runtime trace.
    if (!ok) { ++failed; std::printf("FAIL: %s\n", message); }
}

bool has(const std::string &text, const std::string &part) { return text.find(part) != std::string::npos; }

std::string hex(std::uint32_t v) {
    char buffer[16];
    std::snprintf(buffer, sizeof buffer, "0x%08X", v);
    return buffer;
}

} // namespace

int main() {
    using file_rpc::ee_call;
    using file_rpc::kXor;
    iop::reset();
    ps2::g_options.trace_iop_modules = true;
    iop::kernel::g_trace_modules = true;

    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto capture = std::filesystem::temp_directory_path() / ("ps2-sif-" + std::to_string(stamp) + ".txt");
    if (!std::freopen(capture.string().c_str(), "w", stderr)) {
        std::printf("cannot open %s\n", capture.string().c_str());
        return 1;
    }

    constexpr std::uint32_t kHeap = 0x80000003u, kReady = 0x8000059Au, kNobody = 0x7F000001u;
    ee_call(kHeap ^ kXor, 5, 4, 4);   // sceSifQueryMemSize: the IOP heap, twice
    ee_call(kHeap ^ kXor, 5, 4, 4);
    ee_call(kReady ^ kXor, 0, 4, 4);  // the disc-ready server, once
    ee_call(kNobody ^ kXor, 1, 4, 4); // a server nobody registered
    iop::run(16384);
    sif::dump();
    std::fclose(stderr);
    std::ostringstream text;
    text << std::ifstream(capture).rdbuf();
    std::filesystem::remove(capture);
    const std::string log = text.str();

    check(has(log, "call endpoint " + hex(kHeap ^ kXor) + " (server " + hex(kHeap) + ") fn 5"), "a call to the IOP heap names its server");
    check(has(log, "call endpoint " + hex(kReady ^ kXor) + " (server " + hex(kReady) + ") fn 0"), "a call to the disc-ready server names its server");
    check(has(log, "call endpoint " + hex(kNobody ^ kXor) + " (unknown server) fn 1"), "a call to an endpoint nobody serves says so");
    check(has(log, "EE calls by server id: " + hex(kHeap) + " x2 " + hex(kReady) + " x1\n"), "the summary counts the calls per server id");
    check(!has(log, hex(kNobody) + " x"), "a call to an unknown endpoint is not counted as a call to a server");

    std::printf("SIF call log: %d failed\n", failed);
    return failed ? 1 : 0;
}

// Sample the calling emulation thread on Windows. The same PS2_PROFILE
// and PS2_PROFILE_FROM switches select the Linux profiler. Windows reports
// function names directly from the executable's COFF table and DLL exports.

#include "profile.hpp"
#include "profile_symbols_win.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <timeapi.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cxxabi.h>
#include <iterator>
#include <map>
#include <string>
#include <thread>
#include <vector>

namespace {

struct Sample {
    std::uintptr_t pc, caller, caller2, caller3;
};

constexpr std::size_t kMaxSamples = 1'000'000;  // About 15 minutes at 1 ms per sample.
HANDLE g_target = nullptr;
std::atomic<bool> g_running{false};
std::thread g_thread;
std::vector<Sample> g_samples;
std::atomic<std::size_t> g_count{0};
bool g_armed = false;

void sampler(host_profile::Image image) {
    timeBeginPeriod(1);
    while (g_running.load(std::memory_order_relaxed)) {
        Sample s{};
        bool got = false;
        // nothing that can take a lock (malloc, stdio) may run between Suspend and Resume: the target may hold it
        if (SuspendThread(g_target) != static_cast<DWORD>(-1)) {
            CONTEXT c{};
            c.ContextFlags = CONTEXT_FULL;
            if (GetThreadContext(g_target, &c)) {
                s.pc = static_cast<std::uintptr_t>(c.Rip);
                // Outside ps2run.exe (a system library: a wait, a copy, a clock): walk the stack with the libraries' unwind tables up to
                // the first return address inside ps2run.exe, so the sample can be charged to the function of ours that called it.
                // Only reads memory; the stack cannot change while the thread is stopped.
                // The two callers above that (caller2, caller3) say who called a library helper of ours (std::filesystem, operator new).
                if (!image.contains(s.pc)) {
                    CONTEXT u = c;
                    const auto up = [&u]() {
                        DWORD64 base = 0;
                        PRUNTIME_FUNCTION entry = RtlLookupFunctionEntry(u.Rip, &base, nullptr);
                        if (entry) {
                            void *handler_data = nullptr;
                            DWORD64 frame = 0;
                            RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, u.Rip, entry, &u, &handler_data, &frame, nullptr);
                        } else {  // a leaf function: the return address is on top of the stack
                            DWORD64 top = 0;
                            SIZE_T read = 0;
                            if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(u.Rsp), &top, sizeof top, &read) || read != sizeof top) return false;
                            u.Rip = top;
                            u.Rsp += 8;
                        }
                        return u.Rip != 0;
                    };
                    for (int depth = 0; depth < 16 && up(); ++depth)
                        if (image.contains(u.Rip)) {
                            s.caller = static_cast<std::uintptr_t>(u.Rip);
                            if (up() && image.contains(u.Rip)) {
                                s.caller2 = static_cast<std::uintptr_t>(u.Rip);
                                if (up() && image.contains(u.Rip)) s.caller3 = static_cast<std::uintptr_t>(u.Rip);
                            }
                            break;
                        }
                }
                got = true;
            }
            ResumeThread(g_target);
        }
        const std::size_t n = g_count.load(std::memory_order_relaxed);
        if (got && n < g_samples.size()) {
            g_samples[n] = s;
            g_count.store(n + 1, std::memory_order_relaxed);
        }
        Sleep(1);
    }
    timeEndPeriod(1);
}

void arm() {
    if (g_armed) return;
    g_armed = true;
    // a real handle of the calling (emulation) thread: GetCurrentThread() is only a placeholder
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &g_target,
                         THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, 0)) {
        std::fprintf(stderr, "[profile] cannot open the emulation thread (error %lu)\n", GetLastError());
        return;
    }
    g_samples.assign(kMaxSamples, Sample{});
    g_running.store(true);
    g_thread = std::thread(sampler, host_profile::Image{});
}

std::string demangle(const char *name) {
    int status = 0;
    char *text = abi::__cxa_demangle(name, nullptr, nullptr, &status);
    std::string out = status == 0 && text ? text : name;
    std::free(text);
    return out;
}

// The exported function of a loaded DLL at or below an address (its nearest export: a guess for unexported code), "?" when none
std::string export_below(HMODULE module, std::uintptr_t address) {
    const auto *base = reinterpret_cast<const unsigned char *>(module);
    const auto *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(base);
    const auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS *>(base + dos->e_lfanew);
    const IMAGE_DATA_DIRECTORY &dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (!dir.VirtualAddress || !dir.Size) return "?";
    const auto *exports = reinterpret_cast<const IMAGE_EXPORT_DIRECTORY *>(base + dir.VirtualAddress);
    const auto *functions = reinterpret_cast<const DWORD *>(base + exports->AddressOfFunctions);
    const auto *names = reinterpret_cast<const DWORD *>(base + exports->AddressOfNames);
    const auto *ordinals = reinterpret_cast<const WORD *>(base + exports->AddressOfNameOrdinals);
    const auto rva = static_cast<DWORD>(address - reinterpret_cast<std::uintptr_t>(base));
    DWORD best = 0;
    const char *best_name = nullptr;
    for (DWORD i = 0; i < exports->NumberOfNames; ++i) {
        const DWORD f = functions[ordinals[i]];
        if (f <= rva && f >= best && !(f >= dir.VirtualAddress && f < dir.VirtualAddress + dir.Size)) {  // not a forwarder string
            best = f;
            best_name = reinterpret_cast<const char *>(base + names[i]);
        }
    }
    return best_name ? best_name : "?";
}

} // namespace

namespace host_profile {
Image::Image() {
    const auto *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(GetModuleHandleA(nullptr));
    const auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS *>(reinterpret_cast<const char *>(dos) + dos->e_lfanew);
    begin = reinterpret_cast<std::uintptr_t>(dos);
    end = begin + nt->OptionalHeader.SizeOfImage;
}

Symbols::Symbols() {
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::FILE *f = _wfopen(path, L"rb");
    if (!f) return;
    std::fseek(f, 0, SEEK_END);
    const long size = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    std::vector<unsigned char> file(static_cast<std::size_t>(size));
    const bool ok = size > 0 && std::fread(file.data(), 1, file.size(), f) == file.size();
    std::fclose(f);
    if (!ok) return;
    const auto u32 = [&](std::size_t at) { std::uint32_t v = 0; if (at + 4 <= file.size()) std::memcpy(&v, &file[at], 4); return v; };
    const auto u16 = [&](std::size_t at) { std::uint16_t v = 0; if (at + 2 <= file.size()) std::memcpy(&v, &file[at], 2); return v; };
    const std::size_t pe = u32(0x3C);
    const std::size_t sections = u16(pe + 6), optional = u16(pe + 20);
    const std::size_t table = u32(pe + 12), count = u32(pe + 16);
    if (!table || !count || table + count * 18 > file.size()) return;
    const std::size_t first_section = pe + 24 + optional, strings = table + count * 18;
    for (std::size_t i = 0; i < count;) {
        const std::size_t at = table + i * 18;
        const std::size_t aux = file[at + 17];
        const int section = static_cast<std::int16_t>(u16(at + 12));
        const unsigned storage = file[at + 16];
        i += 1 + aux;
        if (section <= 0 || static_cast<std::size_t>(section) > sections || (storage != 2 && storage != 3)) continue;
        const std::size_t header = first_section + static_cast<std::size_t>(section - 1) * 40;
        if (!(u32(header + 36) & 0x20000000u)) continue;  // not in a section with code
        std::string name;
        if (u32(at) == 0) {
            const std::size_t offset = strings + u32(at + 4);
            if (offset < file.size()) name = reinterpret_cast<const char *>(&file[offset]);
        } else {
            name.assign(reinterpret_cast<const char *>(&file[at]), strnlen(reinterpret_cast<const char *>(&file[at]), 8));
        }
        symbols.push_back({u32(header + 12) + u32(at + 8), std::move(name)});
    }
    std::sort(symbols.begin(), symbols.end(), [](const Symbol &a, const Symbol &b) { return a.rva < b.rva; });
}

std::string Symbols::describe(std::uintptr_t address) {
    const auto found = cache.find(address);
    if (found != cache.end()) return found->second;
    std::string text;
    if (image.contains(address)) {
        const auto rva = static_cast<std::uint32_t>(address - image.begin);
        const auto it = std::upper_bound(symbols.begin(), symbols.end(), rva, [](std::uint32_t v, const Symbol &s) { return v < s.rva; });
        if (it != symbols.begin()) {
            text = demangle(std::prev(it)->name.c_str());
        } else {
            char hex[32];
            std::snprintf(hex, sizeof hex, "ps2run+0x%x", rva);
            text = hex;
        }
    } else {
        HMODULE module = nullptr;
        char path[MAX_PATH] = {};
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCSTR>(address), &module) &&
            GetModuleFileNameA(module, path, MAX_PATH)) {
            const std::string full = path;
            text = full.substr(full.find_last_of(R"(\/)") + 1) + "!" + export_below(module, address);
        } else {
            text = "?";
        }
    }
    cache[address] = text;
    return text;
}
} // namespace host_profile

void start_profile(std::uint64_t from_frame) {
    arm_profile_from(from_frame, arm);
}

void write_profile(const char *path) {
    if (g_running.exchange(false) && g_thread.joinable()) g_thread.join();
    if (g_target) {
        CloseHandle(g_target);
        g_target = nullptr;
    }
    const std::size_t total = g_count.load();
    std::FILE *f = std::fopen(path, "w");
    if (!f) return;
    host_profile::Symbols symbols;
    std::map<std::string, std::uint64_t> self, outside, callers, pairs, inclusive, chains;
    std::uint64_t in_program = 0;
    for (std::size_t i = 0; i < total; ++i) {
        const Sample &s = g_samples[i];
        const std::string name = symbols.describe(s.pc);
        if (symbols.image.contains(s.pc)) {
            ++self[name];
            ++inclusive[name];
            ++in_program;
        } else {
            ++outside[name];
            const std::string caller = symbols.image.contains(s.caller) ? symbols.describe(s.caller) : std::string("?");
            ++callers[caller];
            ++inclusive[caller];
            std::string chain = name + "  <-  " + caller;
            ++pairs[chain];
            for (const std::uintptr_t a : {s.caller2, s.caller3})
                if (a) chain += "  <-  " + symbols.describe(a);
            ++chains[chain];
        }
    }
    std::fprintf(f, "# %zu samples of the emulation thread (about one per millisecond of wall time), %llu of them inside ps2run.exe\n", total,
                 static_cast<unsigned long long>(in_program));
    std::fprintf(f, "# percent of all samples, samples, function\n");
    const auto report = [&](const char *title, const auto &counts, std::size_t limit) {
        std::fprintf(f, "\n# %s\n", title);
        std::vector<std::pair<std::string, std::uint64_t>> entries(counts.begin(), counts.end());
        std::sort(entries.begin(), entries.end(), [](const auto &a, const auto &b) { return a.second > b.second; });
        entries.resize(std::min(entries.size(), limit));
        for (const auto &[name, hits] : entries) {
            const double percent = total ? 100.0 * static_cast<double>(hits) / static_cast<double>(total) : 0.0;
            std::fprintf(f, "%5.1f%% %7llu  %s\n", percent, static_cast<unsigned long long>(hits), name.c_str());
        }
    };
    report("where the thread was, in ps2run.exe", self, 60);
    report("where the thread was, outside ps2run.exe (system libraries)", outside, 20);
    report("the function of ps2run.exe that called into the system libraries at those moments (found by unwinding the stack)", callers, 20);
    report("system library function  <-  its caller in ps2run.exe", pairs, 30);
    report("the same with two more callers in ps2run.exe", chains, 30);
    report("functions of ps2run.exe with the system library time they caused added in", inclusive, 60);
    std::fclose(f);
}

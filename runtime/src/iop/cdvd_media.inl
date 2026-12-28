// Shared issue, completion, module loading and state for CDVD media adapters.
#include "iop/cdvd.hpp"
#include "iop/read_publication.hpp"
#include "ps2/state.hpp"
#include <cctype>

namespace ps2::iop {
namespace kernel {

void set_disc_error(std::uint32_t error) { cdvd::drive.error=error; }
std::uint32_t disc_error() { return cdvd::drive.error; }

std::vector<std::uint8_t> read_disc_file(const std::string &path) {
    // Whole modules and small text files keep their existing host allocation
    // bound. Installed data is read exactly, without optical-disc zero padding.
    constexpr std::uint32_t kMaxFile = 64u << 20;
    std::vector<std::uint8_t> data;
    disc::read_file(path, kMaxFile, data);
    return data;
}

namespace cdvd {

void state(ps2::state::Stream &s) {
    s.tag("cdvd");
    s.fields(drive.busy, drive.callback, drive.error);
    s.vec(drive.sync_waiters);
}

template<auto issue, auto deliver>
void install() {
    drive = {};
    register_job(kJobCdRead, [](const Job &job) {
        if (deliver(job)) finish_read();
    });
    install_commands<issue>(def);
}

} // namespace cdvd

bool cd_busy() { return cdvd::drive.busy; }

}

std::int32_t load_module(const std::string &path, const std::string &args, std::function<void(int, int)> done) {
    std::vector<std::uint8_t> data;
    std::string lower = path;
    for (char &ch : lower) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    if (lower.rfind("cdrom", 0) == 0) data = kernel::read_disc_file(path);
    if (data.empty() && lower.rfind("rom0:", 0) != 0) {
        std::fprintf(stderr, "[iop] cannot read module %s\n", path.c_str());
    }
    return load_module_buffer(data, path, args, std::move(done));
}

}

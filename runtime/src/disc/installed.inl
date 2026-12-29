// The adapter supplies the admitted layout and read telemetry. All handles
// retain their original file. Only the emulation owner publishes a new mount.
#include "ps2/installed_disc.hpp"
#include "disc/transfer.hpp"

namespace ps2::disc {
namespace {
std::shared_ptr<InstalledLayout> g_native_layout;
std::uint64_t g_mount = 0;

NativeFile hold_file(const InstalledLayout &layout, std::optional<Entry> file) {
    if (!file || file->directory || !file->component) return {};
    auto source = layout.open_component(file->component - 1);
    if (!source.read || source.size != file->size) return {};
    return {file->mount, source.size,
        [read = std::move(source.read), sector = file->sector, movie = file->movie]
        (std::uint64_t offset, void *out, std::size_t bytes) {
            // ReadScope also owns hitch timing; every consumer records this
            // source read once, at its original component address.
            const ReadScope trace(movie ? "movie-staged" : "disc-component",
                                  std::uint64_t{sector} * kSector + offset, bytes);
            read(offset, out, bytes);
        }};
}

NativeFile hold_file(std::optional<Entry> file) {
    if (!g_native_layout || !file || file->mount != g_mount) return {};
    return hold_file(*g_native_layout, file);
}

} // namespace

bool is_open() { return static_cast<bool>(g_native_layout); }
std::uint64_t mount_revision() { return g_mount; }

NativeRead prepare_sector_read(std::uint32_t sector, std::uint32_t count) {
    if (!g_native_layout) return {};
    return {g_mount, g_native_layout->prepare_file_sectors(sector, count)};
}
bool native_read_current(std::uint64_t mount) {
    return g_native_layout && mount == g_mount;
}

std::optional<std::array<std::uint8_t,32>> component_declared_sha256(const Entry &file) {
    if (!g_native_layout || file.directory || !file.component || file.mount != g_mount)
        return std::nullopt;
    return g_native_layout->component_declared_sha256(file.component - 1);
}

NativeFile open_native_file(const std::string &name) {
    return hold_file(find(name));
}

void read_sectors(std::uint32_t sector, std::uint32_t count, const ByteSink &sink) {
    if (!g_native_layout) throw std::runtime_error("[disc] no installation for sector transfer");
    if (!count) return;
    auto source = g_native_layout->prepare_file_sectors(sector, count);
    if (!source) throw std::runtime_error("[disc] sector transfer outside installed file");
    const auto offset = std::uint64_t{sector} * kSector;
    const auto size = detail::sector_bytes(count);
    const detail::TransferTimer timer("native transfer", offset, size);
    detail::stage(size, sink, [&](void *out) {
        const ReadScope trace("disc-layout", offset, size);
        source(out);
    });
}

bool read_file(const std::string &path, std::size_t limit, std::vector<std::uint8_t> &out) {
    out.clear();
    const auto file = open_native_file(path);
    if (!file.read) return false;
    if (detail::read_whole(file.size, limit, out, [&](void *data, std::size_t bytes) {
            read_native_file(file, 0, data, bytes);
            return bytes;
        })) return true;
    std::fprintf(stderr, "[disc] %s: %llu bytes is too large to load whole (damaged installed data?)\n",
                 path.c_str(), static_cast<unsigned long long>(file.size));
    return false;
}

void read_native_file(const NativeFile &file, std::uint64_t offset, void *out, std::size_t size) {
    if (!file.read || !detail::contains(file.size, offset, size) || (size && !out))
        throw std::runtime_error("[disc] read outside named file");
    if (file.mount && !native_read_current(file.mount))
        throw std::runtime_error("[disc] named file belongs to a different mount");
    if (!size) return;
    const detail::TransferTimer timer("named file read", offset, size);
    file.read(offset, out, size);
}

void read_native_file(const NativeFile &file, std::uint64_t offset, std::size_t size, const ByteSink &sink) {
    if (!detail::contains(file.size, offset, size))
        throw std::runtime_error("[disc] span read outside named file");
    if (!size) return read_native_file(file, offset, nullptr, 0);
    detail::stage(size, sink, [&](void *out) { read_native_file(file, offset, out, size); });
}

std::optional<Entry> find(const std::string &raw) {
    auto file = g_native_layout ? g_native_layout->find(raw) : std::nullopt;
    if (file && file->component) file->mount = g_mount;
    return file;
}

} // namespace ps2::disc

// The adapter supplies the admitted layout and read telemetry. All handles
// retain their original file. Only the emulation owner publishes a new mount.
#include "ps2/installed_disc.hpp"
#include "ps2/at1_hitch_history.hpp"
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

void report_archive_stats() {
    if (g_native_layout) g_native_layout->report_archive_stats();
}

namespace {
std::optional<Entry> installed_movie(const std::string &name) {
    const auto file = find(name);
    return file && file->movie ? file : std::nullopt;
}

}

NativeFile open_native_movie(const std::string &name) {
    return hold_file(installed_movie(name));
}

std::optional<std::uint32_t> native_movie_sector(const std::string &name) {
    const auto file = installed_movie(name);
    if (file) return file->sector;
    return {};
}

namespace {

NativeFile stream_member(const InstalledLayout &layout, std::uint64_t mount, std::uint32_t member) {
    auto source = layout.open_stream_member(member);
    if (source.read) source.mount = mount;
    return source;
}

} // namespace

NativeFile open_native_stream_member(std::uint32_t member) {
    if (!g_native_layout) return {};
    return stream_member(*g_native_layout, g_mount, member);
}

StreamBank prepare_stream_bank() {
    if (!g_native_layout) return {};
    return [layout = g_native_layout, mount = g_mount](std::uint32_t member) {
        return stream_member(*layout, mount, member);
    };
}

std::optional<ArchiveMember> archive_member(std::string_view name) {
    if (!g_native_layout) return {};
    const auto member = g_native_layout->archive_member(name);
    if (!member) return {};
    return ArchiveMember{member->ordinal, member->bytes};
}

ArchiveRead prepare_archive_read(ArchiveMember member) {
    if (!g_native_layout || !member.bytes) return {};
    return {g_mount, [layout = g_native_layout, member] {
        const hitch_history::Scope read("archive-resource", "native-io", 0, member.ordinal, member.bytes,
                                      std::chrono::milliseconds(1));
        return layout->archive_resource({member.ordinal, member.bytes});
    }};
}

std::function<void()> prepare_archive_warm(ArchiveMember member) {
    if (!g_native_layout) return {};
    return g_native_layout->prepare_archive_warm({member.ordinal, member.bytes});
}

static AssetBytes read_named(const InstalledLayout &layout, std::string_view name, std::size_t limit) {
    ReadScope trace("rpk-named", 0, 0, name);
    const auto bytes = layout.named_resource(name, limit);
    trace.bytes_read(bytes ? bytes->size() : 0);
    return bytes;
}

AssetBytes named_resource(std::string_view name, std::size_t limit) {
    return g_native_layout ? read_named(*g_native_layout, name, limit) : AssetBytes{};
}

} // namespace ps2::disc

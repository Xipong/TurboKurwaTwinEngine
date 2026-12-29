#pragma once

#include "iop/cdvd.hpp"
#include "iop/sif.hpp"
#include "ps2/memory.hpp"

#include <algorithm>
#include <cstring>

namespace ps2::iop::kernel::cdvdfsv {

// A read the EE asks for is cut to the sectors that reach the end of the memory it goes to (the last one may be partial, as before),
// so a bad count does not ask the host for a buffer of up to 8 TB: up to the end of EE memory, or 2 MiB for the IOP (mirrored).
inline std::uint32_t ee_sectors(std::uint32_t dst, std::uint32_t count) {
    const std::uint32_t most = (ps2::kRamSize - (dst & (ps2::kRamSize - 1)) + disc::kSector - 1) / disc::kSector;
    if (count <= most) return count;
    bad_span("cdvdfsv read to EE", dst, std::uint64_t{count} * disc::kSector, "cut at the end of EE memory");
    return most;
}

// CDVD payloads stop at the physical boundary. RPC parameter words below
// instead wrap around it, including an unaligned word in a mirrored alias.
inline auto ee_sink(const Job &job) {
    const std::uint32_t at = job.c & (ps2::kRamSize - 1);
    const auto bytes = static_cast<std::size_t>(job.b) * disc::kSector;
    const auto admitted = std::min<std::size_t>(bytes, ps2::kRamSize - at);
    return [at, admitted](std::size_t offset, const std::uint8_t *data, std::size_t n) {
        if (offset < admitted)
            copy_to_ram(at + static_cast<std::uint32_t>(offset), data, std::min(n, admitted - offset), "cdvd:read");
    };
}

struct Stream {
    bool active = false;
    std::uint32_t position = 0;
    // sceCdStInit supplies the sector capacity and bank count used by sceCdStStat.
    std::uint32_t capacity = 0;
    std::uint32_t banks = 0;

    // sceCdStStat of a full buffer. cdvdstm.c fills one bank after the other and never the bank the reader is in, so a full buffer holds all
    // banks but one: (banks - 1) times the sectors of a bank.
    std::uint32_t full() const {
        if (!capacity) return 16;
        if (banks < 2) return capacity;
        return (banks - 1) * (capacity / banks);
    }
};
inline Stream stream;

enum class ReadSource { disc, stream };

// Media owns the source, virtual issue time and checkpoint format. A pending
// dispatch keeps the same job and RPC grant. Only a published transfer may ACK.
template<class Media>
class Rpc {
    // A name in EE memory, read byte by byte round the 32 MiB and at most `limit` long, so one without its 0 cannot run past the end of RAM.
    static std::string ee_text(std::uint32_t a, std::size_t limit) {
        std::string s;
        for (std::size_t i = 0; i < limit; ++i) {
            const char ch = static_cast<char>(*ram_access_range((a + i) & (ps2::kRamSize - 1),1));
            if (!ch) break;
            s += ch;
        }
        return s;
    }

    static std::uint32_t ee32(std::uint32_t a) {
        const auto at=a&(ps2::kRamSize-1);
        std::uint32_t v;
        const auto first=std::min<std::size_t>(sizeof v,ps2::kRamSize-at);
        std::memcpy(&v,ram_access_range(at,first),first);
        if(first!=sizeof v)
            std::memcpy(reinterpret_cast<std::uint8_t *>(&v)+first,ram_access_range(0,sizeof v-first),sizeof v-first);
        return v;
    }
    static void write_ee(std::uint32_t address, const void *value, std::size_t size) {
        const auto at=address&(ps2::kRamSize-1);
        const auto first=std::min<std::size_t>(size,ps2::kRamSize-at);
        const auto *bytes=static_cast<const std::uint8_t *>(value);
        copy_to_ram(at, bytes, first, "cdvd:read");
        if(first!=size)copy_to_ram(0, bytes + first, size - first, "cdvd:read");
    }
    static void set_ee32(std::uint32_t a, std::uint32_t v) {write_ee(a,&v,sizeof v);}

    static void complete(const Job &job) {
        if (!Media::publish(job)) {
            schedule(now() + Media::retry_cycles(), job);
            return;
        }
        if (g_trace_hle && job.kind == kJobFsvRead)
            std::fprintf(stderr, "[cdvdfsv] stream write lsn %u count %u to 0x%08X\n", job.a, job.b, job.c);
        sif::complete_call(0x80000595u);
    }

public:
    static void install() {
        stream = {};
        register_job(kJobFsvRead, complete);
        register_job(kJobFsvIopRead, complete);
        sif::register_hle_server(0x80000592u, [](std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t ret, std::uint32_t ret_size) {
            if (ret_size >= 16) set_ee32(ret + 12, 0xFF);
            return true;
        });
        sif::register_hle_server(0x80000593u, [](std::uint32_t method, std::uint32_t args, std::uint32_t, std::uint32_t ret, std::uint32_t ret_size) {
            switch (method) {
            case 0x01: {
                std::array<std::uint8_t, 12> reply{1};
                const auto clock=disc_clock();
                std::copy(clock.begin(),clock.end(),reply.begin()+4);
                write_ee(ret,reply.data(),std::min<std::size_t>(ret_size,reply.size()));
                break;
            }
            case 0x03: set_ee32(ret, 0x14); break;
            case 0x04: set_ee32(ret, disc_error()); break;
            case 0x05: set_ee32(ret, 1); set_ee32(ret + 4, 0); break;
            case 0x0C: set_ee32(ret, stream.active ? 0x12u : 0x0Au); break;
            case 0x16: set_ee32(ret, 1); break;
            case 0x22: set_ee32(ret, 1); break;
            case 0x27: {
                const auto layer = Media::layer1_start();
                set_ee32(ret, 1);
                set_ee32(ret + 4, layer ? 1u : 0u);
                if (ret_size >= 12) set_ee32(ret + 8, layer);
                break;
            }
            default:
                std::fprintf(stderr, "[cdvdfsv] S command 0x%X\n", method);
                set_ee32(ret, 1);
                break;
            }
            (void)args;
            return true;
        });
        sif::register_hle_server(0x80000595u, [](std::uint32_t method, std::uint32_t args, std::uint32_t, std::uint32_t ret, std::uint32_t ret_size) {
            const std::uint32_t sector = ee32(args), dst = ee32(args + 8);
            std::uint32_t count = ee32(args + 4);
            if (g_trace_hle) std::fprintf(stderr, "[cdvdfsv] N 0x%X sector %u count %u to 0x%08X\n", method, sector, count, dst);
            switch (method) {
            case 0x01:
                if (ret_size >= 4) set_ee32(ret, 0);
                count = ee_sectors(dst, count);
                set_disc_error(0);
                Media::issue(Job{kJobFsvRead, sector, count, dst}, ReadSource::disc);
                return false;
            case 0x04: set_ee32(ret, 1); return true;
            case 0x05: return true;
            case 0x08: return Media::seek();
            case 0x09: {
                const std::uint32_t cmd = ee32(args + 12);
                if (g_trace_hle) std::fprintf(stderr, "[cdvdfsv] stream cmd %u (pos %u)\n", cmd, stream.position);
                switch (cmd) {
                case 1: stream.position = sector; stream.active = true; set_ee32(ret, 1); return true;
                case 2: {
                    count = ee_sectors(dst, count);
                    const std::uint32_t pos = stream.position;
                    stream.position += count;
                    set_ee32(ret, count);
                    Media::issue(Job{kJobFsvRead, pos, count, dst}, ReadSource::stream);
                    return false;
                }
                case 3: stream.active = false; set_ee32(ret, 1); return true;
                case 4: case 9: stream.position = sector; set_ee32(ret, 1); return true;
                case 5: stream.capacity = sector; stream.banks = count; set_ee32(ret, 1); return true;
                // sceCdStStat: how many sectors the stream buffer holds now (ps2sdk cdvdstm.c, command 6: the filled banks times the sectors
                // per bank). The disc is always ahead here, so a started stream has its buffer full, a stopped one nothing.
                // This used to answer the lbn field of the call, which is 0, so a game waiting for data in the buffer waited for ever.
                case 6: set_ee32(ret, stream.active ? stream.full() : 0u); return true;
                default: set_ee32(ret, 1); return true;
                }
            }
            case 0x0D:
                if (ret_size >= 4) set_ee32(ret, 0);
                count = iop_disc_sector_count("cdvdfsv read to IOP", dst, count);
                Media::issue(Job{kJobFsvIopRead, sector, count, dst}, ReadSource::disc);
                return false;
            case 0x0E: set_ee32(ret, 2); return true;
            default:
                std::fprintf(stderr, "[cdvdfsv] N command 0x%X\n", method);
                set_ee32(ret, 1);
                return true;
            }
        });
        sif::register_hle_server(0x80000596u, [](std::uint32_t method, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t) {
            return method != 0x01;
        });
        sif::register_hle_server(0x80000597u, [](std::uint32_t, std::uint32_t args, std::uint32_t size, std::uint32_t ret, std::uint32_t) {
            const std::uint32_t offset = size == 0x124 ? 0x20u : 0x24u;
            const std::string path = ee_text((args & (ps2::kRamSize - 1)) + offset, 1024);
            // The 0x12C packet (ps2sdk libcdvd-rpc.h cdvdfsv_rpc4_sz12c_inpacket_t: file, attributes, path, EE address, layer) is
            // sceCdLayerSearchFile; the newer EE library's sceCdSearchFile sends it too, with layer 0. The smaller packets have no layer.
            const int layer = size == 0x12C ? static_cast<int>(ee32(args + 0x128)) : 0;
            const auto entry = Media::find(path, layer);
            if (entry) {
                set_ee32(args, entry->sector);
                set_ee32(args + 4, entry->size);
            }
            std::fprintf(stderr, "[cdvdfsv] search %s (layer %d) -> %s\n", path.c_str(), layer, entry ? "found" : "missing");
            set_ee32(ret, entry ? 1u : 0u);
            return true;
        });
        const auto ready = [](std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t ret, std::uint32_t) {
            set_ee32(ret, 2);
            return true;
        };
        sif::register_hle_server(0x8000059Au, ready);
        sif::register_hle_server(0x8000059Cu, ready);
    }
};

} // namespace ps2::iop::kernel::cdvdfsv

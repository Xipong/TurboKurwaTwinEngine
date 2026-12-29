// printf in ps2sdk ends in fioWrite(1, ...): echo stdout and stderr to the log.
void fileio_echo(std::uint32_t fd, std::uint32_t ptr, std::uint32_t size) {
    if (fd != 1 && fd != 2) return;
    ptr &= kRamSize - 1;
    const auto copied = std::min(size, kRamSize - ptr);
    std::fwrite(ram_access_range(ptr, copied), 1, copied, stderr);
}

void fileio_reply(std::uint32_t args, std::uint32_t command, std::span<const std::uint32_t> body) {
    if (g_fileio_result) {
        const std::uint32_t header[4] = {ee_read<std::uint32_t>(args), command, ee_read<std::uint32_t>(args + 4), ee_read<std::uint32_t>(args + 8)};
        const auto at = g_fileio_result & (kRamSize - 1);
        const auto size = fit_ee("FILEIO reply", at, static_cast<std::uint32_t>(sizeof header + body.size_bytes()));
        copy_to_ram(at, header, std::min<std::size_t>(size, sizeof header));
        if (size > sizeof header) copy_to_ram(at + sizeof header, body.data(), size - sizeof header);
    }
    const std::uint32_t packet[4] = {16, 0, 0x80000011u, 0};
    send(packet);
}

int fileio_read_to_ee(int fd, std::uint32_t dst, std::uint32_t size) {
    const auto at = dst & (kRamSize - 1);
    return iop::io::read_to(fd, fit_ee("fileio read", at, size),
        [at](std::size_t offset, const std::uint8_t *data, std::size_t n) {
            copy_to_ram(at + offset, data, n);
        });
}

bool ee_device_path(std::uint32_t at) {
    std::size_t length = 0;
    for (; length < 16; ++length) {
        const unsigned char ch = ld8(static_cast<std::uint32_t>((at + length) & (kRamSize - 1)));
        if (ch == ':') return length >= 2;
        if (!std::isalnum(ch)) return false;
    }
    return false;
}

// Open and stat carry a name: the old layout has a device name at +4 and no device name where the newer one keeps its name. The calls with
// only numbers (close, read, write, lseek) are old when the packet is too short for the newer layout (or, for write, no longer than the
// old one's 28 bytes), the word at +0 can be a descriptor (the newer layout has the buffer's address there) and it is not that buffer.
bool fileio_old_layout(std::uint32_t method, std::uint32_t args, std::uint32_t size) {
    const std::uint32_t first = ee_read<std::uint32_t>(args);
    const bool descriptor = first < 256 && !(g_fileio_result && first == g_fileio_result);
    switch (method) {
    case 0: return ee_device_path(args + 4) && !ee_device_path(args + 20);
    case 12: return ee_device_path(args + 4) && !ee_device_path(args + 16);
    case 1: return descriptor && size < 16;
    case 2:
    case 4: return descriptor && size < 24;
    case 3: return descriptor && size <= 28;
    default: return false;
    }
}

// FILEIO can receive both synchronous and asynchronous packets during
// one session. Only the latter carry a three-word completion header.
bool fileio_call(std::uint32_t method, std::uint32_t args, std::uint32_t size, std::uint32_t ret, std::uint32_t, std::uint32_t) {
    const bool async = g_services.async_fileio && !fileio_old_layout(method, args, size);
    const auto base = args + (async ? 12u : 0u);
    const auto word = [base](std::uint32_t offset) { return ee_read<std::uint32_t>(base + offset); };
    if (async) store_ram<std::uint32_t>(ret, 1);
    std::uint32_t result;
    switch (method) {
    case 255:
        if (!async) {
            store_ram<std::uint32_t>(ret, 0);
            return true;
        }
        g_fileio_result = ee_read<std::uint32_t>(args);
        copy_to_ram(ret, g_services.loadfile.data(), 4);
        return true;
    case 0: {
        const auto path = ee_text(base + (async ? 8u : 4u));
        const int fd = iop::io::open(path, word(0));
        std::fprintf(stderr, "[fileio] open %s -> %d\n", path.c_str(), fd);
        result = static_cast<std::uint32_t>(fd);
        break;
    }
    case 1:
        result = static_cast<std::uint32_t>(iop::io::close(static_cast<int>(word(0))));
        break;
    case 2:
        result = static_cast<std::uint32_t>(fileio_read_to_ee(static_cast<int>(word(0)), word(4), word(8)));
        break;
    case 3:
        fileio_echo(word(0), word(4), word(8));
        result = word(8);
        break;
    case 4:
        result = static_cast<std::uint32_t>(iop::io::seek(static_cast<int>(word(0)), static_cast<std::int32_t>(word(4)), static_cast<int>(word(8))));
        break;
    case 12: {
        std::uint32_t mode = 0, bytes = 0;
        const bool found = iop::io::stat(ee_text(base + 4), mode, bytes);
        result = found ? 0u : static_cast<std::uint32_t>(-2);
        if (async) {
            const std::array<std::uint32_t, 12> body{result, word(0), mode, 0, bytes};
            fileio_reply(args, method, body);
            return true;
        }
        if (found) {
            const std::array<std::uint32_t, 10> stat{mode, 0, bytes};
            const auto dst = word(0) & (kRamSize - 1);
            copy_to_ram(dst, stat.data(), fit_ee("FILEIO stat", dst, sizeof stat));
        }
        break;
    }
    case 23: {
        if (!async) { result = static_cast<std::uint32_t>(-1); break; }
        const std::string device = ee_text(base);
        const std::uint32_t cmd = word(0x800), out = word(0x808) & (kRamSize - 1);
        result = device.starts_with("cdrom") ? 0u : static_cast<std::uint32_t>(-19);
        if (cmd == 0x4322u) store_ram<std::uint32_t>(out, 0x0Au);
        else if (cmd == 0x4325u) store_ram<std::uint32_t>(out, 2u);
        else if (cmd == 0x4320u) store_ram<std::uint32_t>(out, 0u);
        else if (cmd != 0x430Cu) std::fprintf(stderr, "[fileio] devctl %s 0x%X\n", device.c_str(), cmd);
        break;
    }
    default:
        std::fprintf(stderr, "[fileio] method %u\n", method);
        result = static_cast<std::uint32_t>(-1);
        break;
    }
    if (async) {
        const std::array<std::uint32_t, 4> body{result};
        fileio_reply(args, method, body);
    } else {
        store_ram<std::uint32_t>(ret, result);
    }
    return true;
}

// sceSifLoadElf and sceSifLoadElfPart follow ps2sdk (AFL-2.0,
// loadfile-common.h and eeelfloader.c). The argument holds the path at +8
// and section name at +260. Validate all file and EE segments before
// publishing any bytes. BSS belongs to the EE program's startup code.
bool load_ee_elf(std::uint32_t args, std::uint32_t ret, std::uint32_t ret_size) {
    const std::string path = ee_text(args + 8, 252);
    const std::string section = ee_text(args + 8 + 252, 252);
    constexpr std::int32_t kFileError = -203, kIllegalObject = -201;   // KE_FILEERR, KE_ILLEGAL_OBJECT
    std::uint32_t answer[4] = {0, 0, 0, 0};
    const auto finish = [&](std::int32_t error, const char *why) {
        if (error) {
            answer[0] = 0;
            answer[3] = static_cast<std::uint32_t>(error);
            std::fprintf(stderr, "[loadfile] EE program %s (%s): %s, not loaded\n", path.c_str(), section.c_str(), why);
        }
        const std::uint32_t n = std::min<std::uint32_t>(ret_size ? ret_size : 8u, sizeof answer);
        const auto first = std::min(n, kRamSize - ret);
        copy_to_ram(ret, answer, first);
        if (first < n) copy_to_ram(0, reinterpret_cast<const std::uint8_t *>(answer) + first, n - first);
        return true;
    };

    std::vector<std::uint8_t> file;
    std::string lower = path;
    for (char &ch : lower) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    if (lower.rfind("cdrom", 0) == 0) disc::read_file(path, 64u << 20, file);
    if (file.empty()) return finish(kFileError, "cannot read the file");

    // Every read of the file's own headers is checked against its length, in 64 bits.
    bool bad = false;
    const auto u16 = [&](std::uint64_t o) -> std::uint32_t {
        if (o + 2 > file.size()) { bad = true; return 0; }
        return static_cast<std::uint32_t>(file[o] | (file[o + 1] << 8));
    };
    const auto u32 = [&](std::uint64_t o) -> std::uint32_t {
        if (o + 4 > file.size()) { bad = true; return 0; }
        return static_cast<std::uint32_t>(file[o] | (file[o + 1] << 8) | (file[o + 2] << 16) | (file[o + 3] << 24));
    };
    if (file.size() < 0x34 || std::memcmp(file.data(), "\x7F" "ELF", 4) != 0 || u16(0x12) != 8u)
        return finish(kIllegalObject, "not a MIPS ELF file");
    struct Copy { std::uint32_t to, from, size; };
    std::vector<Copy> copies;
    const auto add = [&](std::uint32_t to, std::uint32_t from, std::uint32_t size) {
        const std::uint32_t at = to & 0x1FFFFFFFu;   // kseg0/kseg1 addresses are the same memory
        if (static_cast<std::uint64_t>(from) + size > file.size() || static_cast<std::uint64_t>(at) + size > kRamSize) return false;
        copies.push_back({at, from, size});
        return true;
    };
    if (section == "all") {
        for (std::uint32_t i = 0, n = u16(0x2C); i < n && !bad; ++i) {
            const std::uint64_t ph = static_cast<std::uint64_t>(u32(0x1C)) + static_cast<std::uint64_t>(i) * u16(0x2A);
            if (u32(ph) != 1u || !u32(ph + 16)) continue;
            if (u32(ph + 8) < 0x80000u) return finish(kIllegalObject, "a segment lies below 0x80000");
            if (!add(u32(ph + 8), u32(ph + 4), u32(ph + 16))) return finish(kIllegalObject, "a segment lies outside the file or main memory");
        }
    } else {
        const std::uint64_t table = u32(0x20), entry = u16(0x2E);
        const std::uint64_t names = u32(table + u16(0x32) * entry + 16);
        bool found = false;
        for (std::uint32_t i = 0, n = u16(0x30); i < n && !bad && !found; ++i) {
            const std::uint64_t sh = table + i * entry;
            if (!u32(sh + 20)) continue;
            std::string name;
            for (std::uint64_t o = names + u32(sh); o < file.size() && file[o] && name.size() < 256; ++o) name += static_cast<char>(file[o]);
            if (name != section) continue;
            found = true;
            if (u32(sh + 12) < 0x80000u) return finish(kIllegalObject, "the section lies below 0x80000");
            if (!add(u32(sh + 12), u32(sh + 16), u32(sh + 20))) return finish(kIllegalObject, "the section lies outside the file or main memory");
        }
        if (!found && !bad) return finish(kIllegalObject, "no section of that name");
    }
    if (bad) return finish(kIllegalObject, "damaged headers");
    std::uint32_t bytes = 0;
    for (const Copy &c : copies) {
        copy_to_ram(c.to, file.data() + c.from, c.size);
        bytes += c.size;
    }
    answer[0] = u32(0x18);
    std::fprintf(stderr, "[loadfile] EE program %s (%s): %zu parts, %u bytes, entry 0x%08X\n", path.c_str(), section.c_str(), copies.size(),
                 bytes, answer[0]);
    return finish(0, nullptr);
}

void install_servers() {
    register_hle_server(0x80000006u, [](std::uint32_t method, std::uint32_t args, std::uint32_t, std::uint32_t ret,
                                       std::uint32_t ret_size, std::uint32_t rpc) {
        if (method == 0x01) return load_ee_elf(args, ret, ret_size);
        const auto result = [ret](int module, int status) {
            store_ram<std::int32_t>(ret, module);
            store_ram<std::int32_t>(ret + 4, status);
        };
        const auto started = [result, rpc](int module, int status) {
            result(module, status);
            complete_call(rpc);
        };
        const auto failed = [result](int id) {
            if (id >= 0) return false;
            result(id, 0);
            return true;
        };
        if (method == 0x00) {
            const std::string path = ee_text(args + 8);
            const std::uint32_t arg_len = ee_read<std::uint32_t>(args);
            const std::string margs = ee_bytes(args + 8 + 252, std::min<std::uint32_t>(arg_len, 252));
            std::fprintf(stderr, "[loadfile] %s\n", path.c_str());
            return failed(iop::load_module(path, margs, started));
        }
        if (method == 0x06) {
            const std::uint32_t ptr = ee_read<std::uint32_t>(args) & (iop::kRamSize - 1);
            const std::uint32_t arg_len = ee_read<std::uint32_t>(args + 4);
            const std::string margs = ee_bytes(args + 8 + 252, std::min<std::uint32_t>(arg_len, 252));
            const std::uint8_t *elf = iop::ram_ptr(ptr);
            const auto size = iop::kernel::module_buffer_size(ptr);
            std::fprintf(stderr, "[loadfile] buffer at 0x%X, %u bytes\n", ptr, size);
            return failed(size ? iop::load_module_buffer({elf, elf + size}, "buffer", margs, started) : -1);
        }
        // SearchModuleByName: the id of a module that is loaded (the name sits after two words), else "unknown module".
        if (method == 0x09) {
            const std::string name = ee_text(args + 8, 252);
            std::int32_t found = -202;
            for (const auto &[id, m] : iop::kernel::modules()) {
                if (m.name.size() != name.size()) continue;
                bool same = true;
                for (std::size_t i = 0; i < name.size() && same; ++i)
                    same = std::tolower(static_cast<unsigned char>(m.name[i])) == std::tolower(static_cast<unsigned char>(name[i]));
                if (same) { found = id; break; }
            }
            store_ram<std::int32_t>(ret, found);
            return true;
        }
        if (method == 0xFF) {
            copy_to_ram(ret, g_services.loadfile.data(), 4);
            return true;
        }
        std::fprintf(stderr, "[loadfile] method %u\n", method);
        store_ram<std::int32_t>(ret, 0);
        return true;
    });
    register_hle_server(0x80000001u, fileio_call);
    register_hle_server(0x80000003u, [](std::uint32_t method, std::uint32_t args, std::uint32_t, std::uint32_t ret,
                                       std::uint32_t, std::uint32_t) {
        switch (method) {
        case 1: case 4: // Both allocators take size first. The heap uses first fit.
            store_ram<std::uint32_t>(ret, iop::kernel::alloc(ee_read<std::uint32_t>(args)));
            break;
        case 2: iop::kernel::free(ee_read<std::uint32_t>(args)); store_ram<std::uint32_t>(ret, 0); break;
        // sceSifLoadIopHeap: the IOP address, then the path of a file to read whole into it.
        // Sound drivers get their bank and sequence data this way.
        case 3: store_ram<std::int32_t>(ret, load_iop_heap_file(args)); break;
        case 5: store_ram<std::uint32_t>(ret, iop::kRamSize); break;
        case 6: store_ram<std::uint32_t>(ret, iop::kernel::free_max()); break;
        case 7: store_ram<std::uint32_t>(ret, iop::kernel::free_total()); break;
        default:
            std::fprintf(stderr, "[iopheap] method %u\n", method);
            store_ram<std::uint32_t>(ret, 0);
            break;
        }
        return true;
    });
}

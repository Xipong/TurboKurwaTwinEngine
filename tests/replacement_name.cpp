#include "../runtime/src/render/gpu/replacement_name.hpp"
#include <string>

namespace r = ps2::renderer::gpu::replacement;

int main() {
    const auto parse = [](std::string file) { return r::replacement_name(r::dds_stem(std::move(file))); };
    const auto name = parse("000ABC-00F-R12X9-00004013.DDS");
    if (name.key != "abc-f-r12x9-00000013" || name.compatible_bits != 0x13) return 1;
    if (parse("abc-f-r0008ffff000afffe-00000013.dds").key != name.key) return 2;
    if (parse("0-00000000.dds").key != "0-00000000") return 3;
    r::SignatureIndex index;
    index.add(name);
    if (!index.contains(0x13ull << 20 | 1ull << 34) || index.contains(0x14ull << 20) ||
        index.contains(0x13ull << 20 | 1ull << 26) || index.contains(0x13ull << 20 | 1ull << 30)) return 5;
    index.reset();
    if (index.contains(0x13ull << 20)) return 6;
    for (const auto *invalid : {"a-00000013.dds", "a-f-00000000.dds", "a-00000000.png",
                                "a-r0x0-00000000.dds", "a-r65536x1-00000000.dds",
                                "a-r0000000000010002-00000000.dds", "a-f-r1x1-3-00000013.dds",
                                "g-00000000.dds", "a-0000003f.dds", "a-00000000.dds.dds"})
        if (!parse(invalid).key.empty()) return 4;
}

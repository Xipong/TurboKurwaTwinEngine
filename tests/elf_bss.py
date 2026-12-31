#!/usr/bin/env python3
"""Do not translate the zero-filled tail of an executable ELF load segment."""
import argparse
from pathlib import Path
import struct
import subprocess
import tempfile
from ee_generated_fixture import execute, elf, ROOT

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--recompiler', type=Path, default=ROOT / 'build/tools/eerecomp')
args = parser.parse_args()

with tempfile.TemporaryDirectory(prefix='ps2-bss-test-') as temp:
    work = Path(temp)
    data = bytearray(0x108)
    data[:7] = b'\x7fELF\x01\x01\x01'
    struct.pack_into('<HHIIIIIHHHHHH', data, 16, 2, 8, 1, 0x100000, 52, 0, 0, 52, 32, 1, 40, 0, 0)
    # One executable segment containing jr ra; nop, followed by zero-filled BSS.
    struct.pack_into('<8I', data, 52, 1, 0x100, 0x100000, 0, 8, 0x1000, 5, 4)
    struct.pack_into('<2I', data, 0x100, 0x03e00008, 0)
    (work / 'input.elf').write_bytes(data)
    # A requested entry inside BSS must not register the
    # executable's initial zeroes as the implementation of that address.
    (work / 'entries.txt').write_text('100100\n')
    result = subprocess.run([str(args.recompiler.resolve()), str(work / 'input.elf'),
                             '--entries', str(work / 'entries.txt'), '--out', str(work / 'generated')],
                            check=True, capture_output=True, text=True)
    execute(work/'generated', r'''
#include "ps2/native_image.hpp"
namespace ps2 {bool preempt(Cpu &){return false;}}
int main(){
 std::uint8_t input[0x108]{}; input[0x100]=8;
 const auto bound=ps2::ee::compiled_image().bind(input);
 assert(bound && bound->entry==0x100000 && bound->regions.size()==1);
 const auto &region=bound->regions[0];
 assert(region.at==0x100000 && region.initial.data()==input+0x100 && region.initial.size()==8);
 assert(!region.scratch && region.memsz==0x1000);
 register_generated_code();ps2::Cpu c{};c.budget=100;c.r[31].w[0]=0x200000;
 assert(fixture::invoke(c,0x100000)&&c.pc==0x200000);
 for(unsigned pc=0x100008;pc<0x101000;pc+=4)assert(!fixture::find(pc));
}
''')
    # A direct LUI/LW pair can resolve to RAM at translation time. The same
    # LW with its own dispatcher entry must still use the caller's register.
    (work / 'input.elf').write_bytes(elf([0x3c080011, 0x8d09fffc, 0x3c080011, 0x8d0afffc, 0x03e00008, 0]))
    (work / 'entries.txt').write_text('10000c\n')
    out = work/'address'
    subprocess.run([args.recompiler.resolve(), work/'input.elf', '--entries', work/'entries.txt', '--out', out], check=True)
    assert (out/'unit_0000.cpp').read_text().count('ld32(0x0010FFFCu)') == 1
    execute(out, r'''
namespace ps2 {bool preempt(Cpu &){return false;}}
int main(){
 register_generated_code();ps2::Cpu c{};c.budget=100;c.r[31].w[0]=0x200000;
 ps2::g_ram[0x10fffc]=12;ps2::g_ram[0x1ffc]=34;
 assert(fixture::invoke(c,0x100000) && c.r[9].w[0]==12 && c.r[10].w[0]==12);
 c.r[8].w[0]=0x2000;
 assert(fixture::invoke(c,0x10000c) && c.r[10].w[0]==34);
}
''', 'address_check')
    # Save/restore three nonconsecutive GPRs. The second restore is also an
    # entry. An LD into its own base must affect the address of the next LD.
    (work / 'input.elf').write_bytes(elf([
        0xffb0fff8, 0xffb10000, 0xffbf0008,  # sd s0/s1/ra,-8/0/8(sp)
        0xdfb2fff8, 0xdfb30000, 0xdfb40008,  # ld s2/s3/s4,-8/0/8(sp)
        0xdd080000, 0xdd090008, 0x03e00008, 0]))
    (work / 'entries.txt').write_text('100010\n')
    out = work/'registers'
    subprocess.run([args.recompiler.resolve(), work/'input.elf', '--entries', work/'entries.txt', '--out', out], check=True)
    unit = (out/'unit_0000.cpp').read_text()
    assert 'store_gprs64<16, 17, 31>(c, 29, -8);' in unit
    assert 'load_gprs64<19, 20>(c, 29, 0);' in unit
    execute(out, r'''
namespace ps2 {
bool preempt(Cpu &){return false;}
std::uint64_t slow_ld64(std::uint32_t) { throw std::logic_error("unexpected load"); }
void slow_st64(std::uint32_t,std::uint64_t) { throw std::logic_error("unexpected store"); }
}
int main(){
 using namespace ps2;
 register_generated_code();Cpu c{};c.budget=100;c.r[31].w[0]=0x200000;
 c.r[16].d[0]=0x1122334455667788ull;c.r[17].d[0]=77;c.r[19].d[1]=123;
 c.r[29].w[0]=kRamSize-16;c.r[8].w[0]=64;st64(64,96);st64(104,88);
 assert(fixture::invoke(c,0x100000) && c.budget==90 && c.pc==0x200000);
 assert(c.r[18].d[0]==c.r[16].d[0] && c.r[19].d[0]==77 && c.r[20].d[0]==0x200000);
 assert(c.r[19].d[1]==123 && c.r[9].d[0]==88);
 c.r[29].w[0]=kScratchpadBase;c.r[8].w[0]=64;st64(kScratchpadBase,99);st64(kScratchpadBase+8,55);
 assert(fixture::invoke(c,0x100010) && c.budget==84 && c.r[19].d[0]==99 && c.r[20].d[0]==55);
 assert(c.r[18].d[0]==c.r[16].d[0]);
}
''', 'register_check')
print('Executable BSS and RAM addressing regressions passed')

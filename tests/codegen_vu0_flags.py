#!/usr/bin/env python3
"""Execute VU0 macro programs against recorded scalar results.

Register results, flag reads, interlocks, memory boundary observations, yields
and completed CPU state from 128 trials enter each reference digest. Check the translator also drops dead flag updates while preserving readers.
"""
from pathlib import Path
import argparse
import re
import tempfile

from ee_generated_fixture import ROOT, execute, translate

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--recompiler', type=Path, default=ROOT / 'build/tools/eerecomp')
args = parser.parse_args()

# --- instruction words
NOP = 0
JR_RA = 0x03E00008
T0, A0 = 8, 4
def addiu(reg): return 0x24000001 | reg << 21 | reg << 16
def beq(rs, rt, off): return 0x10000000 | rs << 21 | rt << 16 | off & 0xFFFF
def lw(rt, base): return 0x8C000000 | base << 21 | rt << 16
def sw(rt, base): return 0xAC000000 | base << 21 | rt << 16
def sqc2(ft, base): return 0xF8000000 | base << 21 | ft << 16
def qmfc2(rt, fs, interlock=0): return 0x48200000 | rt << 16 | fs << 11 | interlock
def cfc2(rt, reg): return 0x48400000 | rt << 16 | reg << 11
def special1(funct, dest=15, ft=1, fs=2, fd=3): return 0x4A000000 | dest << 21 | ft << 16 | fs << 11 | fd << 6 | funct
def special2(index, dest=15, ft=1, fs=2): return 0x4A000000 | dest << 21 | ft << 16 | fs << 11 | (index >> 2) << 6 | 0x3C | index & 3
VADD, VSUB, VMUL = special1(0x28), special1(0x2C), special1(0x2A)
VMADDW = special1(0x0B)                       # vmaddw: funct 0x08 + the lane
VCALLMS = special1(0x38, dest=0, ft=0, fs=0, fd=0)
VMULAX, VMADDAY, VMADDAZ = special2(0x18), special2(0x09), special2(0x0A)
VMOVE = special2(0x30)
STATUS = 16                                   # the control register with the status flags

END = [JR_RA, NOP]
# The scalar references cover 128 trials using the current CPU fields. The
# instruction-level scalar comparisons and invalid-flag controls live in vu0_inline.cpp.
cases = [
    ('next sets them again', [VADD, VSUB, cfc2(T0, STATUS)] + END, 'a425e52ebe683d31', [('add', '0'), ('sub', '1')]),
    ('register work in between', [VADD, VMOVE, addiu(A0), qmfc2(T0, 1), cfc2(T0, 3), VMULAX] + END, 'd6ee8a8ed5f17a7c', [('add', '0'), ('mulabc', '1')]),
    ('a matrix times a vector', [VMULAX, VMADDAY, VMADDAZ, VMADDW, sqc2(3, A0)] + END,
     '13335f75b8e08da4', [('mulabc', '0'), ('maddabc', '0'), ('maddabc', '0'), ('maddbc', '1')]),
    ('cfc2 of the status register', [VADD, cfc2(T0, STATUS), VSUB] + END, '39cb65ee0c5855c9', [('add', '1'), ('sub', '1')]),
    ('a load', [VADD, lw(T0, A0), VSUB] + END, '135f2fe265ef0a9e', [('add', '1'), ('sub', '1')]),
    ('a store', [VADD, sw(T0, A0), VSUB] + END, 'a881b90772476cd8', [('add', '1'), ('sub', '1')]),
    ('a vector program is called', [VADD, VCALLMS, VSUB] + END, 'a5ce210baa725c16', [('add', '1'), ('sub', '1')]),
    ('qmfc2 with the interlock bit', [VADD, qmfc2(T0, 1, 1), VSUB] + END, '698762a583f6e3d0', [('add', '1'), ('sub', '1')]),
    ('the end of the function', [VADD, JR_RA, NOP], '22329a6feefce8ed', [('add', '1')]),
    # the branch goes to the vsub, so the code can be entered there: the vadd in front of the label keeps its flags
    ('a label', [beq(T0, 0, 2), NOP, VADD, VSUB] + END, '06b9471df4d44c61', [('add', '1'), ('sub', '1')]),
]

cases.append(('branch and its delay slot', [VADD, beq(T0, 0, 2), VSUB, VMUL, NOP] + END, 'fa7120046bcc827c', 'branch'))
# Exercise all macro opcodes both with explicit flag readers and in straight
# line sequences where intermediate flags are not otherwise observed.
every = [special1(f) for f in range(0x30)] + [special2(i) for i in range(0x32) if i != 0x2B]
words = []
for word in every:
    words += [word, cfc2(T0, STATUS)]
cases.append(('all macro instructions', words + every + END, '91883813ab7b7d85', 'all'))

def verify_helpers(out, name, expected):
    text = "\n".join(unit.read_text() for unit in sorted(out.glob("*unit*.cpp")))
    calls = re.findall(r"vu::(\w+?)4<([01])>\(", text)
    if expected == "branch":
        assert {op for op, _ in calls} == {"add", "sub", "mul"} and all(flag == "1" for _, flag in calls), (name, calls)
    elif expected == "all":
        assert not re.findall(r'stop\(c, [^;]*"(V\w+|Invalid)"', text), name
        names = {op for op, _ in calls}
        wanted = {op + form for op in ("add", "sub", "mul", "madd", "msub")
                  for form in ("", "bc", "a", "abc")} | {"opmula", "opmsub"}
        assert names == wanted, (name, names ^ wanted)
        for plain in ("max4", "maxbc4", "mini4", "minibc4", "abs4", "move4", "mr32_4"):
            assert f"vu::{plain}(" in text, (name, plain)
        assert any(flag == "0" for _, flag in calls), name
    else:
        assert calls == expected, (name, calls, expected)


PROGRAM = r'''
namespace ps2 {
bool preempt(Cpu &c) {fixture::cpu_state(c);c.budget=1000;return true;}
}
template<class Check>
void run(Check check) {
    register_generated_code();
    const float values[]={0.f,-0.f,1.f,-1.f,0.125f,-0.125f,32768.f,-32768.f,1e-30f,1e30f};
    for(unsigned trial=0;trial<128;++trial) {
        ps2::Cpu c{};
        for(unsigned r=1;r<32;++r) {
            c.r[r].w[0]=r+trial;c.r[r].d[1]=0x1234567890abcdefull;
            for(unsigned lane=0;lane<4;++lane)c.vu0.vf[r].f[lane]=values[(trial+r+lane)%std::size(values)];
        }
        c.vu0.vf[0].f[3]=1;
        for(unsigned lane=0;lane<4;++lane)c.vu0.acc.f[lane]=values[(trial+lane)%std::size(values)];
        c.vu0.status=(trial*37)&0xfff;c.vu0.mac=trial*127;c.vu0.clip=trial;
        c.vu0.q=0x3f800000;c.vu0.i=0x3f000000;
        c.r[4].w[0]=0x10000100;c.r[8].w[0]=trial%2;c.r[31].w[0]=0x200000;
        c.budget=int(trial%47)-3;
        const auto initial=c.vu0;
        assert(fixture::invoke(c,0x100000));
        while(c.pc&ps2::kUnwind)assert(fixture::invoke(c,c.pc&~ps2::kUnwind));
        assert(c.pc==0x200000);
        check(initial,c.vu0);
        fixture::cpu_state(c);
    }
    std::printf("%016llx\n",static_cast<unsigned long long>(fixture::hash));
}
'''

HARNESS = PROGRAM + "int main() { run([](const auto &, const auto &) {}); }"
# Check the mixed sequence directly against scalar arithmetic. This catches
# dead-flag analysis crossing VMOVE even when the final registers look valid.
MIXED = PROGRAM + r"""
int main() {
    run([](ps2::Vu0Regs v, const ps2::Vu0Regs &actual) {
        ps2::vu::add(v, 15, 3, 2, 1);
        ps2::vu::sub(v, 15, 3, 2, 1);
        ps2::vu::move(v, 15, 1, 2);
        ps2::vu::mulabc(v, 15, 2, v.vf[1].w[0]);
        const auto seed = fixture::hash;
        fixture::vector_state(v);
        const auto expected = fixture::hash;
        fixture::hash = seed;
        fixture::vector_state(actual);
        assert(fixture::hash == expected);
    });
}
"""

with tempfile.TemporaryDirectory(prefix='ps2-vu0-flags-test-') as temp:
    work = Path(temp)
    for number, (name, words, expected, helpers) in enumerate(cases):
        native = translate(args.recompiler, work, f'case{number}', words)
        verify_helpers(native, name, helpers)
        got = execute(native, HARNESS, f'case{number}-run').strip()
        assert got == expected, f'{name}: observable vector/flag state differs: {got} != {expected}'
        print(f'PASS {name}: 128 vector/flag/branch inputs match the scalar reference')

    mixed = translate(args.recompiler, work, "mixed", [VADD, VSUB, VMOVE, VMULAX] + END)
    verify_helpers(mixed, "mixed", [("add", "0"), ("sub", "0"), ("mulabc", "1")])
    execute(mixed, MIXED, "mixed-run")
    print("PASS mixed arithmetic and VMOVE: 128 scalar comparisons")

#pragma once
// The standalone IPU fixture never executes EE instructions; hw.hpp only
// needs the register type declaration in its peripheral interface.
namespace ps2 { struct Reg128 {}; }

#pragma once
// Adapter checkpoint interface, not used by the register/FIFO fixture.
namespace ps2::state {
class Stream {
public:
    void tag(const char *) {}
    template<class T> void vec(T &) {}
    template<class T> void size(T &) {}
    template<class... T> void fields(T &...) {}
};
}

#include "ps2/archive_lookahead.hpp"
#include "ps2/archive_residency.hpp"
#include "ps2/installed_file_source.hpp"
#include "ps2/ordered_admission.hpp"
#include "ps2/relative_file_win32.hpp"

#include <stdexcept>

int main() {
    using namespace ps2;
    using archive_lookahead::Root;
    const auto roots = ordered_admission(4, 2, [](std::size_t n) {
        return Root{static_cast<std::uint32_t>(n), 1};
    });
    archive_lookahead::History<64, 1, 3> history;
    for (auto root : roots) history.observe(1, root);
    history.observe(1, roots[0]);
    history.observe(1, roots[1]);
    const auto plan = history.observe(1, roots[2]);
    if (plan[0] != roots[3] || plan[1] != roots[0] || plan[2])
        throw std::runtime_error("read-ahead crossed a cycle");
    if (history.observe(2, roots[1])[0] || history.observe(2, roots[2])[0])
        throw std::runtime_error("read-ahead crossed a mount");

    archive_residency::Cache cache(roots.size(), 1);
    auto read = [](auto *out) { *out = 7; };
    const auto lease = cache.acquire(0, 1, [] {}, read);
    if (cache.acquire(1, 1, [] {}, read, true) || cache.stats().loads != 1)
        throw std::runtime_error("speculation displaced demand");
    cache.acquire(1, 1, [] {}, read);
    if (lease->front() != 7 || cache.stats().evictions != 1)
        throw std::runtime_error("eviction invalidated a held read");
}
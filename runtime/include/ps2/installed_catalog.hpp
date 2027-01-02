#pragma once

#include "ps2/archive_residency.hpp"
#include "ps2/ordered_admission.hpp"
#include "ps2/installed_file_source.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ps2::installed_file {

struct CatalogEntry {
    const char *path; // NUL-terminated spelling in the retained owner
    std::uint32_t bytes;
};

struct MemberInfo {
    std::uint32_t ordinal, bytes;
};

// Admit file identities once, not permanent leaf handles. Each range request
// verifies its own handle. Resident bytes also require a live path witness,
// including on hits. The cache and the source roster belong to one mount.
template<class Handle, std::size_t Count>
class Catalog {
    static_assert(Count && Count < UINT16_MAX);
    using File = Source<Handle>;
public:
    using OpenFile = std::function<Handle(const char *, Identity &)>;
    using PrepareFile = std::function<typename File::Open(const char *)>;

    // Owner retains every admitted name. For multiple admission lanes both
    // the entry decoder and opening capabilities must be concurrently callable.
    template<class Owner, class Decode>
    Catalog(std::shared_ptr<Owner> owner, Decode decode, OpenFile open, typename File::Inspect inspect,
            typename File::Read read, std::size_t lanes, std::size_t budget, PrepareFile prepare = {})
        : cache_(Count, budget) {
        if (!owner || !open) throw std::runtime_error("incomplete installed catalog");
        const auto fallback = std::make_shared<const OpenFile>(std::move(open));
        members_ = ordered_admission(Count, lanes, [&](std::size_t i) {
            const CatalogEntry entry = decode(*owner, i);
            if (!entry.path) throw std::runtime_error("invalid catalog path");
            typename File::Open admission = [fallback, path = entry.path](Identity &info) {
                return (*fallback)(path, info);
            };
            auto opener = prepare ? prepare(entry.path) : admission;
            return File::admit(owner, entry.path, entry.bytes, std::move(opener), inspect, read, std::move(admission));
        });
        // Publish the exact same first-ordinal-wins lookup after all leaves
        // have been verified, never from the worker completion order.
        for (std::size_t i = 0; i < members_.size(); ++i) {
            auto &slot = named_[name_slot(members_[i]->name())];
            if (!slot) slot = static_cast<std::uint16_t>(i + 1);
        }
    }

    std::optional<MemberInfo> find(std::string_view path) const {
        const auto found = named_[name_slot(path)];
        if (!found) return {};
        const auto ordinal = std::uint32_t(found - 1);
        return MemberInfo{ordinal, static_cast<std::uint32_t>(members_[ordinal]->size())};
    }

    void read_member(std::uint32_t ordinal, std::uint64_t offset, char *out, std::size_t size) const {
        if (ordinal >= members_.size()) throw std::runtime_error("unknown named member");
        const auto &member = members_[ordinal];
        const auto length = member->size();
        if (offset > length || size > length - offset || (size && !out))
            throw std::runtime_error("read outside named member");
        if (!size) return;
        auto request = member->request();
        request.read(offset, {reinterpret_cast<std::uint8_t *>(out), size});
        request.verify_handle();
    }

    // Resident payloads still authenticate the current leaf and its ancestors.
    // A changed file or substituted path cannot reuse bytes from admission.
    archive_residency::Lease acquire(std::uint32_t ordinal, std::uint32_t bytes, bool speculative = false) const {
        if (ordinal >= members_.size() || bytes != members_[ordinal]->size())
            throw std::runtime_error("wrong named archive member extent");
        std::optional<typename File::Request> request;
        return cache_.acquire(ordinal, bytes,
            [&] {
                if (request) request->verify_path();
                else request.emplace(members_[ordinal]->request());
            },
            [&](auto *out) { request->read(0, {out, bytes}); }, speculative);
    }

    bool can_warm(std::uint32_t ordinal, std::uint32_t bytes) const { return cache_.can_warm(ordinal, bytes); }
    auto stats() const { return cache_.stats(); }

private:
    // The authenticated roster has a fixed population and never deletes a
    // member. Store ordinals directly in one table; zero terminates a probe.
    static constexpr auto name_slots = std::bit_ceil(Count * 2);
    std::size_t name_slot(std::string_view name) const {
        auto slot = std::hash<std::string_view>{}(name) & (name_slots - 1);
        while (named_[slot] && members_[named_[slot] - 1]->name() != name)
            slot = (slot + 1) & (name_slots - 1);
        return slot;
    }
    std::array<std::uint16_t, name_slots> named_{};
    std::vector<typename File::Lease> members_;
    mutable archive_residency::Cache cache_;
};

} // namespace ps2::installed_file

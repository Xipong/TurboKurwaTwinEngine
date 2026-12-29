#pragma once

#include "surface_programs.hpp"
#include "surface_worker.hpp"
#include <presentation.hpp>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <optional>
#include <string>
#include <utility>

namespace ps2::renderer::gpu {

inline std::optional<At1VkSurfaceCapabilities> surface_capabilities(At1VkSurface surface,At1VkDevice device,
        At1VkTextureFormat preferred=At1VkTextureFormat_Undefined) {
    At1VkSurfaceCapabilities caps{};
    const auto status=at1VkSurfaceGetCapabilities(surface,device,preferred,&caps);
    if (status==At1VkStatus_Success && caps.format && caps.presentModeCount &&
        caps.presentModeCount<=std::size(caps.presentModes) &&
        (caps.usages&At1VkTextureUsage_ColorAttachment)) return caps;
    std::fprintf(stderr,"[gpu] surface incompatible: capabilities status=%d format=%d presentModes=%zu usages=%u\n",
        int(status),int(caps.format),caps.presentModeCount,caps.usages);
    return {};
}

inline int requested_surface_mode(std::string name) {
    for (char &ch:name) if (ch>='A' && ch<='Z') ch=char(ch-'A'+'a');
    return surface_mode_index(name);
}

// A newly attached or replaced surface can have a different set of modes.
// Live Apply calls choose_surface_mode directly and rejects unsupported modes.
inline At1VkPresentMode negotiate_surface_mode(const At1VkSurfaceCapabilities &caps,int &request,
                                             const char *startup_mode=nullptr) {
    auto mode=choose_surface_mode(caps,request);
    if (request && mode==At1VkPresentMode_Undefined) {
        if (startup_mode) std::fprintf(stderr,"[gpu] PS2_PRESENT_MODE=%s unavailable; using Auto policy\n",startup_mode);
        else std::fprintf(stderr,"[gpu] requested presentation mode unavailable on replacement surface; using Auto\n");
        request=0;
        mode=choose_surface_mode(caps,request);
    }
    return mode;
}

inline const char *present_mode_name(At1VkPresentMode mode) {
    switch (mode) {
    case At1VkPresentMode_Fifo: return "Fifo";
    case At1VkPresentMode_FifoRelaxed: return "FifoRelaxed";
    case At1VkPresentMode_Immediate: return "Immediate";
    case At1VkPresentMode_Mailbox: return "Mailbox";
    default: return "?";
    }
}

inline void report_surface_mode(const At1VkSurfaceCapabilities &caps,At1VkPresentMode mode,unsigned latency) {
    std::string offers;
    for (auto offered:offered_modes(caps)) {
        if (!offers.empty()) offers+=", ";
        offers+=present_mode_name(offered);
    }
    std::fprintf(stderr,"[gpu] presenting with %s (the surface offers %s), frame latency %s\n",
        present_mode_name(mode),offers.c_str(),latency ? std::to_string(latency).c_str() : "default");
}

enum class SurfaceRecovery : unsigned { none, swapchain, surface };
class SurfaceControl {
    std::atomic<SurfaceRecovery> recovery_{SurfaceRecovery::none};
    unsigned problems_{};
public:
    bool pending() const {
        return recovery_.load(std::memory_order_acquire)!=SurfaceRecovery::none;
    }
    // A concurrent resize must never downgrade a lost native handle to a
    // swapchain resize. Only the graphics owner consumes a pending request.
    void request(SurfaceRecovery level) {
        auto observed=recovery_.load(std::memory_order_relaxed);
        while (observed<level && !recovery_.compare_exchange_weak(
            observed,level,std::memory_order_release,std::memory_order_relaxed)) {}
    }
    SurfaceRecovery take() {
        return recovery_.exchange(SurfaceRecovery::none,std::memory_order_acq_rel);
    }

    // True revokes the last visible input geometry. Timeouts keep the
    // previous image. A suboptimal acquire still carries one valid drawable.
    bool acquired(unsigned status,double elapsed_ms) {
        if (status==At1VkSurfaceGetCurrentTextureStatus_Lost)
            request(SurfaceRecovery::surface);
        else if (status==At1VkSurfaceGetCurrentTextureStatus_Outdated ||
                 status==At1VkSurfaceGetCurrentTextureStatus_Error ||
                 status==At1VkSurfaceGetCurrentTextureStatus_SuccessSuboptimal)
            request(SurfaceRecovery::swapchain);
        const bool success=status==At1VkSurfaceGetCurrentTextureStatus_SuccessOptimal ||
                           status==At1VkSurfaceGetCurrentTextureStatus_SuccessSuboptimal;
        if (!success || elapsed_ms>500.) {
            if (problems_<20 || problems_%100==0)
                std::fprintf(stderr,"[present] getting the next screen picture: status %s after %.0f ms (problem %u)\n",
                    acquire_status_name(status),elapsed_ms,problems_+1);
            ++problems_;
        }
        return status==At1VkSurfaceGetCurrentTextureStatus_Occluded || status==At1VkSurfaceGetCurrentTextureStatus_Lost;
    }
    bool acquired(const SurfaceWorker::Acquisition &result) {
        return acquired(result.image.status,std::chrono::duration<double,std::milli>(result.elapsed).count());
    }

    // A failed acquisition belongs to exactly one render turn, even if a
    // resize is pending. It is not a displayed image or a spent rate slot.
    bool consume_failure(SurfaceWorker &worker,auto &&before,auto &&revoke) {
        const auto failure=worker.take_failed_acquisition();
        if (!failure) return false;
        before();
        if (acquired(*failure)) revoke();
        host_presentation::completed(false);
        return true;
    }

    // A rejected Present has consumed the lease. A terminal result belongs
    // to the owner, which also owns outstanding source acknowledgements.
    bool recover(At1VkStatus status) {
        if (status==At1VkStatus_SurfaceLost) request(SurfaceRecovery::surface);
        else if (status==At1VkStatus_Outdated) request(SurfaceRecovery::swapchain);
        else return false;
        return true;
    }

    // Preserve the request until Present or a failed acquisition has been
    // consumed. A replacement transfers ownership of the old surface to WSI.
    bool update(SurfaceWorker &worker,At1VkSurface surface,At1VkInstance instance,
                const At1VkSurfaceDescriptor &native,const At1VkSurfaceConfiguration &config,
                auto &&release_surface,std::uint64_t frame=0) {
        if (!worker.can_update()) return false;
        switch (take()) {
        case SurfaceRecovery::surface:
            worker.replace(release_surface(),instance,native,frame);
            return false;
        case SurfaceRecovery::swapchain:
            worker.configure(surface,config,frame);
            return false;
        case SurfaceRecovery::none: return true;
        }
        return false;
    }
};
} // namespace ps2::renderer::gpu

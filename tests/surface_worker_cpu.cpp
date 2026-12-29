#include "surface_control.hpp"
#include "surface_compositor.hpp"
#include "surface_frame.hpp"
#include "latest_picture.hpp"
#include "submission_turns.hpp"

#include <cassert>
#include <semaphore>

using ps2::renderer::gpu::SurfaceWorker;
static std::binary_semaphore entered(0), proceed(0);
static std::counting_semaphore<> wakes(0);
static At1VkTexture image=reinterpret_cast<At1VkTexture>(17);
static unsigned releases{};
static bool malformed{};
static std::thread::id release_owner;
static At1VkSurface replacement = reinterpret_cast<At1VkSurface>(19);
static At1VkSurface old_surface{};
static At1VkSurfaceConfiguration observed_config{};
static auto present_status=At1VkStatus_Outdated;
static auto acquisition_status=At1VkSurfaceGetCurrentTextureStatus_SuccessOptimal;

extern "C" void at1VkSurfaceGetCurrentTexture(At1VkSurface,At1VkBool wait,At1VkSurfaceTexture *out) {
    assert(wait);
    entered.release();
    proceed.acquire();
    out->status=acquisition_status;
    const bool success=acquisition_status==At1VkSurfaceGetCurrentTextureStatus_SuccessOptimal ||
                       acquisition_status==At1VkSurfaceGetCurrentTextureStatus_SuccessSuboptimal;
    out->texture=(success!=malformed) ? image : nullptr;
}
extern "C" At1VkStatus at1VkSurfacePresent(At1VkSurface) {
    entered.release();
    proceed.acquire();
    return present_status;
}
extern "C" void at1VkTextureRelease(At1VkTexture texture) {
    assert(texture==image);
    release_owner=std::this_thread::get_id();
    ++releases;
}

extern "C" void at1VkSurfaceConfigurePreservingContents(At1VkSurface, const At1VkSurfaceConfiguration *config) {
    observed_config = *config;
    entered.release();
    proceed.acquire();
}
extern "C" void at1VkSurfaceRelease(At1VkSurface surface) {
    assert(surface == old_surface);
    entered.release();
    proceed.acquire();
}
extern "C" At1VkSurface at1VkCreateSurface(At1VkInstance, const At1VkSurfaceDescriptor *descriptor) {
    assert(descriptor->kind == At1VkNativeSurfaceKind_Win32);
    return replacement;
}

// Record the commands submitted to the native API. No Vulkan loader, driver or
// window is involved, including when a partial repaint only needs a clear.
using ps2::native_video::PixelRect;
static auto pipeline=reinterpret_cast<At1VkRenderPipeline>(21);
static auto picture=reinterpret_cast<At1VkDescriptorSet>(22);
static struct {
    At1VkLoadOp load;
    PixelRect area,viewport,scissor,drawn;
    At1VkRenderPipeline pipeline;
    At1VkDescriptorSet group;
    unsigned draws;
} pass;
extern "C" At1VkRenderPass at1VkEncoderBeginRenderPass(At1VkEncoder,const At1VkRenderPassDescriptor *desc) {
    pass={};
    assert(desc->colorAttachmentCount==1);
    const auto &color=desc->colorAttachments[0];
    assert(color.view==image && color.storeOp==At1VkStoreOp_Store);
    const auto &c=color.clearValue;
    assert(c.r==0. && c.g==0. && c.b==0. && c.a==1.);
    pass.load=color.loadOp;
    const auto &[x,y,w,h]=desc->renderArea;
    pass.area={x,y,w,h};
    return reinterpret_cast<At1VkRenderPass>(23);
}
extern "C" void at1VkRenderPassSetViewport(At1VkRenderPass,float x,float y,float w,float h,float,float) {
    pass.viewport={unsigned(x),unsigned(y),unsigned(w),unsigned(h)};
}
extern "C" void at1VkRenderPassSetPipeline(At1VkRenderPass,At1VkRenderPipeline p) { pass.pipeline=p; }
extern "C" void at1VkRenderPassSetDescriptorSet(At1VkRenderPass,uint32_t index,At1VkDescriptorSet group,
                                                 size_t count,const uint32_t *) {
    assert(!index && !count);
    pass.group=group;
}
extern "C" void at1VkRenderPassSetScissorRect(At1VkRenderPass,uint32_t x,uint32_t y,uint32_t w,uint32_t h) {
    pass.scissor={x,y,w,h};
}
extern "C" void at1VkRenderPassDraw(At1VkRenderPass,uint32_t vertices,uint32_t instances,uint32_t vertex,uint32_t base) {
    assert(vertices==3 && instances==1 && !vertex && !base);
    assert(pass.pipeline==pipeline && pass.group==picture);
    pass.drawn=pass.scissor;
    ++pass.draws;
}
extern "C" void at1VkRenderPipelineRelease(At1VkRenderPipeline p) { assert(p==pipeline); }

void saturated_queue() {
    using Turns=ps2::renderer::gpu::SubmissionTurns;
    using Work=Turns::Work;
    for (auto delayed:{Work::source,Work::visual}) {
        const auto other=delayed==Work::source ? Work::visual : Work::source;
        Turns turns;
        assert(!turns.admit(delayed,0));
        assert(!turns.admit(other,1));
        assert(turns.admit(delayed,1));
        assert(turns.admit(other,1));
        assert(!turns.admit(delayed,0));
        assert(turns.admit(other,2) && turns.admit(delayed,1));
        assert(!turns.admit(delayed,0));
        turns.cancel(delayed);
        assert(turns.admit(other,1));
        // Both recorders saw a full queue. Even if the first waiter polls
        // again immediately, it cannot take the peer's following credit.
        assert(!turns.admit(delayed,0) && !turns.admit(other,0));
        assert(turns.admit(delayed,1));
        assert(!turns.admit(delayed,1) && turns.admit(other,1));
        assert(turns.admit(delayed,1));
    }
}

void presentation_contracts() {
    namespace gpu = ps2::renderer::gpu;
    using R = gpu::SurfaceRecovery;
    gpu::SurfaceControl control;
    assert(!control.acquired(At1VkSurfaceGetCurrentTextureStatus_Timeout,0.) && !control.pending());
    assert(control.acquired(At1VkSurfaceGetCurrentTextureStatus_Occluded,0.) && !control.pending());
    assert(!control.acquired(At1VkSurfaceGetCurrentTextureStatus_SuccessSuboptimal,0.));
    assert(control.take()==R::swapchain);
    assert(control.acquired(At1VkSurfaceGetCurrentTextureStatus_Lost,0.));
    assert(control.recover(At1VkStatus_Outdated));
    assert(control.take()==R::surface && !control.pending());
    assert(!control.recover(At1VkStatus_Success) && !control.pending());
    const SurfaceWorker::Completion completion{At1VkStatus_Success,{},SurfaceWorker::Clock::now(),false,777};
    const gpu::SurfaceReceipt shown{completion}, stale{completion,true};
    assert(shown.acknowledge(82)==82 && !stale.acknowledge(82));
    host_presentation::VisualSample sample{3,82,2};
    const auto visible=shown.timed(sample,2,82,2,444);
    const auto retired=stale.timed(sample,2,82,2,444);
    assert(visible.success && visible.shown_source_epoch==2 && visible.source_ready_ns==444);
    assert(visible.native_record_cpu_ns==777 && visible.returned_ns==gpu::surface_ns(completion.returned));
    assert(retired.success && retired.shown_source_epoch==-1 && retired.source_ready_ns==-1);
    assert(shown.timed(sample,2,81,2,444).source_ready_ns==-1);

    namespace v = ps2::native_video;
    constexpr v::SceneExtent screen{100,80};
    constexpr v::PixelRect aperture{10,0,80,80};
    constexpr v::PixelRect damage{20,10,30,30};
    static_assert(gpu::plan_surface_paint(screen,{0,0,100,80}).overwrite);
    static_assert(!gpu::plan_surface_paint(screen,aperture).overwrite);
    static_assert(gpu::plan_surface_paint(screen,aperture,{},{},true).area==aperture);
    constexpr auto repaint=gpu::plan_surface_paint(screen,aperture,v::RepaintRegion::clipped({12,0,24,24}),damage);
    static_assert(!repaint.overwrite && repaint.area==damage && repaint.crop.rect==v::PixelRect{20,10,16,14});
    static_assert(gpu::plan_surface_paint(screen,aperture,{},damage).overwrite);
    constexpr auto clear=gpu::plan_surface_paint(screen,aperture,v::RepaintRegion::clipped({12,0,2,2}),damage);
    static_assert(!clear.overwrite && !clear.crop.draws());

    gpu::SurfacePrograms programs(At1VkTextureFormat_RGBA8Unorm);
    programs.native_size=pipeline;
    auto paint=[&](At1VkDescriptorSet layer,gpu::SurfacePaint plan) {
        gpu::begin_surface_paint(nullptr,image,screen,aperture,{80,80,80,80,v::kOutputDriven},programs,layer,plan);
    };
    paint(picture,repaint);
    assert(pass.load==At1VkLoadOp_Clear && pass.area==damage && pass.viewport==aperture);
    assert(pass.draws==1 && pass.drawn==repaint.crop.rect);
    assert((pass.scissor==PixelRect{0,0,100,80})); // Restore the HUD's full drawable.
    paint(picture,clear);
    assert(pass.load==At1VkLoadOp_Clear && pass.area==damage && !pass.draws);
    const auto overwrite=gpu::plan_surface_paint(screen,aperture,{},damage);
    paint(picture,overwrite);
    assert(pass.load==At1VkLoadOp_Undefined && pass.area==damage && pass.draws==1 && pass.drawn==damage);
    paint(nullptr,overwrite);
    assert(pass.load==At1VkLoadOp_Clear && pass.area.empty() && !pass.draws && !pass.group);

    gpu::BlitUniformCache cache;
    unsigned uploads{};
    const v::BlitParams params{80,80,80,80,0};
    try { cache.write(params,[](auto) { throw std::runtime_error("upload failed"); }); }
    catch (const std::runtime_error &) {}
    assert(!cache.valid());
    for (unsigned n=0;n<2;++n) cache.write(params,[&](auto) { ++uploads; });
    assert(cache.valid() && uploads==1);
}

namespace latest {
namespace gpu = ps2::renderer::gpu;
void wait_for(auto &event) {
    if (!event.try_acquire_for(std::chrono::seconds(3))) std::abort();
}
struct Picture {
    ps2::scene_source::SourceFrame<unsigned> stamp;
    Picture(std::uint32_t epoch,unsigned token) : stamp{token,epoch} {
        // Publication completed before queue handoff, even for an EE frame
        // whose future pacing edge has not arrived yet.
        stamp.ready_ns=gpu::surface_ns(SurfaceWorker::Clock::now()-std::chrono::milliseconds(7));
        stamp.host_time_ns=stamp.ready_ns+20'000'000;
    }
    Picture()=default;
};
struct Surface {
    std::binary_semaphore acquiring{0}, resume{0};
    std::counting_semaphore<8> recorded{0};
    bool first = true, retired{}, drained{}, closed{};
    std::binary_semaphore hidden{0};
    unsigned after_loss{};
    std::vector<unsigned> sources;
    void resize(unsigned, unsigned) {}
    gpu::DrawableState poll() {
        if (std::exchange(first, false)) {
            acquiring.release();
            wait_for(resume);
            return gpu::DrawableState::pending;
        }
        if (sources.size() == 4) {
            if (!after_loss++) {
                hidden.release();
                return gpu::DrawableState::revoked;
            }
            acquiring.release();
            wait_for(resume);
        }
        return gpu::DrawableState::ready;
    }
    void overlay(At1VkRect2D, const std::uint32_t *) {}
    std::uint64_t present(unsigned, unsigned, bool, std::nullptr_t) { std::abort(); }
    void retire() { retired = true; }
    std::optional<SurfaceWorker::Completion> collect(bool drain) {
        if (sources.size() == 1 && !retired) return {};
        if (sources.size() == 5 && !drain) return {};
        drained |= drain;
        const auto now = SurfaceWorker::Clock::now();
        return SurfaceWorker::Completion{
            sources.size() == 2 ? At1VkStatus_Outdated : At1VkStatus_Success, now, now, sources.size() == 1};
    }
    void close() { closed = true; }
};
struct Display {
    Picture picture{};
    void reset() { picture = {}; }
    void publish(Picture next) { picture = next; }
    bool has_selection() const { return picture.stamp.token != 0; }
    std::optional<gpu::PictureSubmission> present(Surface &surface, auto admit) {
        assert(admit());
        surface.sources.push_back(picture.stamp.token);
        const auto serial = surface.sources.size();
        surface.recorded.release();
        if (serial == 1) wait_for(surface.resume); // hold submission across a state load
        return gpu::PictureSubmission{{serial, picture.stamp.token, picture.stamp.epoch, 0, serial}, true, serial == 3};
    }
};
void check() {
    host_presentation::boundary.configure(0);
    Surface surface;
    Display display;
    gpu::LatestPictureWorker<Picture> worker;
    worker.start(surface, display, 100, 80);
    worker.publish({1,1});
    wait_for(surface.acquiring);
    // Both publications outrun WSI. Only the newest survives acquisition.
    worker.publish({1,2});
    worker.publish({1,3});
    surface.resume.release();
    wait_for(surface.recorded);
    worker.discard();
    worker.publish({2,4});
    worker.publish({1,5}); // a late seal cannot overwrite a new timeline
    surface.resume.release();
    // Outdated -> retry -> intermediate sample -> final sample.
    for (unsigned i = 0; i < 3; ++i) wait_for(surface.recorded);
    assert(worker.wide());
    worker.redraw();
    wait_for(surface.hidden);
    worker.signal();
    wait_for(surface.acquiring);
    assert(!worker.wide()); // occluded/lost until another successful Present
    surface.resume.release();
    wait_for(surface.recorded);
    worker.resize(0,0);
    worker.close();
    assert(!worker.wide()); // draining a success after minimize cannot restore visibility
    assert((surface.sources == std::vector<unsigned>{3,4,4,4,4}));
    assert(surface.retired && surface.drained && surface.closed && !worker.running());
    const auto stats = host_presentation::boundary.snapshot();
    assert(stats.presents == 4 && stats.failed == 1);
    namespace timing=ps2::session_timing;
    const auto visible=timing::session.snapshot(timing::Metric::source_to_present);
    assert(visible.samples==1 && visible.worst[0].frame==4 && visible.worst[0].epoch==2);
    assert(visible.worst[0].duration()>=std::chrono::milliseconds(7));
    assert(timing::session.snapshot(timing::Metric::source_handoff).samples==3);
}
} // namespace latest

int main() {
    latest::check();
    presentation_contracts();
    saturated_queue();
    SurfaceWorker worker([] {wakes.release();});
    auto surface=reinterpret_cast<At1VkSurface>(13);
    worker.acquire(surface);
    entered.acquire();
    assert(worker.busy() && !worker.take_image() && !worker.drawable_ready() && !worker.take_failed_acquisition());
    worker.retire_receipt(); // hiding must return even while acquire is blocked
    worker.acquire(surface); // restore reuses the outstanding native acquisition
    proceed.release();
    wakes.acquire();
    assert(worker.drawable_ready() && !worker.take_failed_acquisition());
    ps2::renderer::gpu::SurfaceFrame acquired(worker);
    assert(acquired && acquired.texture()==image && !worker.take_image());
    acquired.submit(surface);
    assert(!acquired);
    // Native command recording may still be blocked before a fence exists.
    // The source thread returned and WSI retains the acquired drawable.
    assert(!worker.admission() && worker.busy() && !worker.can_update() && !entered.try_acquire());
    SurfaceWorker::admitted(42,&worker);
    assert(worker.admission()==42);
    // The submit driver still owns this drawable. The source caller already
    // returned, and WSI must not call Present until the accepted receipt.
    assert(worker.busy() && releases==0 && !entered.try_acquire() && !worker.take_completion());
    const auto accepted=SurfaceWorker::Clock::now();
    worker.accepted(accepted,1234);
    entered.acquire();
    assert(worker.busy() && !worker.take_completion() && releases==0);
    proceed.release();
    wakes.acquire();
    const auto receipt=worker.take_completion();
    assert(receipt && receipt->status==At1VkStatus_Outdated && receipt->native_record_cpu_ns==1234 && receipt->submitted==accepted && receipt->submitted<=receipt->returned && !receipt->retired && releases==1 && !worker.take_completion());

    present_status=At1VkStatus_Success;
    worker.acquire(surface);
    entered.acquire();
    proceed.release();
    wakes.acquire();
    worker.retire_receipt(); // a ready drawable is also retained across suspend
    assert(worker.take_image()->image.texture==image && releases==1);
    worker.begin_submission(surface,image);
    SurfaceWorker::admitted(43,&worker);
    worker.accepted(SurfaceWorker::Clock::now()); // the submit owner dispatches the drawable
    assert(worker.admission()==43);
    entered.acquire();
    const auto hidden=SurfaceWorker::Clock::now();
    worker.retire_receipt(); // a blank scanout can retire input with Present still blocked
    assert(worker.busy() && !worker.take_completion());
    proceed.release();
    wakes.acquire();
    const auto late=worker.take_completion();
    assert(late && late->retired && late->status==At1VkStatus_Success && late->returned>=hidden);
    assert(releases==2 && !worker.take_completion());

    acquisition_status=At1VkSurfaceGetCurrentTextureStatus_Timeout;
    worker.acquire(surface);
    proceed.release();
    entered.acquire();
    worker.wait();
    // A concurrent resize cannot consume the error as an obsolete image.
    assert(!worker.can_update() && !worker.take_image());
    const auto timeout=worker.take_failed_acquisition();
    assert(timeout && timeout->image.status==acquisition_status && !timeout->image.texture && releases==2);
    assert(!worker.take_failed_acquisition() && !worker.drawable_ready());
    wakes.acquire(); // timeout
    for (const auto status:{At1VkSurfaceGetCurrentTextureStatus_Outdated,
                            At1VkSurfaceGetCurrentTextureStatus_Lost,
                            At1VkSurfaceGetCurrentTextureStatus_Error,
                            At1VkSurfaceGetCurrentTextureStatus_Occluded}) {
        acquisition_status=status;
        worker.acquire(surface);
        entered.acquire();
        proceed.release();
        wakes.acquire();
        assert(!worker.can_update() && !worker.drawable_ready() && !worker.take_image());
        const auto failure=worker.take_failed_acquisition();
        assert(failure && failure->image.status==status && !failure->image.texture);
        assert(worker.can_update() && !worker.take_failed_acquisition() && !worker.take_image());
    }
    // A failed acquire counts once, before the next admission. Timeout
    // retains visible geometry. Lost and occluded both revoke it.
    {
        ps2::renderer::gpu::SurfaceControl recovery;
        unsigned failures{},revocations{};
        const auto initial=host_presentation::boundary.snapshot();
        for (auto status:{At1VkSurfaceGetCurrentTextureStatus_Timeout,
                          At1VkSurfaceGetCurrentTextureStatus_Occluded,
                          At1VkSurfaceGetCurrentTextureStatus_Lost}) {
            acquisition_status=status;
            worker.acquire(surface);
            entered.acquire();
            proceed.release();
            wakes.acquire();
            auto collect=[&] {
                return recovery.consume_failure(worker,[&]{++failures;},[&]{++revocations;});
            };
            assert(collect() && !collect());
            const auto stats=host_presentation::boundary.snapshot();
            assert(stats.failed==initial.failed+failures && stats.presents==initial.presents);
            assert(revocations==failures-1);
        }
        assert(failures==3 && recovery.take()==ps2::renderer::gpu::SurfaceRecovery::surface);
    }
    acquisition_status=At1VkSurfaceGetCurrentTextureStatus_SuccessSuboptimal;
    worker.acquire(surface);
    proceed.release();
    entered.acquire();
    worker.wait();
    assert(worker.drawable_ready() && !worker.take_failed_acquisition());
    {
        ps2::renderer::gpu::SurfaceFrame cancelled(worker);
        assert(cancelled && cancelled.texture()==image);
    }
    worker.wait();
    assert(!worker.take_image() && releases==3 && release_owner!=std::this_thread::get_id());
    acquisition_status=At1VkSurfaceGetCurrentTextureStatus_SuccessOptimal;
    wakes.acquire(); // acquired, then discarded
    wakes.acquire(); // discard returned

    // A resize arriving during acquire preserves the source thread and the
    // single drawable limit. The stale image is released on the WSI thread.
    worker.acquire(surface);
    entered.acquire();
    assert(!worker.can_update());
    proceed.release();
    wakes.acquire();
    assert(worker.can_update() && worker.drawable_ready());
    auto config = AT1_VK_SURFACE_CONFIGURATION_INIT;
    config.width = 1224; config.height = 768;
    ps2::renderer::gpu::SurfaceControl control;
    control.request(ps2::renderer::gpu::SurfaceRecovery::swapchain);
    assert(!control.update(worker,surface,nullptr,{},config,[&] { return surface; }));
    assert(!control.pending());
    config.width = 640;
    entered.acquire();
    assert(releases==4 && observed_config.width==1224 && observed_config.height==768);
    assert(worker.busy() && !worker.can_update() && !worker.take_image());
    worker.acquire(surface);
    proceed.release();
    wakes.acquire();

    old_surface = surface;
    auto owner=surface;
    control.request(ps2::renderer::gpu::SurfaceRecovery::surface);
    control.request(ps2::renderer::gpu::SurfaceRecovery::swapchain);
    assert(!control.update(worker,surface,nullptr,{At1VkNativeSurfaceKind_Win32,nullptr,nullptr,1},config,
                           [&] { return std::exchange(owner,nullptr); }));
    assert(!owner && !control.pending());
    entered.acquire(); // old surface final retirement can block in the driver
    assert(worker.replacing() && !worker.can_update() && !worker.take_replacement());
    proceed.release();
    wakes.acquire();
    assert(worker.replacing() && worker.take_replacement()==replacement && !worker.replacing());
    assert(worker.can_update() && !worker.take_replacement());

    // Shutdown drains an already scheduled drawable even when native command
    // recording has not yet produced its fence and the panel was suspended.
    worker.acquire(surface);
    entered.acquire();
    proceed.release();
    worker.wait();
    assert(worker.take_image()->image.texture==image);
    worker.begin_submission(surface,image);
    worker.retire_receipt();
    assert(!worker.can_update() && !worker.admission());
    std::binary_semaphore draining(0),drained(0);
    std::thread shutdown([&] {
        draining.release();
        worker.wait();
        drained.release();
    });
    draining.acquire();
    assert(!drained.try_acquire());
    SurfaceWorker::admitted(44,&worker);
    assert(!drained.try_acquire());
    worker.accepted(SurfaceWorker::Clock::now());
    entered.acquire();
    assert(!drained.try_acquire() && !worker.can_update());
    proceed.release();
    drained.acquire();
    shutdown.join();
    const auto final=worker.take_completion();
    assert(final && final->retired && worker.admission()==44 &&
           releases==5 && worker.can_update());

    // A malformed native response cannot enter the recorder. A stray handle
    // must be released on WSI before reporting failure to the graphics owner.
    malformed=true;
    for (const auto status:{At1VkSurfaceGetCurrentTextureStatus_SuccessOptimal,
                            At1VkSurfaceGetCurrentTextureStatus_SuccessSuboptimal,
                            At1VkSurfaceGetCurrentTextureStatus_Lost}) {
        acquisition_status=status;
        worker.acquire(surface);
        entered.acquire();
        proceed.release();
        worker.wait();
        assert(!worker.can_update() && !worker.take_image() && !worker.drawable_ready());
        const auto failure=worker.take_failed_acquisition();
        const bool lost=status==At1VkSurfaceGetCurrentTextureStatus_Lost;
        assert(failure && !failure->image.texture &&
               failure->image.status==(lost ? status : At1VkSurfaceGetCurrentTextureStatus_Error));
        assert(releases==5u+lost && release_owner!=std::this_thread::get_id() && worker.can_update());
    }
}

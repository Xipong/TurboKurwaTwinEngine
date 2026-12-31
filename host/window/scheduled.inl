// For renderers that keep ordered source markers on the graphics queue.
// Include after the adapter declares its renderer and device operations.
// The display owner decides when exact diagnostics require every source.
namespace host_window {

bool g_gpu_present = false;
static std::atomic<bool> g_render_window_visible{false};
// Only actual drawable visibility can suspend scheduling. Quick-save notices
// are nonmodal paint, not a change to the running visual clock or scene demand.
void publish_window_mode() {
    const bool visible=g_window && !(SDL_GetWindowFlags(g_window)&(SDL_WINDOW_MINIMIZED|SDL_WINDOW_HIDDEN));
    if (g_render_window_visible.exchange(visible,std::memory_order_acq_rel)!=visible && g_gpu_present)
        ps2::wake_render_thread();
}

struct PresentationService {
    bool admitted{}, cap_limited{};
};
static PresentationService service_gpu_presentation(bool visible, ps2::tail_trace::WindowPresentTrace *trace = nullptr,
                                                     bool allow_record = true, bool successor_queued = false) {
    using ps2::tail_trace::WindowDecision;
    const auto begin=trace ? ps2::tail_trace::Clock::now() : ps2::tail_trace::Clock::time_point{};
    WindowDecision result=WindowDecision::unavailable;
    if (!visible) {
        ps2::renderer::gpu::suspend_presentation();
        result=WindowDecision::hidden;
    } else {
        ps2::renderer::gpu::set_visual_running(true);
        using ps2::renderer::gpu::PictureAdmission;
        switch (ps2::renderer::gpu::present_scheduled_picture(allow_record,successor_queued)) {
        case PictureAdmission::no_work: result=WindowDecision::no_work; break;
        case PictureAdmission::deferred: result=WindowDecision::capped; break;
        case PictureAdmission::pending: result=WindowDecision::pending; break;
        case PictureAdmission::admitted: result=WindowDecision::admitted; break;
        case PictureAdmission::rejected: result=WindowDecision::rejected; break;
        }
    }
    if (trace) trace->decision(ps2::picture_frame(),true,result,false,begin,host_presentation::boundary.deadline());
    return {result==WindowDecision::admitted,result==WindowDecision::capped};
}

void wait_for_render_event(std::uint32_t ticket, bool held_head, bool awaiting_gpu) {
    using Clock=host_presentation::Clock;
    const auto now=Clock::now();
    const bool ready = g_render_window_visible.load(std::memory_order_acquire) &&
        ps2::renderer::gpu::scheduled_picture_available() && !ps2::renderer::gpu::waiting_for_surface();
    const auto until = host_presentation::render_wakeup(now, ready, awaiting_gpu,
        ready ? host_presentation::boundary.deadline() : Clock::time_point{}, ps2::gpu_fence_poll_interval);
    if (!ps2::wait_render_deadline(until,ticket,held_head)) {
        const auto ms=std::chrono::duration_cast<std::chrono::milliseconds>(until-Clock::now()).count();
        if (held_head) std::this_thread::sleep_until(until);
        else if (ms<=0) std::this_thread::yield();
        else ps2::wait_render_work(int(ms),ticket);
    }
}

struct ScheduledDisplay {
    bool drain_diagnostic_sources{};
    host_presentation::SceneDemand demand;
    std::uint64_t peak_pending{}, superseded{};

    void start_scheduled_output() {
#ifdef _WIN32
        const auto dispatch_sent_messages=+[] {
            MSG message;
            PeekMessageW(&message,nullptr,0,0,PM_NOREMOVE|PM_QS_SENDMESSAGE);
        };
#else
        constexpr void (*dispatch_sent_messages)()=nullptr;
#endif
        ps2::renderer::gpu::start_presentation(ps2::wake_render_thread,dispatch_sent_messages);
        ps2::start_render_thread(!drain_diagnostic_sources);
        publish_window_mode();
    }

    ps2::Rendered render(RenderTurn &turn) {
        const bool visible=g_render_window_visible.load(std::memory_order_acquire);
        const auto [pending,consumed,observation]=ps2::source_queue_progress();
        peak_pending=std::max(peak_pending,pending);
        const bool exact=drain_diagnostic_sources;
        const bool allow_record=exact || !visible || demand.allow_visual(pending);
        const auto service=service_gpu_presentation(visible,turn.decisions,
            allow_record,demand.preparing());
        if(service.admitted || !visible || !ps2::renderer::gpu::scheduled_picture_available())demand.admitted();
        const bool ready=!visible || ps2::renderer::gpu::scene_requested();
        const auto selection=exact ? 0 : demand.select(consumed,pending,ready,observation,ps2::pin_latest_scene);
        const bool maintenance=!exact && !selection;
        const ps2::SceneRequest request{maintenance && pending ? consumed+pending : selection,maintenance};
        const bool held=maintenance && pending<=2 && !observation;
        const auto budget=service.cap_limited ? host_presentation::boundary.work_budget_ms(1.0) : 1.0;
        const bool capture_held=ps2::renderer::gpu::capture_source_pending();
        turn.begin_work(maintenance || capture_held);
        if (capture_held) return ps2::Rendered::idle;
        if (held) {
            ps2::renderer::gpu::service_capture_readbacks();
            return ps2::Rendered::idle;
        }
        return turn.submit([&] {
            const auto result = ps2::render_pending(true, budget, request);
            if (request.through) {
                const auto advanced = ps2::source_queue_progress().consumed - consumed;
                superseded += advanced - (result == ps2::Rendered::presented);
                if (result == ps2::Rendered::presented) demand.prepared();
            }
            return result;
        });
    }

    void drain_scheduled_output(auto sync_mode) {
        std::fprintf(stderr,"[scene-demand] peak_pending=%llu unshown_sources=%llu\n",
            static_cast<unsigned long long>(peak_pending),static_cast<unsigned long long>(superseded));
        ps2::enter_render_thread(); // Quiescent graphics ownership returns to SDL for final readback and teardown.
        // The EE may finish before the render owner consumes its last source.
        // Drain queued sources for the audit/captures without fabricating a
        // source or waiting for a frame that the game did not produce.
        while(drain_diagnostic_sources || ps2::renderer::profile_report_pending()) {
            const auto ticket=ps2::render_wake_ticket();
            sync_mode();
            poll();
            service_gpu_presentation(g_render_window_visible.load(std::memory_order_acquire));
            const bool capture_held=ps2::renderer::gpu::capture_source_pending();
            // The renderer yields at report markers. A zero work slice would
            // also expire the recording deadline inside each source.
            const auto state=capture_held ? ps2::Rendered::waiting : ps2::render_pending(true,1.0);
            if (state==ps2::Rendered::idle) break;
            if (ps2::render_waiting(state)) wait_for_render_event(ticket,true,state==ps2::Rendered::waiting_gpu);
        }
    }
};

} // namespace host_window

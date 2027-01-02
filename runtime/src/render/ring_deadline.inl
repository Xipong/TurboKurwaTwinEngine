// Exact waits for render queues with ordered scene markers. Include after
// ring_wait.inl so regular and deadline waits use the same wake ticket.
#ifdef _WIN32
struct Ring::DeadlineWait {
    host_simulation::DeadlineTimer timer;
    HANDLE wake = CreateEventW(nullptr,FALSE,FALSE,nullptr);
    ~DeadlineWait() { if (wake) CloseHandle(wake); }
};
Ring::Ring() = default;
Ring::~Ring() = default;
#endif

void Ring::notify_consumer([[maybe_unused]] std::uint32_t waiting) {
#ifdef _WIN32
    if (waiting == 2) {
        // The consumer initialized this persistent handle before publishing
        // the precise-wait flag. Its acquire exchange owns this notification.
        SetEvent(deadline_wait_->wake);
        return;
    }
#endif
    queue_wait::notify_one(posted_);
}

bool Ring::wait_for_deadline(std::chrono::steady_clock::time_point deadline,
                             std::uint32_t seen, bool held_marker) {
    using Clock = std::chrono::steady_clock;
    if (wake_ticket() != seen || Clock::now() >= deadline) return true;
#ifdef _WIN32
    // Allocate once on the consumer, never on the producer or per message.
    if (!deadline_wait_) deadline_wait_ = std::make_unique<DeadlineWait>();
    if (!deadline_wait_->wake || !deadline_wait_->timer.available()) return false;
    // Reset before arming and checking the ticket. A signal between the
    // caller's observation and arming is caught below; one after it sets the
    // event. An old timer signal is replaced by SetWaitableTimer.
    ResetEvent(deadline_wait_->wake);
#elif !defined(__linux__)
    (void)held_marker;
    return false;
#endif
    consumer_waiting_.store(2,std::memory_order_seq_cst);
    if (producer_waiting_.load(std::memory_order_seq_cst)) wake_producer();
    head_seen_ = head_.load(std::memory_order_seq_cst);
    const auto interrupted = [&] {
        return wake_ticket()!=seen || (!held_marker && (head_seen_!=read_ || boundary_pending()));
    };
    bool supported = true;
    if (!interrupted()) {
        const bool stats = this == &g_render && qs_on();
        const auto begin = stats ? now_us() : 0;
#ifdef _WIN32
        using TimerTick = std::chrono::duration<std::int64_t,std::ratio<1,10'000'000>>;
        const auto remaining=std::chrono::ceil<TimerTick>(deadline-Clock::now()).count();
        if (remaining>0) supported=deadline_wait_->timer.block(remaining,deadline_wait_->wake);
#elif defined(__linux__)
        const auto remaining = std::chrono::duration_cast<std::chrono::nanoseconds>(deadline-Clock::now()).count();
        if (remaining>0) {
            const timespec timeout{static_cast<time_t>(remaining/1'000'000'000),static_cast<long>(remaining%1'000'000'000)};
            ::syscall(SYS_futex,reinterpret_cast<std::uint32_t *>(&posted_),FUTEX_WAIT_PRIVATE,seen,&timeout,nullptr,0);
        }
#endif
        if (stats) {
            auto &q = g_qs;
            q.sleeps.fetch_add(1,std::memory_order_relaxed);
            const auto end = now_us();
            q.sleep_us.fetch_add(end-begin,std::memory_order_relaxed);
            q.report(end);
        }
    }
    consumer_waiting_.store(0,std::memory_order_relaxed);
    return supported;
}

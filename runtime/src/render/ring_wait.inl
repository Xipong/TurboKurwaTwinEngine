// Shared by the command and packet rings. The adapter supplies the payload
// storage, boundary_pending() and notification for its supported wait modes.
// Include once in the queue namespace after declaring g_render.
namespace {
queue_wait::QueueStats g_qs;
bool qs_on() { static const bool on = std::getenv("PS2_QUEUE_STATS") != nullptr; return on; }
std::uint64_t now_us() { return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

void count_post(std::uint64_t bytes) {
    g_qs.posts.fetch_add(1, std::memory_order_relaxed);
    g_qs.bytes.fetch_add(bytes, std::memory_order_relaxed);
}

} // namespace

// The head store pairs with the consumer's flag store below. At least one
// side observes the other's store before a consumer can enter the OS wait.
void Ring::publish() {
    if (this == &g_render && qs_on()) g_qs.publishes.fetch_add(1, std::memory_order_relaxed);
    published_ = write_;
    head_.store(write_, std::memory_order_seq_cst);
    if (consumer_waiting_.load(std::memory_order_seq_cst)) [[unlikely]] {
        if (const auto waiting = consumer_waiting_.exchange(0)) {
            posted_.fetch_add(1);
            if (this == &g_render && qs_on()) g_qs.notifies.fetch_add(1, std::memory_order_relaxed);
            notify_consumer(waiting);
        }
    }
}

// A full ring must first publish held writes so the consumer can make room.
void Ring::await_tail(std::uint64_t until_tail) {
    if (write_ != published_) publish();
    for (;;) {
        const std::uint32_t seen = freed_.load(std::memory_order_acquire);
        producer_waiting_.store(1, std::memory_order_seq_cst);
        tail_seen_ = tail_.load(std::memory_order_seq_cst);
        if (tail_seen_ >= until_tail) break;
#if defined(__linux__) || defined(_WIN32)
        queue_wait::wait(freed_, seen, 1);
#else
        (void)seen;
        std::this_thread::sleep_for(std::chrono::microseconds(100));
#endif
    }
    producer_waiting_.store(0, std::memory_order_relaxed);
}

void Ring::wake_producer() {
    if (producer_waiting_.exchange(0)) {
        freed_.fetch_add(1);
        queue_wait::notify_one(freed_);
    }
}

void Ring::wake() {
    posted_.fetch_add(1);
    if (const auto waiting = consumer_waiting_.exchange(0)) notify_consumer(waiting);
}

// Looking for new work for a few microseconds before going to sleep: a sleep and the wake-up of the other thread are two system calls
// PS2_SPIN_US=<n> sets how long to spin. The default is 0 (off).
static int spin_us() {
    static const int us = [] {
        const char *text = std::getenv("PS2_SPIN_US");
        return text ? std::atoi(text) : 0;
    }();
    return us;
}

void Ring::wait_for_work(int timeout_ms, std::uint32_t seen) {
    if (wake_ticket() != seen) return;
#if (defined(__linux__) || defined(_WIN32))
    if (const int us = spin_us(); us > 0) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(us);
        do {
            if (wake_ticket() != seen || head_.load(std::memory_order_acquire) != read_ || boundary_pending()) return;
            for (int i = 0; i < 16; ++i) {
#if defined(__x86_64__) || defined(_M_X64)
                __builtin_ia32_pause();
#endif
            }
        } while (std::chrono::steady_clock::now() < until);
    }
#endif
    // The other half of the pair in publish(): the flag store and the head load are seq_cst, so either the producer sees the flag
    // and wakes this thread, or this sees its new head and does not sleep.
    consumer_waiting_.store(1, std::memory_order_seq_cst);
    if (producer_waiting_.load(std::memory_order_seq_cst)) wake_producer();
    head_seen_ = head_.load(std::memory_order_seq_cst);
    if (head_seen_ != read_ || boundary_pending() || wake_ticket() != seen) {
        consumer_waiting_.store(0, std::memory_order_relaxed);
        return;
    }
    const bool stats = this == &g_render && qs_on();
    const auto start = stats ? now_us() : 0;
    queue_wait::wait(posted_, seen, timeout_ms);
    if (stats) {
        const auto end = now_us();
        g_qs.sleeps.fetch_add(1, std::memory_order_relaxed);
        g_qs.sleep_us.fetch_add(end - start, std::memory_order_relaxed);
        g_qs.report(end);
    }
    consumer_waiting_.store(0, std::memory_order_relaxed);   // awake (woken, timed out or never asleep): no wake needed until the next sleep
}

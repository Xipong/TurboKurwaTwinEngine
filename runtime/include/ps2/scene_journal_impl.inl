// Include once beside ring_wait.inl. The adapter classifies command IDs
// with journal_effect(Type) and instruments wait_for_space around await_tail.
void Ring::start(std::size_t slots, bool elastic) {
    if (!std::has_single_bit(slots) || active())
        throw std::logic_error("render queue requires a fresh power-of-two admission limit");
    commands_.start(std::min(slots, std::size_t{128}));
    source_history_.start(std::min(slots, std::size_t{64}));
    elastic_ = elastic;
    capacity_ = slots;
}

template<bool WaitForSpace, bool Defer>
bool Ring::put(Header message) {
    if (!active()) return false;
    if constexpr (!WaitForSpace) {
        if (write_ - tail_seen_ >= capacity_) [[unlikely]] {
            tail_seen_ = tail_.load(std::memory_order_acquire);
            if (write_ - tail_seen_ >= capacity_) return false;
        }
    } else if (!elastic_ && write_ - tail_seen_ >= capacity_) [[unlikely]] {
        tail_seen_ = tail_.load(std::memory_order_acquire);
        if (write_ - tail_seen_ >= capacity_)
            wait_for_space(write_ - capacity_ + 1);
    }
    auto &slot = commands_.producer_at(write_);
    slot.operand=std::exchange(prepared_,Operand{});
    slot.clock = producer_clock_;
    slot.header = message;
    ++write_;
    const auto effect = journal_effect(message.type);
    if (effect == JournalEffect::observe) observation_.store(write_,std::memory_order_release);
    if (effect != JournalEffect::none) observe_scene();
    ++producer_position_;
    if (this == &g_render && qs_on()) count_post(sizeof(Slot));
    if constexpr (!Defer) {
        if (!holding_ || write_ - published_ >= kBatchMessages) publish();
    }
    return true;
}

void Ring::post(Header message) {
    if (!put<true>(message)) throw std::logic_error("render queue has not started");
}

bool Ring::try_post(Header message,Admission admission) noexcept {
    // A new page can allocate even below the admission limit. Refusal must
    // not publish anything, including on allocation failure. On an elastic
    // journal the required put never enters wait_for_space.
    try { return elastic_ && admission==Admission::owned ? put<true>(message) : put<false>(message); }
    catch (const std::bad_alloc &) { return false; }
}

Ring::HeldMarker Ring::try_hold_owned(Header message) noexcept {
    try {
        if(!(elastic_ ? put<true,true>(message) : put<false,true>(message)))return {};
    } catch(const std::bad_alloc &) {return {};}
    hold();
    return {write_,commands_.producer_cursor()};
}

std::uint64_t Ring::defer_post(Header message) {
    return put<true, true>(message) ? write_ : 0;
}

void Ring::publish_vblank(std::uint32_t frame) {
    if (!active()) throw std::logic_error("render queue has not started");
    flush();
    // The frame can jump at restore. Publish its independent refresh count
    // with it. Odd revisions denote the short interval between field writes.
    producer_clock_.revision+=2;
    producer_clock_.frame=frame;
    ++producer_position_;
    clock_.store(producer_clock_.revision-1,std::memory_order_seq_cst);
    clock_frame_.store(frame,std::memory_order_seq_cst);
    clock_.store(producer_clock_.revision,std::memory_order_seq_cst);
    wake();
}

void Ring::seal(std::unique_ptr<Picture> picture) {
    if (!active() || !picture) throw std::logic_error("invalid source seal");
    // Reserve independently of the consumer. Even an idle work journal
    // can have many exact source observations at the same prefix.
    auto &slot = source_history_.producer_at(sealed_pictures_);
    flush();
    picture->after_work = write_;
    picture->clock = producer_clock_;
    slot = std::move(picture);
    ++producer_position_;
    writing_=nullptr;
    if(replaced_.empty()) {
        pictures_.store(++sealed_pictures_,std::memory_order_release);
    } else {
        {
            std::lock_guard lock(selection_);
            for(auto &old:replaced_) {
                old->replaced_at.store(sealed_pictures_+1,std::memory_order_relaxed);
                if(old->ordinal<=pinned_)continue;
                auto phase=Revision::open;
                old->phase.compare_exchange_strong(phase,Revision::retiring,std::memory_order_acq_rel);
            }
            pictures_.store(++sealed_pictures_,std::memory_order_release);
        }
        // Never mutate an acquired bank. A reader arriving during retirement
        // yields at the display marker until the sparse state is complete.
        for(auto &old:replaced_)if(old->phase.load(std::memory_order_relaxed)==Revision::retiring) {
            old->release_visuals();
            old->phase.store(Revision::compact,std::memory_order_release);
        }
        replaced_.clear();
    }
    wake();
}

bool Ring::peek(Header &header) {
    if (!active()) return false;
    if (!serving_clock_ && !serving_picture_) {
        Clock clock{clock_seen_,0};
        if (read_ == head_seen_) {
            // Acquire the trailing clock before looking for ordered work. If the
            // clock was produced later than a command, that command is visible.
            const auto revision=clock_.load(std::memory_order_seq_cst);
            if(revision!=clock_seen_ && !(revision&1)) {
                const auto frame=clock_frame_.load(std::memory_order_seq_cst);
                if(clock_.load(std::memory_order_seq_cst)==revision)clock={revision,frame};
            }
            head_seen_ = head_.load(std::memory_order_acquire);
        }
        // A head that includes work after a source synchronizes with its
        // publication as well. Sources at this prefix precede the next slot.
        Picture *picture = nullptr;
        if (consumed_pictures_ != pictures_.load(std::memory_order_acquire)) {
            auto *next = source_history_.consumer_at(consumed_pictures_).get();
            if (next->after_work == read_) picture = next;
        }
        if (picture) clock = picture->clock;
        else if (read_ != head_seen_) clock = commands_.consumer_at(read_).clock;
        // No renderer command or source could observe a clock between this
        // prefix and its predecessor. Only the latest edge needs to flush it.
        // A flush that already started retains the exact edge across retries.
        if (clock.revision != clock_seen_) serving_clock_ = clock;
        else serving_picture_ = picture;
    }
    if (serving_clock_) {
        header = {kVblank, serving_clock_->frame, 0};
        return true;
    }
    if (serving_picture_) {
        header = serving_picture_->header;
        return true;
    }
    if (read_ == head_seen_) {
        if (producer_waiting_.load(std::memory_order_relaxed)) [[unlikely]] wake_producer();
        return false;
    }
    header = commands_.consumer_at(read_).header;
    return true;
}

void Ring::pop() {
    ++consumer_position_;
    if (serving_clock_) {
        clock_seen_ = serving_clock_->revision;
        serving_clock_.reset();
        clock_done_.store(clock_seen_, std::memory_order_release);
        return;
    }
    if (serving_picture_) {
        source_history_.consumer_at(consumed_pictures_).reset();
        serving_picture_ = nullptr;
        pictures_done_.store(++consumed_pictures_, std::memory_order_release);
        return;
    }
    // Retire transport ownership at the marker, even at an idle page tail.
    // A partial delivery still owns its cell until it actually calls pop().
    commands_.consumer_at(read_).operand.retire();
    ++read_;
    tail_.store(read_, std::memory_order_release);
    if (producer_waiting_.load(std::memory_order_relaxed)) [[unlikely]] wake_producer();
}

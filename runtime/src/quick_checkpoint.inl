// Only the EE thread captures checkpoints. Each key owns its request bit
// and its 60-frame budget, including F8's rollback capture. Emergency F9
// runs on the window thread and never touches this state.
enum class Serialized { done, requeued, failed };

class CheckpointRequest {
public:
    explicit constexpr CheckpointRequest(unsigned bit) : bit_(bit) {}

    void reset() { attempts_ = 0; }

    Serialized capture(state::Writer &w, std::string &why, MachineCheckpoint layout) {
        try {
            capture_checkpoint(w, layout);
            reset();
            return Serialized::done;
        } catch (const kernel::CheckpointBusy &e) {
            if (++attempts_ < kTries) {
                g_requests.fetch_or(bit_);
                return Serialized::requeued;
            }
            why = e.what();
        } catch (const std::exception &e) {
            why = e.what();
        }
        reset();
        return Serialized::failed;
    }

private:
    static constexpr int kTries = 60;
    const unsigned bit_;
    int attempts_ = 0;
};

CheckpointRequest g_save{kSave}, g_load{kLoad}, g_report{kReport};

enum class LoadResult { loaded, refused, requeued, failed, rolled_back, halted };

// Preflight reads only the incoming image. Capture a complete fallback
// before touching live RAM. Both restores use the original admission, even
// if a failed subsystem restore left a different scene in memory.
LoadResult restore_quick_state(MachineCheckpoint layout, const std::vector<std::uint8_t> &data, std::string &why) {
    try {
        preflight_state_load(data.data(), data.size(), layout);
    } catch (const std::exception &error) {
        g_load.reset();
        why = error.what();
        return LoadResult::refused;
    }

    state::Writer before;
    switch (g_load.capture(before, why, layout)) {
    case Serialized::requeued: return LoadResult::requeued;
    case Serialized::failed: return LoadResult::failed;
    case Serialized::done: break;
    }
    if (before.out.empty()) {
        why = "the rollback checkpoint is empty";
        return LoadResult::failed;
    }
    try {
        MachineCheckpoint::prepare_file_load();
    } catch (const std::exception &error) {
        why = error.what();
        return LoadResult::failed;
    }
    const bool was_resumed = g_resumed;
    if (restore_checkpoint(data.data(), data.size(), layout)) return LoadResult::loaded;
    if (!restore_checkpoint(before.out.data(), before.out.size(), layout)) {
        halt("a quick load failed and could not be undone");
        return LoadResult::halted;
    }
    g_resumed = was_resumed;
    return LoadResult::rolled_back;
}

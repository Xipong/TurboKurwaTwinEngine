// Include after the installed medium supplies its read and tracing hooks.
namespace ps2::iop::kernel {
namespace {
cdvd::ReadAhead<InstalledMedia> g_read_ahead;

}

void complete_iop_disc_read(const Job &job) {
    if (auto data = await_disc_read(job)) publish_read(job.c, data.get(), std::size_t(job.b) * disc::kSector);
    else read_disc_to_iop(job.a, job.b, job.c);
}

bool movie_read_ready(const Job &job) { return g_read_ahead.ready(job); }
void stage_disc_read(const Job &job) { g_read_ahead.begin(job); }
void stage_disc_read(const Job &job, disc::NativeRead source) { g_read_ahead.begin(job, std::move(source)); }
void discard_disc_read(const Job &job) { if (g_read_ahead.matches(job)) g_read_ahead.reset(); }
std::unique_ptr<std::uint8_t[]> await_disc_read(const Job &job) { return g_read_ahead.take(job); }
namespace {

void issue_read(const Job &job) {
    schedule(now(), job);
    stage_disc_read(job);
}

}

void install_cdvd() {
    g_read_ahead.reset();
    cdvd::install<issue_read, [](const Job &job) {
        complete_iop_disc_read(job);
        return true;
    }>();
    cdvd::install_control(def);
    cdvd::install_status(def);
    def("cdvdman", 61, "sceCdStStop", fixed_result<1>);
}

void cdvd_state(ps2::state::Stream &s) {
    if (s.loading()) g_read_ahead.reset();
    cdvd::state(s);
}

} // namespace ps2::iop::kernel

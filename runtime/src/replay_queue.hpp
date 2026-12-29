#pragma once

#include "ordered_job_inbox.hpp"
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <utility>

namespace ps2::quick {

enum class ReplayDrain { available, required };

struct ReplayFailure {
    const char *operation{};
    std::error_code code;
};

[[noreturn]] inline void replay_io_error(const char *operation) {
    throw ReplayFailure{operation,std::error_code(errno,std::generic_category())};
}

// One producer owns post, flush and close. Only the worker accesses the writer.
// Periodic flushes travel with the immutable samples. Explicit flushes wait
// for a receipt. A full inbox reports failure before dropping any inputs.
template<class Sample,class Writer>
class ReplayQueue {
    struct Receipt {std::atomic<bool> done{};};
    struct Job {
        Job *next{};
        std::optional<Sample> sample;
        std::string text;
        std::optional<ReplayDrain> flush;
        std::shared_ptr<Receipt> receipt;
        std::size_t charge{};
    };
    static constexpr std::size_t byte_budget=128u<<20;
    static constexpr std::size_t job_limit=4096;
    std::FILE *file_; // transferred to the worker before any publication
    Writer writer_;
    OrderedJobInbox<Job> inbox_;
    std::atomic<bool> failed_{};
    std::atomic<std::size_t> pending_bytes_{},pending_jobs_{};
    ReplayFailure failure_; // published once, before failed_ release
    std::thread worker_;

    void fail(const char *operation,std::error_code error) noexcept {
        if(failed_.load(std::memory_order_relaxed))return;
        failure_={operation,error ? error : std::error_code(EIO,std::generic_category())};
        failed_.store(true,std::memory_order_release);
    }
    void write(Job &job) noexcept {
        if(!failed())try {
            writer_.write(file_,job.sample,job.text,job.flush);
        } catch(const ReplayFailure &error) {
            fail(error.operation,error.code);
        } catch(const std::system_error &error) {
            fail("write checkpoints for",error.code());
        } catch(...) {
            fail("process",std::make_error_code(std::errc::io_error));
        }
    }
    void process(Job &job) noexcept {
        write(job);
        pending_bytes_.fetch_sub(job.charge,std::memory_order_relaxed);
        pending_jobs_.fetch_sub(1,std::memory_order_relaxed);
        if(job.receipt) {
            job.receipt->done.store(true,std::memory_order_release);
            job.receipt->done.notify_one();
        }
    }
    void work() noexcept {
        bool dirty = false;
        inbox_.consume([&](Job &job) {
            dirty = !job.flush;
            process(job);
        });
        // fclose only drains stdio. A final short batch can still live in
        // the journal. Publish its ready prefix without waiting for the GPU.
        if (dirty && !failed()) {
            Job tail;
            tail.flush = ReplayDrain::available;
            write(tail);
        }
        if(std::fclose(file_))fail("close",std::error_code(errno ? errno : EIO,std::generic_category()));
        file_=nullptr;
    }
    void enqueue(std::unique_ptr<Job> job) noexcept {
        pending_bytes_.fetch_add(job->charge,std::memory_order_relaxed);
        pending_jobs_.fetch_add(1,std::memory_order_relaxed);
        inbox_.post(std::move(job));
    }
public:
    // The caller retains file ownership if construction throws.
    template<class... Args>
    explicit ReplayQueue(std::FILE *file,Args&&... args)
        :file_(file),writer_(std::forward<Args>(args)...) {
        if(!file)throw std::invalid_argument("invalid async replay recorder");
        worker_=std::thread([this]{work();});
    }
    ReplayQueue(const ReplayQueue&)=delete;
    ReplayQueue &operator=(const ReplayQueue&)=delete;
    ~ReplayQueue() {close();}
    bool failed() const noexcept {return failed_.load(std::memory_order_acquire);}
    std::optional<ReplayFailure> failure() const noexcept {return failed() ? std::optional<ReplayFailure>(failure_) : std::nullopt;}
    std::size_t pending_bytes() const noexcept {return pending_bytes_.load(std::memory_order_relaxed);}
    bool post(Sample sample,std::string text,bool flush) {
        if(failed() || inbox_.closing())return false;
        const auto charge=sizeof(Job)+text.capacity()+sample.retained_bytes();
        if(pending_jobs_.load(std::memory_order_relaxed)>=job_limit ||
           charge>byte_budget-std::min(byte_budget,pending_bytes()))
            throw std::system_error(std::make_error_code(std::errc::no_buffer_space),"replay writer backlog");
        auto job=std::make_unique<Job>();
        job->sample.emplace(std::move(sample));job->text=std::move(text);job->charge=charge;
        if(flush)job->flush=ReplayDrain::available;
        enqueue(std::move(job));
        return true;
    }
    bool flush(std::string text={},ReplayDrain drain=ReplayDrain::required) {
        if(failed() || inbox_.closing())return false;
        auto job=std::make_unique<Job>();
        const auto receipt=std::make_shared<Receipt>();
        job->text=std::move(text);job->flush=drain;job->receipt=receipt;
        job->charge=sizeof(Job)+job->text.capacity();
        enqueue(std::move(job));
        receipt->done.wait(false,std::memory_order_acquire);
        return !failed();
    }
    void close() noexcept {
        if(!worker_.joinable())return;
        inbox_.close();
        worker_.join();
    }
};

} // namespace ps2::quick

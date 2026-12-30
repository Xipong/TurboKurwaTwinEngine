#pragma once

#include <at1/vulkan_upload_stream.hpp>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace ps2::renderer::gpu::hw {

// One render owner packs complete ranges into a storage page. Readers may keep
// earlier ranges across later appends, page rollover and recording cancellation.
class NativeResidentGeometry {
    struct Initialization {
        at1::vulkan::UploadReceipt receipt;
        std::uint64_t admitted_recording{};
        bool ready{};
    };
public:
    using Ticket=std::shared_ptr<Initialization>;
    using Buffer=std::shared_ptr<std::remove_pointer_t<At1VkBuffer>>;
    struct Reservation {
        Buffer storage;
        Ticket initialization;
        std::uint32_t first_word{};
        std::span<std::uint32_t> words;
    };
private:
    const char *label_;
    At1VkBufferUsage usage_;
    At1VkDevice device_{};
    Buffer page_;
    std::unique_ptr<std::uint32_t[]> words_;
    std::unique_ptr<at1::vulkan::UploadStream> uploads_;
    Ticket pending_;
    std::size_t used_{},published_{},capacity_{},cpu_capacity_{};

    void roll(At1VkDevice device,std::size_t count) {
        flush();
        At1VkLimits limits{};
        if(at1VkDeviceGetLimits(device,&limits)!=At1VkStatus_Success)
            throw std::runtime_error("Cannot query resident geometry limits");
        const auto maximum=std::min(limits.maxBufferSize,limits.maxStorageBufferBindingSize)/sizeof(std::uint32_t);
        if(count>maximum)throw std::runtime_error("Resident geometry exceeds storage binding limit");
        const auto capacity=std::max<std::size_t>(count,std::min<std::size_t>(maximum,1u<<18));
        At1VkBufferDescriptor desc{};
        desc.label=at1VkText(label_);desc.size=capacity*sizeof(std::uint32_t);
        desc.usage=usage_|At1VkBufferUsage_Storage|At1VkBufferUsage_TransferDst;
        Buffer page(at1VkDeviceCreateBuffer(device,&desc),at1VkBufferRelease);
        if(!page)throw std::runtime_error("Cannot allocate resident geometry page");
        if(cpu_capacity_<capacity) {
            words_=std::make_unique_for_overwrite<std::uint32_t[]>(capacity);
            cpu_capacity_=capacity;
        }
        page_=std::move(page);capacity_=capacity;
        used_=published_=0;
    }
    static void admit(const Ticket &ticket,At1VkEncoder encoder,std::uint64_t recording) {
        if(!ticket->ready)throw std::logic_error("Unpublished resident geometry");
        if(recording && ticket->admitted_recording==recording)return;
        ticket->receipt.use(encoder);
        ticket->admitted_recording=recording;
    }
public:
    explicit NativeResidentGeometry(const char *label,At1VkBufferUsage additional_usage=0)
        :label_(label),usage_(additional_usage) {}
    NativeResidentGeometry(const NativeResidentGeometry &)=delete;
    void reset() {
        page_.reset();words_.reset();used_=published_=capacity_=cpu_capacity_=0;
        pending_.reset();uploads_.reset();device_=nullptr;
    }
    void flush() {
        if(published_==used_)return;
        auto capture=uploads_->capture();
        if(!at1VkUploadBuffer(device_,page_.get(),published_*sizeof(std::uint32_t),
            words_.get()+published_,(used_-published_)*sizeof(std::uint32_t)))
            throw std::runtime_error("Cannot upload resident geometry");
        pending_->receipt=capture.seal();
        pending_->ready=true;
        pending_.reset();
        published_=used_;
    }
    // Complete the returned span before another reservation or flush.
    [[nodiscard]] Reservation reserve(At1VkDevice device,std::size_t count) {
        if(!count)throw std::invalid_argument("Empty resident geometry range");
        if(device_!=device) {reset();device_=device;}
        if(!uploads_)uploads_=std::make_unique<at1::vulkan::UploadStream>(device);
        if(!page_ || count>capacity_-used_)roll(device,count);
        if(!pending_)pending_=std::make_shared<Initialization>();
        const auto first=used_;
        used_+=count;
        return {page_,pending_,static_cast<std::uint32_t>(first),{words_.get()+first,count}};
    }

    // Only one suffix can be unpublished. Rollover seals its ticket before
    // opening the next one, so even a multi-page recording needs just one
    // pending reference. The ticket stays with readers across cancellation.
    class Reads {
        friend class NativeResidentGeometry;
        NativeResidentGeometry &pages_;
        At1VkEncoder encoder_;
        Reads *parent_,*owner_;
        std::uint64_t recording_;
        Ticket pending_;
        inline static thread_local Reads *current_{};

        Reads(NativeResidentGeometry &pages,At1VkEncoder encoder)
            :pages_(pages),encoder_(encoder),parent_(current_),
             owner_(parent_ && &parent_->pages_==&pages && parent_->encoder_==encoder ? parent_->owner_ : this),
             recording_(owner_==this ? at1VkEncoderGetRecordingId(encoder) : owner_->recording_) {
            current_=this;
        }
    public:
        Reads(const Reads &)=delete;
        ~Reads() { current_=parent_; }
        void finish() {
            if(owner_!=this || !pending_)return;
            if(!pending_->ready)pages_.flush();
            admit(pending_,encoder_,recording_);
            pending_.reset();
        }
    };
    [[nodiscard]] Reads read(At1VkEncoder encoder) { return {*this,encoder}; }

    void use(const Ticket &ticket,At1VkEncoder encoder) {
        if(!ticket)return;
        auto *current=Reads::current_;
        auto *owner=current && &current->pages_==this && current->encoder_==encoder ? current->owner_ : nullptr;
        if(!ticket->ready) {
            if(ticket!=pending_)throw std::logic_error("Invalid resident geometry owner");
            if(owner) {
                if(owner->pending_!=ticket) {
                    if(owner->pending_)admit(owner->pending_,encoder,owner->recording_);
                    owner->pending_=ticket;
                }
                return;
            }
            flush();
        }
        admit(ticket,encoder,owner ? owner->recording_ : at1VkEncoderGetRecordingId(encoder));
    }
};
} // namespace ps2::renderer::gpu::hw

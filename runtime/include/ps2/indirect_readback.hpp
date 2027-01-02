#pragma once
#include <at1/vulkan.h>
#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ps2 {
// An optional indirect pass observer. Encoders can be abandoned or combined;
// only a submitted command schedules invalidation. The frame and its observer
// live through the last callback, without relying on the recording thread.
template<class Frame>
class IndirectReadback {
public:
    struct BucketRange {
        unsigned count, candidates;
        std::uint64_t count_offset, roster_offset;
        unsigned block{};
    };

private:
    struct Readback {
        std::shared_ptr<Frame> frame;
        std::vector<BucketRange> ranges;
        unsigned flush{};
        bool detail{};
        std::uint64_t bytes{};
        At1VkBuffer buffer{};
        ~Readback() { if (buffer) at1VkBufferRelease(buffer); }
    };

    struct EncoderWork {
        std::vector<std::shared_ptr<Frame>> frames;
        std::vector<std::unique_ptr<Readback>> readbacks;

        void watch(Frame &frame) {
            if (std::ranges::none_of(frames,[&](const auto &known) { return known.get()==&frame; }))
                frames.push_back(frame.shared_from_this());
        }

        void discard() {
            for (const auto &frame:frames) frame->discarded=true;
        }
    };

    std::mutex mutex_;
    std::unordered_map<At1VkEncoder,EncoderWork> encoders_;
    std::unordered_map<At1VkCommandBuffer,EncoderWork> commands_;

    static void readback_complete(At1VkSubmissionStatus status, At1VkText, void *data) {
        std::unique_ptr<Readback> item(static_cast<Readback *>(data));
        auto &frame=*item->frame;
        if (status!=At1VkSubmissionStatus_Success || !at1VkBufferInvalidate(item->buffer,0,item->bytes)) {
            frame.incomplete=true;
            return;
        }
        const auto *values=static_cast<const std::uint32_t *>(at1VkBufferHostPointer(item->buffer));
        if (values) {
            for (unsigned block=0;block<item->ranges.size();++block) {
                const auto range=item->ranges[block];
                const auto *roster=values+4*range.count;
                for (unsigned bucket=0;bucket<range.count;++bucket,values+=4) {
                    const auto draws=values[0], visible=values[1], first=values[2];
                    if (draws>visible || first>range.candidates || visible>range.candidates-first) {
                        frame.incomplete=true;
                        continue;
                    }
                    frame.indirect_draws+=draws;
                    frame.indirect_visible+=visible;
                    if (item->detail) {
                        std::array<char,2048> candidates{};
                        auto *end=candidates.data();
                        for (unsigned i=0;i<visible;++i) {
                            const auto last=candidates.data()+candidates.size()-1;
                            if (i && end!=last) *end++=',';
                            const auto value=roster[first+i];
                            if (value<first || value>=range.candidates) frame.incomplete=true;
                            const auto written=std::to_chars(end,last,value);
                            if (written.ec!=std::errc{}) {
                                frame.incomplete=true;
                                break;
                            }
                            end=written.ptr;
                        }
                        *end='\0';
                        frame.bucket(item->flush,range.block,bucket,visible,draws,first,
                                     visible ? candidates.data() : "-");
                    }
                }
                if (item->detail) values+=range.candidates;
            }
        } else frame.incomplete=true;
    }
public:
    void watch(At1VkEncoder encoder,Frame &current) {
        const std::lock_guard lock(mutex_);
        encoders_[encoder].watch(current);
    }

    void capture(Frame &current,bool detail,At1VkDevice device,At1VkEncoder encoder,At1VkBuffer output,
                 std::span<const BucketRange> ranges,unsigned flush) {
        auto item=std::make_unique<Readback>();
        item->frame=current.shared_from_this();
        item->flush=flush;
        item->detail=detail;
        item->ranges.assign(ranges.begin(),ranges.end());
        for (const auto range:ranges) item->bytes+=16ull*range.count+(item->detail ? 4ull*range.candidates : 0);
        auto desc=At1VkBufferDescriptor{};
        desc.size=item->bytes;
        desc.usage=At1VkBufferUsage_TransferDst;desc.memory=At1VkMemory_Readback;
        item->buffer=at1VkDeviceCreateBuffer(device,&desc);
        if (!item->buffer) {
            current.incomplete=true;
            return;
        }
        std::uint64_t offset=0;
        for (const auto range:ranges) {
            const auto bytes=16ull*range.count;
            at1VkEncoderCopyBufferToBuffer(encoder,output,range.count_offset,item->buffer,offset,bytes);
            offset+=bytes;
            if (item->detail) {
                const auto roster_bytes=4ull*range.candidates;
                at1VkEncoderCopyBufferToBuffer(encoder,output,range.roster_offset,item->buffer,offset,roster_bytes);
                offset+=roster_bytes;
            }
        }
        const std::lock_guard lock(mutex_);
        auto &work=encoders_[encoder];
        work.watch(*item->frame);
        work.readbacks.push_back(std::move(item));
    }

    void finished(At1VkEncoder encoder,At1VkCommandBuffer commands) {
        const std::lock_guard lock(mutex_);
        auto item=encoders_.extract(encoder);
        if (item.empty()) return;
        if (!commands) {
            item.mapped().discard();
            return;
        }
        commands_.emplace(commands,std::move(item.mapped()));
    }

    void submit(At1VkDevice device,At1VkSubmissionIndex submission,std::span<const At1VkCommandBuffer> commands) {
        for (const auto command:commands) {
            EncoderWork item;
            {
                const std::lock_guard lock(mutex_);
                auto found=commands_.extract(command);
                if (found.empty()) continue;
                item=std::move(found.mapped());
            }
            for (const auto &frame:item.frames) ++frame->submissions;
            for (auto &readback:item.readbacks) {
                auto *data=readback.release();
                auto cb=At1VkSubmissionCallbackInfo{};
                cb.callback=readback_complete;
                cb.context=data;
                at1VkOnSubmissionComplete(device,submission,cb);
            }
        }
    }

    void discard(At1VkEncoder encoder) {
        const std::lock_guard lock(mutex_);
        auto item=encoders_.extract(encoder);
        if (!item.empty()) item.mapped().discard();
    }

    void discard(At1VkCommandBuffer command) {
        const std::lock_guard lock(mutex_);
        auto item=commands_.extract(command);
        if (!item.empty()) item.mapped().discard();
    }
};
} // namespace ps2

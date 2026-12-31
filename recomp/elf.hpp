#pragma once

#include "ps2/native_image.hpp"

#include <cstdint>
#include <cstring>
#include <map>
#include <optional>
#include <string>
#include <span>
#include <utility>
#include <vector>

namespace recomp {

struct Segment {
    std::uint32_t address{};
    std::vector<std::uint8_t> bytes;
    bool executable{};
};

class Image {
public:
    static Image load(const std::string &path);
    static Image load(std::span<const std::uint8_t> data);

    std::uint32_t entry() const { return entry_; }
    ps2::ee::ImageLayout layout() const & { return {entry_, source_size_, placements_}; }
    ps2::ee::ImageLayout layout() const && = delete;
    const std::vector<Segment> &segments() const { return segments_; }
    const std::map<std::uint32_t, std::string> &symbols() const { return symbols_; }
    std::pair<std::uint32_t, std::uint32_t> text() const { return text_; }

    std::optional<std::uint32_t> word(std::uint32_t address) const;
    bool executable(std::uint32_t address) const;
    void each_word(const auto &visit) const {
        for (const auto &segment : segments_)
            for (std::size_t i = 0; i + 4 <= segment.bytes.size(); i += 4) {
                std::uint32_t word;
                std::memcpy(&word, segment.bytes.data() + i, 4);
                visit(word);
            }
    }

private:
    std::uint32_t entry_{};
    std::size_t source_size_{};
    std::vector<ps2::ee::Placement> placements_;
    std::vector<Segment> segments_;
    std::map<std::uint32_t, std::string> symbols_;
    std::pair<std::uint32_t, std::uint32_t> text_{};
};

}

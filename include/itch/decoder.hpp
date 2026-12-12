#pragma once

#include "itch/event.hpp"

#include <istream>
#include <span>
#include <stdexcept>
#include <vector>

namespace itch {

enum class ReadStatus { frame, terminator, boundary_eof };

struct Frame {
    FramePosition position;
    std::vector<unsigned char> payload;
};

class DecodeError : public std::runtime_error {
public:
    DecodeError(FramePosition position, const std::string& reason);
    FramePosition position() const noexcept { return position_; }

private:
    FramePosition position_;
};

class FrameReader {
public:
    explicit FrameReader(std::istream& input) : input_(input) {}
    ReadStatus next(Frame& frame);

private:
    std::istream& input_;
    FramePosition next_{0, 1};
    ReadStatus status_{ReadStatus::frame};
};

Record decode(FramePosition position, std::span<const unsigned char> payload);

}  // namespace itch

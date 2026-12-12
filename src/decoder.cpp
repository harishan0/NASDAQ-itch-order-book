#include "itch/decoder.hpp"

#include <array>
#include <string_view>

namespace itch {
namespace {

std::size_t read_bytes(std::istream& input, std::span<unsigned char> bytes,
                       FramePosition position) {
    try {
        input.read(reinterpret_cast<char*>(bytes.data()),
                   static_cast<std::streamsize>(bytes.size()));
    } catch (const std::ios_base::failure&) {
        // Classify exceptions from streams that enable failbit or eofbit.
        if (!input.eof() || input.bad()) {
            throw DecodeError(position, "input read failed");
        }
    }
    if (input.bad() || (input.fail() && !input.eof())) {
        throw DecodeError(position, "input read failed");
    }
    return static_cast<std::size_t>(input.gcount());
}

class Payload {
public:
    Payload(FramePosition position, std::span<const unsigned char> bytes)
        : position_(position), bytes_(bytes) {}

    template <typename T, std::size_t Width = sizeof(T)>
    T integer(std::size_t offset) const {
        static_assert(Width <= sizeof(T));
        T value{};
        for (const auto byte : field(offset, Width)) {
            value = static_cast<T>((value << 8) | byte);
        }
        return value;
    }

    char character(std::size_t offset) const {
        return static_cast<char>(field(offset, 1).front());
    }

    std::string symbol() const {
        const auto bytes = field(11, 8);
        std::string_view padded(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        const auto end = padded.find_last_not_of(' ');
        return end == padded.npos ? std::string{} : std::string(padded.substr(0, end + 1));
    }

    void expect_length(char type, std::size_t size) const {
        if (bytes_.size() != size) {
            throw DecodeError(position_, std::string("type ") + type + " has payload length " +
                std::to_string(bytes_.size()) + ", expected " + std::to_string(size));
        }
    }

private:
    std::span<const unsigned char> field(std::size_t offset, std::size_t size) const {
        if (offset > bytes_.size() || size > bytes_.size() - offset) {
            throw DecodeError(position_, "payload too short for field at offset " +
                std::to_string(offset) + " (" + std::to_string(size) + " bytes)");
        }
        return bytes_.subspan(offset, size);
    }

    FramePosition position_;
    std::span<const unsigned char> bytes_;
};

Event decode_event(char type, const Payload& payload, FramePosition position) {
    switch (type) {
    case 'S':
        payload.expect_length(type, 12);
        return SystemEvent{payload.character(11)};
    case 'R':
        payload.expect_length(type, 39);
        return StockDirectory{payload.symbol()};
    case 'A':
    case 'F': {
        payload.expect_length(type, type == 'A' ? 36 : 40);
        const auto side = payload.character(19);
        if (side != 'B' && side != 'S') {
            throw DecodeError(position, "invalid buy/sell indicator on add");
        }
        return Mutation{Add{payload.integer<OrderId>(11), side == 'B' ? Side::bid : Side::ask,
                            payload.integer<Price>(32), payload.integer<Quantity, 4>(20)}};
    }
    case 'E':
    case 'C':
    case 'X':
        payload.expect_length(type, type == 'E' ? 31 : type == 'C' ? 36 : 23);
        // The execution price in C does not change the order's displayed price.
        return Mutation{Reduce{payload.integer<OrderId>(11), payload.integer<Quantity, 4>(19)}};
    case 'D':
        payload.expect_length(type, 19);
        return Mutation{Delete{payload.integer<OrderId>(11)}};
    case 'U':
        payload.expect_length(type, 35);
        return Mutation{Replace{payload.integer<OrderId>(11), payload.integer<OrderId>(19),
                                payload.integer<Price>(31), payload.integer<Quantity, 4>(27)}};
    default:
        return Skipped{};
    }
}

}  // namespace

DecodeError::DecodeError(FramePosition position, const std::string& reason)
    : std::runtime_error("frame " + std::to_string(position.ordinal) + " at byte " +
                         std::to_string(position.byte_offset) + ": " + reason),
      position_(position) {}

ReadStatus FrameReader::next(Frame& frame) {
    if (status_ != ReadStatus::frame) {
        return status_;
    }

    frame.position = next_;
    std::array<unsigned char, 2> prefix{};
    const auto prefix_read = read_bytes(input_, prefix, next_);
    if (prefix_read == 0 && input_.eof()) {
        frame.payload.clear();
        status_ = ReadStatus::boundary_eof;
        return status_;
    }
    if (prefix_read != prefix.size()) {
        throw DecodeError(next_, "truncated two-byte frame length");
    }

    const std::size_t size = (static_cast<std::size_t>(prefix[0]) << 8) | prefix[1];
    frame.payload.resize(size);
    if (size == 0) {
        status_ = ReadStatus::terminator;
        return status_;
    }
    if (read_bytes(input_, frame.payload, next_) != size) {
        throw DecodeError(next_, "truncated frame payload (expected " + std::to_string(size) +
                                " bytes, got " + std::to_string(input_.gcount()) + ")");
    }

    next_.byte_offset += prefix.size() + size;
    ++next_.ordinal;
    return ReadStatus::frame;
}

Record decode(FramePosition position, std::span<const unsigned char> bytes) {
    const Payload payload(position, bytes);
    const Header header{payload.character(0), payload.integer<Locate>(1),
                        payload.integer<std::uint16_t>(3), payload.integer<std::uint64_t, 6>(5)};
    return Record{position, header, decode_event(header.type, payload, position)};
}

}  // namespace itch

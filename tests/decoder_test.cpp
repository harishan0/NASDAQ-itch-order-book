#include "itch/decoder.hpp"

#include <cstdlib>
#include <initializer_list>
#include <iostream>
#include <sstream>
#include <string_view>
#include <utility>

namespace {

using namespace itch;
using Bytes = std::vector<unsigned char>;

void require(bool condition, std::string_view description) {
    if (!condition) {
        std::cerr << description << '\n';
        std::exit(EXIT_FAILURE);
    }
}

template <typename Action>
void expect_error(Action action, FramePosition position, std::string_view reason) {
    try {
        action();
    } catch (const DecodeError& error) {
        require(error.position().byte_offset == position.byte_offset, "error byte offset");
        require(error.position().ordinal == position.ordinal, "error frame ordinal");
        require(std::string_view(error.what()).find(reason) != std::string_view::npos,
                error.what());
        return;
    }
    require(false, "expected contextual decode error");
}

Bytes payload(char type, std::initializer_list<unsigned char> fields) {
    Bytes result{static_cast<unsigned char>(type), 0x12, 0x34, 0x56, 0x78,
                 0x12, 0x34, 0x56, 0x78, 0x9a, 0xbc};
    result.insert(result.end(), fields.begin(), fields.end());
    return result;
}

void append_frame(std::string& wire, const Bytes& bytes) {
    wire.push_back(static_cast<char>(bytes.size() >> 8));
    wire.push_back(static_cast<char>(bytes.size() & 0xff));
    if (!bytes.empty()) {
        wire.append(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    }
}

template <typename T>
T mutation(const Bytes& bytes) {
    return std::get<T>(std::get<Mutation>(decode({0, 1}, bytes).event));
}

void test_messages() {
    const auto system = decode({17, 2}, payload('S', {'O'}));
    require(system.position.byte_offset == 17 && system.position.ordinal == 2, "record position");
    require(system.header.type == 'S' && system.header.locate == 0x1234 &&
            system.header.tracking == 0x5678 && system.header.timestamp_ns == 0x123456789abcULL,
            "common header and six-byte timestamp");
    require(std::get<SystemEvent>(system.event).code == 'O', "system event code");

    auto directory = payload('R', {'A', 'A', 'P', 'L', ' ', ' ', ' ', ' '});
    directory.resize(39);
    require(std::get<StockDirectory>(decode({0, 1}, directory).event).symbol == "AAPL",
            "stock directory symbol is trimmed");
    directory[18] = 'X';
    require(std::get<StockDirectory>(decode({0, 1}, directory).event).symbol == "AAPL   X",
            "stock directory trims only trailing spaces");

    auto add = payload('A', {0xf1, 2, 3, 4, 5, 6, 7, 8, 'B', 0, 0, 1, 0xf4,
                             'A', 'A', 'P', 'L', ' ', ' ', ' ', ' ', 0, 0x12, 0xd6, 0x87});
    const auto bid = mutation<Add>(add);
    require(bid.id == 0xf102030405060708ULL && bid.side == Side::bid &&
            bid.quantity == 500 && bid.price == 1234567, "unattributed bid fields");
    add[0] = 'F';
    add[19] = 'S';
    add.insert(add.end(), {'N', 'S', 'D', 'Q'});
    const auto ask = mutation<Add>(add);
    require(ask.id == bid.id && ask.side == Side::ask && ask.price == bid.price &&
            ask.quantity == bid.quantity, "attributed ask fields");

    auto reduction = payload('X', {0xf1, 2, 3, 4, 5, 6, 7, 8, 0x81, 0, 0, 0x80});
    for (const char type : {'X', 'E', 'C'}) {
        reduction[0] = static_cast<unsigned char>(type);
        reduction.resize(type == 'X' ? 23 : type == 'E' ? 31 : 36);
        if (type == 'C') {
            reduction[31] = 'Y';
            reduction[35] = 0x19;
        }
        const auto event = mutation<Reduce>(reduction);
        require(event.id == bid.id && event.quantity == 0x81000080ULL,
                "displayed reduction uses order reference and shares");
    }
    reduction[0] = 'D';
    reduction.resize(19);
    require(mutation<Delete>(reduction).id == bid.id, "delete order reference");

    const auto replacement = mutation<Replace>(payload('U', {0xf1, 2, 3, 4, 5, 6, 7, 8,
                                                               0x81, 0, 0, 0, 0, 0, 0, 7,
                                                               0, 0, 0, 44, 0, 1, 0x86, 0xa0}));
    require(replacement.old_id == bid.id && replacement.new_id == 0x8100000000000007ULL &&
            replacement.quantity == 44 && replacement.price == 100000, "replace fields");

    auto trade = payload('P', {});
    trade.resize(44);
    const auto skipped = decode({0, 1}, trade);
    require(skipped.header.type == 'P' && std::holds_alternative<Skipped>(skipped.event),
            "trade does not produce a displayed mutation");
}

void test_framing() {
    std::string wire;
    auto long_payload = payload('Z', {});
    long_payload.resize(258, 0xfe);
    append_frame(wire, long_payload);
    append_frame(wire, payload('S', {'C'}));

    std::istringstream prefix(wire);
    FrameReader prefix_reader(prefix);
    Frame frame;
    require(prefix_reader.next(frame) == ReadStatus::frame && frame.position.byte_offset == 0 &&
            frame.position.ordinal == 1 && frame.payload == long_payload, "two-byte frame length");
    require(prefix_reader.next(frame) == ReadStatus::frame && frame.position.byte_offset == 260 &&
            frame.position.ordinal == 2 && frame.payload.size() == 12, "second frame position");
    require(prefix_reader.next(frame) == ReadStatus::boundary_eof &&
            frame.position.byte_offset == 274 && frame.position.ordinal == 3 && frame.payload.empty(),
            "boundary EOF is distinct from a terminator");

    append_frame(wire, {});
    std::istringstream complete(wire);
    FrameReader complete_reader(complete);
    require(complete_reader.next(frame) == ReadStatus::frame, "first frame before terminator");
    require(complete_reader.next(frame) == ReadStatus::frame, "second frame before terminator");
    require(complete_reader.next(frame) == ReadStatus::terminator &&
            frame.position.byte_offset == 274 && frame.position.ordinal == 3 && frame.payload.empty(),
            "explicit terminator at third position");
    require(complete_reader.next(frame) == ReadStatus::terminator, "terminator is terminal");
}

void test_malformed() {
    const FramePosition position{27, 3};
    expect_error([&] { decode(position, Bytes{}); }, position, "payload too short");
    expect_error([&] { decode(position, Bytes{'Z', 0, 0}); }, position, "payload too short");

    const std::pair<char, std::size_t> sizes[] = {
        {'S', 12}, {'R', 39}, {'A', 36}, {'F', 40}, {'E', 31},
        {'C', 36}, {'X', 23}, {'D', 19}, {'U', 35},
    };
    for (const auto& [type, size] : sizes) {
        auto bytes = payload(type, {});
        bytes.resize(size - 1);
        expect_error([&] { decode(position, bytes); }, position, "payload length");
        bytes.resize(size + 1);
        expect_error([&] { decode(position, bytes); }, position, "payload length");
    }

    auto invalid_side = payload('A', {});
    invalid_side.resize(36);
    invalid_side[19] = '?';
    expect_error([&] { decode(position, invalid_side); }, position, "invalid buy/sell");

    std::string wire;
    append_frame(wire, payload('S', {'O'}));
    wire.push_back('\0');
    std::istringstream short_length(wire);
    FrameReader length_reader(short_length);
    Frame frame;
    require(length_reader.next(frame) == ReadStatus::frame, "frame before truncated length");
    expect_error([&] { length_reader.next(frame); }, {14, 2}, "truncated two-byte frame length");

    wire.push_back('\x0c');
    wire.append("S");
    std::istringstream short_payload(wire);
    short_payload.exceptions(std::ios::failbit | std::ios::badbit);
    FrameReader payload_reader(short_payload);
    require(payload_reader.next(frame) == ReadStatus::frame, "frame before truncated payload");
    expect_error([&] { payload_reader.next(frame); }, {14, 2}, "expected 12 bytes, got 1");

    std::istringstream failed_input;
    failed_input.setstate(std::ios::badbit);
    FrameReader failed_reader(failed_input);
    expect_error([&] { failed_reader.next(frame); }, {0, 1}, "input read failed");
}

}  // namespace

int main() {
    test_messages();
    test_framing();
    test_malformed();
}

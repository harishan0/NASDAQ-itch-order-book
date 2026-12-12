#pragma once

#include <cstdint>
#include <string>
#include <variant>

namespace itch {

using OrderId = std::uint64_t;
using Price = std::uint32_t;
using Quantity = std::uint64_t;
using Locate = std::uint16_t;

enum class Side { bid, ask };

struct FramePosition {
    std::uint64_t byte_offset{};
    std::uint64_t ordinal{};
};

struct Header {
    char type{};
    Locate locate{};
    std::uint16_t tracking{};
    std::uint64_t timestamp_ns{};
};

struct SystemEvent { char code; };
struct StockDirectory { std::string symbol; };
struct Add { OrderId id; Side side; Price price; Quantity quantity; };
struct Reduce { OrderId id; Quantity quantity; };
struct Delete { OrderId id; };
struct Replace { OrderId old_id; OrderId new_id; Price price; Quantity quantity; };
struct Skipped {};

using Mutation = std::variant<Add, Reduce, Delete, Replace>;
using Event = std::variant<SystemEvent, StockDirectory, Mutation, Skipped>;

struct Record {
    FramePosition position;
    Header header;
    Event event;
};

}  // namespace itch

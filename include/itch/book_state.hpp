#pragma once

#include "itch/event.hpp"

namespace itch {

struct Level {
    Price price;
    Quantity quantity;
    bool operator==(const Level&) const = default;
};

struct OrderState {
    OrderId id;
    Side side;
    Price price;
    Quantity quantity;
    bool operator==(const OrderState&) const = default;
};

}  // namespace itch

#include "itch/reference_book.hpp"

#include <algorithm>
#include <limits>
#include <string>
#include <type_traits>

namespace itch {
namespace {

[[noreturn]] void invalid_order(const char* reason, OrderId id) {
    throw std::runtime_error(std::string(reason) + " " + std::to_string(id));
}

Quantity add_quantity(Quantity aggregate, Quantity quantity, OrderId id) {
    if (quantity > std::numeric_limits<Quantity>::max() - aggregate) {
        invalid_order("displayed quantity overflow for order", id);
    }
    return aggregate + quantity;
}

}  // namespace

void ReferenceBook::apply(const Mutation& mutation) {
    std::visit([this](const auto& event) {
        using EventType = std::decay_t<decltype(event)>;
        if constexpr (std::is_same_v<EventType, Add>) {
            add(event);
        } else if constexpr (std::is_same_v<EventType, Reduce>) {
            reduce(event);
        } else if constexpr (std::is_same_v<EventType, Delete>) {
            erase(event);
        } else {
            replace(event);
        }
    }, mutation);
}

ReferenceBook::Levels& ReferenceBook::levels(Side side) {
    return side == Side::bid ? bids_ : asks_;
}

const ReferenceBook::Levels& ReferenceBook::levels(Side side) const {
    return side == Side::bid ? bids_ : asks_;
}

void ReferenceBook::add(const Add& event) {
    if (event.quantity == 0) {
        invalid_order("zero quantity for new order", event.id);
    }

    const auto [order, inserted] = orders_.emplace(
        event.id, OrderState{event.id, event.side, event.price, event.quantity});
    if (!inserted) {
        invalid_order("duplicate live order", event.id);
    }

    try {
        auto [level, new_level] = levels(event.side).try_emplace(event.price, event.quantity);
        if (!new_level) {
            level->second = add_quantity(level->second, event.quantity, event.id);
        }
    } catch (...) {
        orders_.erase(order);
        throw;
    }
}

void ReferenceBook::reduce(const Reduce& event) {
    const auto order = orders_.find(event.id);
    if (order == orders_.end()) {
        invalid_order("unknown order", event.id);
    }
    auto& state = order->second;
    if (event.quantity == 0 || event.quantity > state.quantity) {
        invalid_order("invalid reduction for order", event.id);
    }

    auto& side = levels(state.side);
    const auto level = side.find(state.price);
    level->second -= event.quantity;
    state.quantity -= event.quantity;
    if (level->second == 0) {
        side.erase(level);
    }
    if (state.quantity == 0) {
        orders_.erase(order);
    }
}

void ReferenceBook::erase(const Delete& event) {
    const auto order = orders_.find(event.id);
    if (order == orders_.end()) {
        invalid_order("unknown order", event.id);
    }
    const auto& state = order->second;
    auto& side = levels(state.side);
    const auto level = side.find(state.price);
    level->second -= state.quantity;
    if (level->second == 0) {
        side.erase(level);
    }
    orders_.erase(order);
}

void ReferenceBook::replace(const Replace& event) {
    const auto order = orders_.find(event.old_id);
    if (order == orders_.end()) {
        invalid_order("unknown order", event.old_id);
    }
    if (event.quantity == 0) {
        invalid_order("zero quantity for replacement order", event.new_id);
    }

    const auto old = order->second;
    auto& side = levels(old.side);
    const auto old_level = side.find(old.price);
    const auto destination = event.price == old.price ? old_level : side.find(event.price);
    const Quantity destination_quantity = destination == old_level
        ? old_level->second - old.quantity
        : (destination == side.end() ? 0 : destination->second);
    const Quantity total = add_quantity(destination_quantity, event.quantity, event.new_id);

    const auto [new_order, inserted] = orders_.emplace(
        event.new_id, OrderState{event.new_id, old.side, event.price, event.quantity});
    if (!inserted) {
        invalid_order("duplicate live order", event.new_id);
    }

    if (destination == side.end()) {
        try {
            side.emplace(event.price, total);
        } catch (...) {
            orders_.erase(new_order);
            throw;
        }
    } else {
        destination->second = total;
    }

    if (destination != old_level) {
        old_level->second -= old.quantity;
        if (old_level->second == 0) {
            side.erase(old_level);
        }
    }
    // Inserting the new reference can rehash the index and invalidate the old iterator.
    orders_.erase(event.old_id);
}

std::optional<Level> ReferenceBook::best(Side side) const {
    const auto& book_side = levels(side);
    if (book_side.empty()) {
        return std::nullopt;
    }
    const auto& [price, quantity] = side == Side::bid ? *book_side.rbegin() : *book_side.begin();
    return Level{price, quantity};
}

std::vector<Level> ReferenceBook::depth(Side side, std::size_t limit) const {
    const auto& book_side = levels(side);
    const auto count = std::min(limit, book_side.size());
    std::vector<Level> result;
    result.reserve(count);

    const auto append = [&result, count](auto level) {
        for (std::size_t index = 0; index < count; ++index, ++level) {
            result.push_back(Level{level->first, level->second});
        }
    };
    if (side == Side::bid) {
        append(book_side.rbegin());
    } else {
        append(book_side.begin());
    }
    return result;
}

std::vector<OrderState> ReferenceBook::orders() const {
    std::vector<OrderState> result;
    result.reserve(orders_.size());
    for (const auto& [id, state] : orders_) {
        result.push_back(state);
    }
    std::ranges::sort(result, {}, &OrderState::id);
    return result;
}

void ReferenceBook::validate() const {
    Levels expected_bids;
    Levels expected_asks;
    for (const auto& [id, state] : orders_) {
        if (id != state.id || state.quantity == 0) {
            invalid_order("invalid live order state for order", id);
        }
        auto& expected = state.side == Side::bid ? expected_bids : expected_asks;
        auto& aggregate = expected[state.price];
        aggregate = add_quantity(aggregate, state.quantity, id);
    }
    if (bids_ != expected_bids || asks_ != expected_asks) {
        throw std::logic_error("displayed depth differs from live orders");
    }

    std::optional<Level> expected_bid;
    std::optional<Level> expected_ask;
    if (!expected_bids.empty()) {
        const auto& [price, quantity] = *expected_bids.rbegin();
        expected_bid = Level{price, quantity};
    }
    if (!expected_asks.empty()) {
        const auto& [price, quantity] = *expected_asks.begin();
        expected_ask = Level{price, quantity};
    }
    if (best(Side::bid) != expected_bid || best(Side::ask) != expected_ask) {
        throw std::logic_error("best prices differ from live orders");
    }
}

}  // namespace itch

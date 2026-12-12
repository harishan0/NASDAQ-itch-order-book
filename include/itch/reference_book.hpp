#pragma once

#include "itch/book_state.hpp"

#include <cstddef>
#include <map>
#include <optional>
#include <stdexcept>
#include <unordered_map>
#include <vector>

namespace itch {

class ReferenceBook {
public:
    void apply(const Mutation& mutation);
    std::optional<Level> best(Side side) const;
    std::vector<Level> depth(Side side, std::size_t limit) const;
    std::vector<OrderState> orders() const;
    std::size_t order_count() const noexcept { return orders_.size(); }
    void validate() const;

private:
    using Levels = std::map<Price, Quantity>;
    Levels& levels(Side side);
    const Levels& levels(Side side) const;

    void add(const Add& event);
    void reduce(const Reduce& event);
    void erase(const Delete& event);
    void replace(const Replace& event);

    std::unordered_map<OrderId, OrderState> orders_;
    Levels bids_;
    Levels asks_;
};

}  // namespace itch

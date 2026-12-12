#pragma once

#include "itch/reference_book.hpp"

#include <chrono>
#include <memory>
#include <vector>

namespace itch {

using ReplayClock = std::chrono::steady_clock;

struct RoutedUpdate {
    FramePosition position;
    std::size_t symbol;
    Mutation mutation;
    ReplayClock::time_point start;
};

struct SymbolBook {
    ReferenceBook book;
    std::uint64_t applied{};
};

struct WorkerStats {
    std::uint64_t applied{};
    std::size_t high_water{};
    std::uint64_t wait_ns{};
    std::uint64_t apply_ns{};
    std::vector<std::uint64_t> latency_ns;
};

class Dispatcher {
public:
    virtual ~Dispatcher() = default;
    virtual void submit(const RoutedUpdate& update) = 0;
    // After drain, books and statistics can be inspected until the next submit.
    virtual void drain() = 0;
};

void apply_routed(SymbolBook& target, WorkerStats& stats, const RoutedUpdate& update, bool profile);

// Each worker owns symbol indices congruent to its index modulo stats.size().
std::unique_ptr<Dispatcher> make_workers(std::vector<SymbolBook>& books,
    std::vector<WorkerStats>& stats, std::size_t capacity, bool profile);

}  // namespace itch

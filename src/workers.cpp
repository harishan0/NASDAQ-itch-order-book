#include "itch/dispatch.hpp"

#include <algorithm>
#include <condition_variable>
#include <exception>
#include <mutex>
#include <thread>

namespace itch {
namespace {

constexpr std::size_t batch_size = 32;

struct Queue {
    std::mutex mutex;
    std::condition_variable ready;
    std::condition_variable progress;
    std::vector<RoutedUpdate> slots;
    std::size_t head{};
    std::size_t size{};
    bool stopping{};
    std::exception_ptr failure;
    std::thread thread;

    // Dispatcher-only cursor. Unpublished events occupy free ring slots, so
    // staging never increases the capacity available to a shard.
    std::size_t tail{};
    std::size_t staged{};
    std::size_t available{};
};

class BookWorkers final : public Dispatcher {
public:
    BookWorkers(std::vector<SymbolBook>& books, std::vector<WorkerStats>& stats,
                std::size_t capacity, bool profile)
        : books_(books), stats_(stats), queues_(stats.size()), profile_(profile) {
        if (queues_.empty() || capacity == 0) {
            throw std::invalid_argument("worker count and capacity must be positive");
        }
        for (auto& queue : queues_) {
            queue.slots.resize(capacity);
            queue.available = capacity;
        }
        try {
            for (std::size_t i = 0; i < queues_.size(); ++i) {
                queues_[i].thread = std::thread([this, i] { consume(queues_[i], stats_[i]); });
            }
        } catch (...) {
            shutdown();
            throw;
        }
    }

    ~BookWorkers() override { shutdown(); }

    void submit(const RoutedUpdate& update) override {
        const auto worker = update.symbol % queues_.size();
        auto& queue = queues_[worker];
        auto& stats = stats_[worker];
        if (queue.available == 0) {
            await_space(queue, stats);
        }
        queue.slots[queue.tail] = update;
        if (++queue.tail == queue.slots.size()) {
            queue.tail = 0;
        }
        --queue.available;
        if (++queue.staged == batch_size || queue.available == 0) {
            publish(queue, stats);
        }
    }

    void drain() override {
        for (std::size_t i = 0; i < queues_.size(); ++i) {
            if (queues_[i].staged != 0) {
                publish(queues_[i], stats_[i]);
            }
        }
        for (auto& queue : queues_) {
            std::unique_lock lock(queue.mutex);
            // A popped update still owns its book until application completes.
            queue.progress.wait(lock, [&] { return queue.failure || queue.size == 0; });
            if (queue.failure) {
                std::rethrow_exception(queue.failure);
            }
            queue.available = queue.slots.size();
        }
    }

private:
    void await_space(Queue& queue, WorkerStats& stats) {
        std::unique_lock lock(queue.mutex);
        if (queue.size == queue.slots.size()) {
            const auto start = profile_ ? ReplayClock::now() : ReplayClock::time_point{};
            queue.progress.wait(lock, [&] { return queue.failure || queue.size < queue.slots.size(); });
            if (profile_) {
                const auto elapsed = ReplayClock::now() - start;
                stats.wait_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count();
            }
        }
        if (queue.failure) {
            std::rethrow_exception(queue.failure);
        }
        queue.available = queue.slots.size() - queue.size;
    }

    static void publish(Queue& queue, WorkerStats& stats) {
        std::lock_guard lock(queue.mutex);
        if (queue.failure) {
            std::rethrow_exception(queue.failure);
        }
        const bool was_empty = queue.size == 0;
        queue.size += queue.staged;
        queue.staged = 0;
        queue.available = queue.slots.size() - queue.size;
        stats.high_water = std::max(stats.high_water, queue.size);
        if (was_empty) {
            queue.ready.notify_one();
        }
    }

    void consume(Queue& queue, WorkerStats& stats) noexcept {
        try {
            std::unique_lock lock(queue.mutex);
            for (;;) {
                queue.ready.wait(lock, [&] { return queue.stopping || queue.size != 0; });
                if (queue.stopping) {
                    return;
                }
                // Keep this contiguous range counted until its final update
                // completes, so the producer cannot reuse it during application.
                const auto count = std::min({batch_size, queue.size, queue.slots.size() - queue.head});
                lock.unlock();
                for (std::size_t i = 0; i < count; ++i) {
                    const auto& update = queue.slots[queue.head + i];
                    apply_routed(books_[update.symbol], stats, update, profile_);
                }
                lock.lock();
                const bool was_full = queue.size == queue.slots.size();
                queue.head = (queue.head + count) % queue.slots.size();
                queue.size -= count;
                if (was_full || queue.size == 0) {
                    queue.progress.notify_one();
                }
            }
        } catch (...) {
            stop(std::current_exception());
        }
    }

    // A failure on one shard must also wake a dispatcher blocked on another.
    void stop(std::exception_ptr failure) noexcept {
        for (auto& queue : queues_) {
            std::lock_guard lock(queue.mutex);
            queue.stopping = true;
            if (!queue.failure) {
                queue.failure = failure;
            }
            queue.ready.notify_one();
            queue.progress.notify_one();
        }
    }

    void shutdown() noexcept {
        stop(nullptr);
        for (auto& queue : queues_) {
            if (queue.thread.joinable()) {
                queue.thread.join();
            }
        }
    }

    std::vector<SymbolBook>& books_;
    std::vector<WorkerStats>& stats_;
    std::vector<Queue> queues_;
    bool profile_;
};

}  // namespace

std::unique_ptr<Dispatcher> make_workers(std::vector<SymbolBook>& books,
    std::vector<WorkerStats>& stats, std::size_t capacity, bool profile) {
    return std::make_unique<BookWorkers>(books, stats, capacity, profile);
}

}  // namespace itch

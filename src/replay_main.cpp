#include "itch/decoder.hpp"
#include "itch/dispatch.hpp"
#include "itch/reference_book.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <optional>
#include <string_view>
#include <type_traits>
#include <utility>
#include <unordered_map>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#else
#include <sys/resource.h>
#endif

void itch::apply_routed(SymbolBook& target, WorkerStats& stats, const RoutedUpdate& update, bool profile) {
    const auto start = profile ? ReplayClock::now() : ReplayClock::time_point{};
    try {
        target.book.apply(update.mutation);
    } catch (const std::exception& error) {
        throw DecodeError(update.position, "symbol index " + std::to_string(update.symbol) +
                                          ", " + error.what());
    }
    if (profile) {
        const auto end = ReplayClock::now();
        stats.apply_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count();
        stats.latency_ns.push_back(std::chrono::duration_cast<std::chrono::nanoseconds>(end - update.start).count());
    }
    ++stats.applied;
    ++target.applied;
}

namespace {

using namespace itch;
using Clock = std::chrono::steady_clock;
using Counts = std::array<std::uint64_t, 256>;

struct Options {
    std::string file;
    std::string symbol;
    std::vector<std::string> symbols;
    std::size_t workers = 0;
    std::size_t capacity = 1024;
    bool profile = false;
    std::string mode = "replay";
    std::string variant = "reference";
    std::optional<std::uint64_t> max_frames;
    std::uint64_t begin = 0;
    std::uint64_t count = 0;
    std::uint64_t checkpoint = 0;
    bool validate = false;
};

constexpr std::string_view usage =
    "itch_replay --file PATH --symbol SYMBOL [--mode replay|bench] [--variant reference] "
    "[--max-frames N] [--validate] [--checkpoint N] [--begin N --count N]\n"
    "itch_replay --file PATH --symbols AAPL,MSFT [--workers N] [--capacity N] "
    "[--max-frames N] [--profile | --checkpoint FRAMES]\n";

std::uint64_t parse_count(std::string_view text, std::string_view option) {
    std::uint64_t number{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), number);
    if (error != std::errc{} || end != text.data() + text.size()) {
        throw std::invalid_argument("expected an unsigned integer for " + std::string(option));
    }
    return number;
}

Options parse_options(int argc, char* argv[]) {
    Options options;
    bool multi_flags = false;
    for (int index = 1; index < argc; ++index) {
        const std::string_view flag = argv[index];
        if (flag == "--profile") {
            options.profile = true;
            multi_flags = true;
            continue;
        }
        if (flag == "--validate") {
            options.validate = true;
            continue;
        }
        if (++index == argc) {
            throw std::invalid_argument("missing value for " + std::string(flag));
        }
        const std::string_view value = argv[index];
        if (flag == "--file") {
            options.file = value;
        } else if (flag == "--symbol") {
            options.symbol = value;
        } else if (flag == "--symbols") {
            auto remaining = value;
            while (true) {
                const auto comma = remaining.find(',');
                const auto symbol = remaining.substr(0, comma);
                if (symbol.empty() || symbol.size() > 8 ||
                    std::ranges::find(options.symbols, symbol) != options.symbols.end()) {
                    throw std::invalid_argument("expected unique 1 to 8 character symbols");
                }
                options.symbols.emplace_back(symbol);
                if (comma == remaining.npos) {
                    break;
                }
                remaining.remove_prefix(comma + 1);
            }
        } else if (flag == "--workers") {
            multi_flags = true;
            options.workers = parse_count(value, flag);
        } else if (flag == "--capacity") {
            multi_flags = true;
            options.capacity = parse_count(value, flag);
            if (options.capacity == 0) {
                throw std::invalid_argument("--capacity must be positive");
            }
        } else if (flag == "--mode") {
            options.mode = value;
        } else if (flag == "--variant") {
            options.variant = value;
        } else if (flag == "--max-frames") {
            options.max_frames = parse_count(value, flag);
            if (*options.max_frames == 0) {
                throw std::invalid_argument("--max-frames must be positive");
            }
        } else if (flag == "--begin") {
            options.begin = parse_count(value, flag);
        } else if (flag == "--count") {
            options.count = parse_count(value, flag);
        } else if (flag == "--checkpoint") {
            options.checkpoint = parse_count(value, flag);
            if (options.checkpoint == 0) {
                throw std::invalid_argument("--checkpoint must be positive");
            }
        } else {
            throw std::invalid_argument("unknown option " + std::string(flag));
        }
    }
    if (options.file.empty() || options.symbol.empty() == options.symbols.empty() || options.symbol.size() > 8) {
        throw std::invalid_argument("--file and exactly one of --symbol or --symbols are required");
    }
    if (options.symbols.empty() && multi_flags) {
        throw std::invalid_argument("--workers, --capacity and --profile require --symbols");
    }
    if (!options.symbols.empty() && options.mode != "replay") {
        throw std::invalid_argument("--symbols requires replay mode");
    }
    if (options.profile && (options.validate || options.checkpoint != 0)) {
        throw std::invalid_argument("profile and validate in separate runs");
    }
#ifndef ITCH_WORKERS
    if (options.workers != 0) {
        throw std::invalid_argument("worker support is unavailable in this build");
    }
#endif
    if (options.variant != "reference") {
        throw std::invalid_argument("unsupported book variant " + options.variant);
    }
    if (options.mode == "bench") {
        if (options.count == 0 || options.count > std::numeric_limits<std::uint64_t>::max() - options.begin) {
            throw std::invalid_argument("bench requires a positive --count and a representable window");
        }
        if (options.validate || options.checkpoint != 0) {
            throw std::invalid_argument("validation and checkpoints require replay mode");
        }
    } else if (options.mode != "replay" || options.begin != 0 || options.count != 0) {
        throw std::invalid_argument("expected replay mode or bench mode with --begin and --count");
    }
    return options;
}

void write_string(std::ostream& output, std::string_view value) {
    constexpr char hex[] = "0123456789abcdef";
    output << '"';
    for (const char character : value) {
        const auto byte = static_cast<unsigned char>(character);
        if (byte == '"' || byte == '\\') {
            output << '\\' << character;
        } else if (byte < 0x20 || byte >= 0x7f) {
            output << "\\u00" << hex[byte >> 4] << hex[byte & 0xf];
        } else {
            output << character;
        }
    }
    output << '"';
}

void write_counts(std::ostream& output, const Counts& counts) {
    output << '{';
    bool first = true;
    for (std::size_t index = 0; index < counts.size(); ++index) {
        if (counts[index] == 0) {
            continue;
        }
        if (!std::exchange(first, false)) {
            output << ',';
        }
        const char key = static_cast<char>(index);
        write_string(output, std::string_view(&key, 1));
        output << ':' << counts[index];
    }
    output << '}';
}

std::optional<double> process_cpu_seconds() {
#ifdef _WIN32
    FILETIME created{}, exited{}, kernel{}, user{};
    if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) {
        return std::nullopt;
    }
    const auto ticks = [](FILETIME value) {
        return (static_cast<std::uint64_t>(value.dwHighDateTime) << 32) | value.dwLowDateTime;
    };
    return static_cast<double>(ticks(kernel) + ticks(user)) / 10'000'000.0;
#else
    rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) != 0) {
        return std::nullopt;
    }
    const auto seconds = [](timeval value) {
        return static_cast<double>(value.tv_sec) + static_cast<double>(value.tv_usec) / 1e6;
    };
    return seconds(usage.ru_utime) + seconds(usage.ru_stime);
#endif
}

std::optional<std::uint64_t> peak_rss_bytes() {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS memory{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &memory, sizeof(memory))) {
        return memory.PeakWorkingSetSize;
    }
#else
    rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) == 0) {
#ifdef __APPLE__
        return static_cast<std::uint64_t>(usage.ru_maxrss);
#else
        return static_cast<std::uint64_t>(usage.ru_maxrss) * 1024;
#endif
    }
#endif
    return std::nullopt;
}

struct FeedStats {
    std::optional<Locate> locate;
    std::uint64_t frames = 0;
    std::uint64_t mutations = 0;
    std::uint64_t irrelevant = 0;
    std::uint64_t skipped = 0;
    std::uint64_t directories = 0;
    std::uint64_t errors = 0;
    std::uint64_t decode_ns = 0;
    Counts mutation_mix{};
    Counts irrelevant_mix{};
    Counts skipped_mix{};
    Counts system_events{};
    std::string_view stop = "error";
};

template <typename Consumer>
void read_feed(const Options& options, FeedStats& stats, Consumer consume) {
    std::ifstream input(options.file, std::ios::binary);
    if (!input) {
        throw std::runtime_error("cannot open input file " + options.file);
    }
    FrameReader reader(input);
    Frame frame;
    const auto frame_limit = options.max_frames.value_or(std::numeric_limits<std::uint64_t>::max());
    while (stats.frames < frame_limit) {
        const auto status = reader.next(frame);
        if (status != ReadStatus::frame) {
            if (status == ReadStatus::terminator) {
                if (input.peek() != std::char_traits<char>::eof()) {
                    throw DecodeError(frame.position, "trailing data after the BinaryFILE terminator");
                }
                if (input.bad()) {
                    throw DecodeError(frame.position, "input read failed after the BinaryFILE terminator");
                }
            }
            stats.stop = status == ReadStatus::terminator ? "terminator" : "boundary_eof";
            if (options.symbols.empty() && !stats.locate) {
                throw DecodeError(frame.position, "no stock directory entry for " + options.symbol);
            }
            return;
        }

        ++stats.frames;
        const auto start = options.profile ? Clock::now() : Clock::time_point{};
        const auto record = decode(frame.position, frame.payload);
        if (options.profile) {
            stats.decode_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
        }
        if (!consume(record)) {
            stats.stop = "mutation_limit";
            return;
        }
    }
    stats.stop = "frame_limit";
}

template <typename Consumer>
void scan(const Options& options, FeedStats& stats, Consumer consume) {
    read_feed(options, stats, [&](const Record& record) {
        const auto type = static_cast<unsigned char>(record.header.type);
        if (const auto* mutation = std::get_if<Mutation>(&record.event)) {
            if (!stats.locate || record.header.locate != *stats.locate) {
                ++stats.irrelevant;
                ++stats.irrelevant_mix[type];
            } else {
                const bool more = consume(record, *mutation, stats.mutations);
                ++stats.mutations;
                ++stats.mutation_mix[type];
                return more;
            }
        } else if (const auto* directory = std::get_if<StockDirectory>(&record.event)) {
            ++stats.directories;
            if (directory->symbol == options.symbol) {
                if (record.header.locate == 0 || (stats.locate && *stats.locate != record.header.locate)) {
                    throw DecodeError(record.position, "invalid stock locate for " + options.symbol);
                }
                stats.locate = record.header.locate;
            } else if (stats.locate && *stats.locate == record.header.locate) {
                throw DecodeError(record.position, "selected stock locate was reassigned");
            }
        } else if (const auto* system = std::get_if<SystemEvent>(&record.event)) {
            ++stats.system_events[static_cast<unsigned char>(system->code)];
        } else {
            ++stats.skipped;
            ++stats.skipped_mix[type];
        }
        return true;
    });
}

void write_feed_stats(std::ostream& output, const FeedStats& stats) {
    output << ",\"frames\":" << stats.frames << ",\"mutations\":" << stats.mutations
           << ",\"irrelevant\":" << stats.irrelevant << ",\"skipped\":" << stats.skipped
           << ",\"directories\":" << stats.directories
           << ",\"errors\":" << stats.errors << ",\"session_complete\":"
           << (stats.stop == "terminator" ? "true" : "false") << ",\"stop\":";
    write_string(output, stats.stop);
    output << ",\"locate\":";
    if (stats.locate) {
        output << *stats.locate;
    } else {
        output << "null";
    }
    output << ",\"feed_mutation_mix\":";
    write_counts(output, stats.mutation_mix);
    output << ",\"irrelevant_mix\":";
    write_counts(output, stats.irrelevant_mix);
    output << ",\"skipped_mix\":";
    write_counts(output, stats.skipped_mix);
    output << ",\"system_events\":";
    write_counts(output, stats.system_events);
}

struct Update {
    Mutation mutation;
    FramePosition position;
    char type;
};

template <typename Book>
void apply_update(Book& book, const Mutation& mutation, FramePosition position, char type) {
    try {
        book.apply(mutation);
    } catch (const std::exception& error) {
        const auto order = std::visit([](const auto& event) {
            if constexpr (std::is_same_v<std::decay_t<decltype(event)>, Replace>) {
                return event.old_id;
            } else {
                return event.id;
            }
        }, mutation);
        throw DecodeError(position, std::string("type ") + type + ", order " + std::to_string(order) +
                                    ": " + error.what());
    }
}

std::uint64_t order_digest(const std::vector<OrderState>& orders) {
    // FNV-1a over ordered, fixed-width little-endian fields.
    std::uint64_t state = 14695981039346656037ULL;
    const auto append = [&state](std::uint64_t value, int bytes) {
        for (int index = 0; index < bytes; ++index) {
            state ^= value & 0xff;
            state *= 1099511628211ULL;
            value >>= 8;
        }
    };
    for (const auto& order : orders) {
        append(order.id, 8);
        append(order.side == Side::bid ? 0 : 1, 1);
        append(order.price, 4);
        append(order.quantity, 8);
    }
    return state;
}

void write_level(std::ostream& output, std::optional<Level> level) {
    if (level) {
        output << "{\"price\":" << level->price << ",\"quantity\":" << level->quantity << '}';
    } else {
        output << "null";
    }
}

struct Snapshot {
    std::uint64_t mutations;
    std::size_t orders;
    std::uint64_t digest;
    std::optional<Level> best_bid;
    std::optional<Level> best_ask;
    std::vector<Level> bids;
    std::vector<Level> asks;
};

template <typename Book>
Snapshot snapshot(const Book& book, std::uint64_t mutations, std::size_t depth) {
    return {mutations, book.order_count(), order_digest(book.orders()),
            book.best(Side::bid), book.best(Side::ask),
            book.depth(Side::bid, depth), book.depth(Side::ask, depth)};
}

void write_snapshot(std::ostream& output, const Snapshot& value) {
    output << "{\"mutations\":" << value.mutations << ",\"live_orders\":" << value.orders
           << ",\"order_digest\":\"" << std::hex << std::setw(16) << std::setfill('0') << value.digest
           << std::dec << std::setfill(' ') << "\",\"best_bid\":";
    write_level(output, value.best_bid);
    output << ",\"best_ask\":";
    write_level(output, value.best_ask);
    const auto write_depth = [&output](const std::vector<Level>& levels) {
        output << '[';
        for (std::size_t index = 0; index < levels.size(); ++index) {
            if (index != 0) {
                output << ',';
            }
            write_level(output, levels[index]);
        }
        output << ']';
    };
    output << ",\"bids\":";
    write_depth(value.bids);
    output << ",\"asks\":";
    write_depth(value.asks);
    output << '}';
}

void write_envelope(std::ostream& output, const Options& options, const FeedStats& stats) {
    output << "{\"mode\":";
    write_string(output, options.mode);
    output << ",\"variant\":";
    write_string(output, options.variant);
    output << ",\"symbol\":";
    write_string(output, options.symbol);
    write_feed_stats(output, stats);
}

double rate(std::uint64_t count, Clock::duration elapsed) {
    const auto seconds = std::chrono::duration<double>(elapsed).count();
    return seconds > 0 ? static_cast<double>(count) / seconds : 0;
}

template <typename Book>
void run_replay(const Options& options, FeedStats& stats, std::ostream& output) {
    Book book;
    std::vector<Snapshot> checkpoints;
    std::size_t peak_orders = 0;
    const bool validate = options.validate || options.checkpoint != 0;
    const auto start = Clock::now();
    scan(options, stats, [&](const Record& record, const Mutation& mutation, std::uint64_t index) {
        apply_update(book, mutation, record.position, record.header.type);
        if (validate) {
            peak_orders = std::max(peak_orders, book.order_count());
            if (options.checkpoint != 0 && (index + 1) % options.checkpoint == 0) {
                book.validate();
                checkpoints.push_back(snapshot(book, index + 1, std::numeric_limits<std::size_t>::max()));
            }
        }
        return true;
    });
    const auto elapsed = Clock::now() - start;
    const auto rss = peak_rss_bytes();
    if (validate) {
        book.validate();
    }
    const auto final = snapshot(book, stats.mutations,
                                validate ? std::numeric_limits<std::size_t>::max() : 5);

    write_envelope(output, options, stats);
    output << ",\"validation\":" << (validate ? "true" : "false");
    if (validate) {
        output << ",\"seconds\":null,\"frames_per_sec\":null,\"mutations_per_sec\":null"
               << ",\"peak_live_orders\":" << peak_orders << ",\"checkpoints\":[";
        for (std::size_t index = 0; index < checkpoints.size(); ++index) {
            if (index != 0) {
                output << ',';
            }
            write_snapshot(output, checkpoints[index]);
        }
        output << ']';
    } else {
        output << ",\"seconds\":" << std::chrono::duration<double>(elapsed).count()
               << ",\"frames_per_sec\":" << rate(stats.frames, elapsed)
               << ",\"mutations_per_sec\":" << rate(stats.mutations, elapsed);
    }
    output << ",\"peak_rss_bytes\":";
    if (rss) {
        output << *rss;
    } else {
        output << "null";
    }
    output << ",\"snapshot\":";
    write_snapshot(output, final);
    output << "}\n";
}

double nanoseconds(Clock::duration duration) {
    return std::chrono::duration<double, std::nano>(duration).count();
}

template <typename Value>
Value percentile(const std::vector<Value>& sorted, std::size_t percent) {
    const auto rank = (sorted.size() / 100) * percent + ((sorted.size() % 100) * percent + 99) / 100;
    return sorted[rank - 1];
}

struct FeedCheckpoint {
    std::uint64_t frame;
    std::vector<Snapshot> books;
};

void write_books(std::ostream& output, const Options& options, const std::vector<Snapshot>& snapshots) {
    output << '{';
    for (std::size_t i = 0; i < snapshots.size(); ++i) {
        if (i != 0) {
            output << ',';
        }
        write_string(output, options.symbols[i]);
        output << ':';
        write_snapshot(output, snapshots[i]);
    }
    output << '}';
}

void run_multi(const Options& options, FeedStats& stats, std::ostream& output) {
    const bool validate = options.validate || options.checkpoint != 0;
    std::vector<SymbolBook> books(options.symbols.size());
    std::vector<WorkerStats> workers(std::max<std::size_t>(1, options.workers));
    std::unique_ptr<Dispatcher> dispatcher;
#ifdef ITCH_WORKERS
    if (options.workers != 0) {
        dispatcher = make_workers(books, workers, options.capacity, options.profile);
    }
#endif
    std::unordered_map<std::string, std::size_t> selected;
    for (std::size_t i = 0; i < books.size(); ++i) {
        selected.emplace(options.symbols[i], i);
    }
    const auto unselected = books.size();
    const auto unknown = unselected + 1;
    std::vector<std::size_t> routes(std::numeric_limits<Locate>::max() + 1, unknown);
    std::vector<Locate> locates(books.size());
    std::vector<std::uint64_t> submitted(books.size());
    std::vector<FeedCheckpoint> checkpoints;

    const auto collect_books = [&] {
        std::vector<Snapshot> snapshots;
        for (std::size_t i = 0; i < books.size(); ++i) {
            const auto& state = books[i];
            if (state.applied != submitted[i]) {
                throw std::logic_error("mutation count mismatch for " + options.symbols[i] +
                                       " after frame " + std::to_string(stats.frames));
            }
            if (validate) {
                state.book.validate();
            }
            snapshots.push_back(snapshot(state.book, state.applied,
                                         validate ? std::numeric_limits<std::size_t>::max() : 5));
        }
        return snapshots;
    };

    const auto cpu_start = process_cpu_seconds();
    const auto start = Clock::now();
    read_feed(options, stats, [&](const Record& record) {
        const auto locate = record.header.locate;
        const auto type = static_cast<unsigned char>(record.header.type);
        if (const auto* mutation = std::get_if<Mutation>(&record.event)) {
            const auto before_route = options.profile ? Clock::now() : Clock::time_point{};
            const auto index = routes[locate];
            if (index == unknown) {
                throw DecodeError(record.position, "mutation before stock directory for locate " +
                                                   std::to_string(locate));
            }
            if (index == unselected) {
                ++stats.irrelevant;
                ++stats.irrelevant_mix[type];
            } else {
                const RoutedUpdate update{record.position, index, *mutation, before_route};
                if (dispatcher) {
                    dispatcher->submit(update);
                } else {
                    apply_routed(books[index], workers.front(), update, options.profile);
                }
                ++submitted[index];
                ++stats.mutations;
                ++stats.mutation_mix[type];
            }
        } else if (const auto* directory = std::get_if<StockDirectory>(&record.event)) {
            ++stats.directories;
            const auto found = selected.find(directory->symbol);
            const auto index = found == selected.end() ? unselected : found->second;
            if (locate == 0 || (routes[locate] != unknown && routes[locate] != index)) {
                throw DecodeError(record.position, "invalid or reassigned stock locate");
            }
            if (index != unselected) {
                if (locates[index] != 0 && locates[index] != locate) {
                    throw DecodeError(record.position, "stock locate changed for " + directory->symbol);
                }
                locates[index] = locate;
            }
            routes[locate] = index;
        } else if (const auto* system = std::get_if<SystemEvent>(&record.event)) {
            ++stats.system_events[static_cast<unsigned char>(system->code)];
        } else {
            ++stats.skipped;
            ++stats.skipped_mix[type];
        }
        if (options.checkpoint != 0 && stats.frames % options.checkpoint == 0) {
            if (dispatcher) {
                dispatcher->drain();
            }
            checkpoints.push_back({stats.frames, collect_books()});
        }
        return true;
    });
    if (dispatcher) {
        dispatcher->drain();
    }
    const auto elapsed = Clock::now() - start;
    const auto cpu_end = process_cpu_seconds();
    const auto rss = peak_rss_bytes();
    for (std::size_t i = 0; i < books.size(); ++i) {
        if (locates[i] == 0) {
            throw std::runtime_error("no stock directory entry for " + options.symbols[i] +
                                     " through frame " + std::to_string(stats.frames));
        }
    }
    const auto final = collect_books();
    std::vector<std::uint64_t> samples;
    std::uint64_t applied = 0;
    for (const auto& worker : workers) {
        applied += worker.applied;
        samples.insert(samples.end(), worker.latency_ns.begin(), worker.latency_ns.end());
    }
    if (applied != stats.mutations || (options.profile && samples.size() != stats.mutations)) {
        throw std::logic_error("worker accounting differs from submitted mutations");
    }
    std::ranges::sort(samples);
    output << "{\"mode\":\"replay\",\"workers\":" << options.workers << ",\"capacity\":" << options.capacity
           << ",\"profile\":" << (options.profile ? "true" : "false");
    write_feed_stats(output, stats);
    if (validate) {
        output << ",\"seconds\":null,\"frames_per_sec\":null,\"mutations_per_sec\":null";
    } else {
        output << ",\"seconds\":" << std::chrono::duration<double>(elapsed).count()
               << ",\"frames_per_sec\":" << rate(stats.frames, elapsed)
               << ",\"mutations_per_sec\":" << rate(stats.mutations, elapsed);
    }
    output << ",\"cpu_seconds\":";
    if (!validate && cpu_start && cpu_end) {
        output << *cpu_end - *cpu_start;
    } else {
        output << "null";
    }
    output << ",\"peak_rss_bytes\":" << (rss ? std::to_string(*rss) : "null")
           << ",\"decode_ns\":" << stats.decode_ns << ",\"samples\":" << samples.size();
    for (const auto rank : {50u, 95u, 99u}) {
        output << ",\"p" << rank << "_ns\":"
               << (samples.empty() ? "null" : std::to_string(percentile(samples, rank)));
    }
    output << ",\"worker_stats\":[";
    for (std::size_t i = 0; i < workers.size(); ++i) {
        if (i != 0) {
            output << ',';
        }
        const auto& worker = workers[i];
        output << "{\"applied\":" << worker.applied << ",\"high_water\":" << worker.high_water
               << ",\"wait_ns\":" << worker.wait_ns << ",\"apply_ns\":" << worker.apply_ns << '}';
    }
    output << "],\"checkpoints\":[";
    for (std::size_t i = 0; i < checkpoints.size(); ++i) {
        if (i != 0) {
            output << ',';
        }
        output << "{\"frame\":" << checkpoints[i].frame << ",\"books\":";
        write_books(output, options, checkpoints[i].books);
        output << '}';
    }
    output << "],\"books\":";
    write_books(output, options, final);
    output << "}\n";
}

template <typename Book>
void run_bench(const Options& options, FeedStats& stats, std::ostream& output) {
    Book latency_book;
    Book throughput_book;
    std::vector<Update> trace;
    Counts mix{};
    std::uint64_t first_timestamp = 0;
    std::uint64_t last_timestamp = 0;
    scan(options, stats, [&](const Record& record, const Mutation& mutation, std::uint64_t index) {
        if (index < options.begin) {
            apply_update(latency_book, mutation, record.position, record.header.type);
            apply_update(throughput_book, mutation, record.position, record.header.type);
            return true;
        }
        if (trace.empty()) {
            first_timestamp = record.header.timestamp_ns;
        }
        last_timestamp = record.header.timestamp_ns;
        trace.push_back({mutation, record.position, record.header.type});
        ++mix[static_cast<unsigned char>(record.header.type)];
        return trace.size() < options.count;
    });
    if (trace.size() != options.count) {
        throw std::runtime_error("replay ended before the requested mutation window was available");
    }

    std::vector<double> samples(trace.size());
    std::vector<double> timer_samples(10'000);
    for (auto& sample : timer_samples) {
        const auto start = Clock::now();
        sample = nanoseconds(Clock::now() - start);
    }
    std::ranges::sort(timer_samples);

    const auto throughput_start = Clock::now();
    for (const auto& update : trace) {
        apply_update(throughput_book, update.mutation, update.position, update.type);
    }
    const auto throughput_elapsed = Clock::now() - throughput_start;

    std::size_t peak_orders = latency_book.order_count();
    for (std::size_t index = 0; index < trace.size(); ++index) {
        const auto& update = trace[index];
        const auto start = Clock::now();
        apply_update(latency_book, update.mutation, update.position, update.type);
        const auto elapsed = Clock::now() - start;
        samples[index] = nanoseconds(elapsed);
        peak_orders = std::max(peak_orders, latency_book.order_count());
    }
    std::ranges::sort(samples);
    const auto orders = latency_book.orders();
    if (orders != throughput_book.orders()) {
        throw std::logic_error("latency and throughput passes ended with different orders");
    }

    write_envelope(output, options, stats);
    output << ",\"begin\":" << options.begin << ",\"samples\":" << trace.size()
           << ",\"first_frame\":" << trace.front().position.ordinal
           << ",\"last_frame\":" << trace.back().position.ordinal
           << ",\"first_timestamp_ns\":" << first_timestamp
           << ",\"last_timestamp_ns\":" << last_timestamp << ",\"mutation_mix\":";
    write_counts(output, mix);
    output << ",\"peak_live_orders\":" << peak_orders
           << ",\"p50_ns\":" << percentile(samples, 50) << ",\"p95_ns\":" << percentile(samples, 95)
           << ",\"p99_ns\":" << percentile(samples, 99)
           << ",\"timer_overhead_p50_ns\":" << percentile(timer_samples, 50)
           << ",\"timer_overhead_p95_ns\":" << percentile(timer_samples, 95)
           << ",\"timer_overhead_p99_ns\":" << percentile(timer_samples, 99)
           << ",\"updates_per_sec\":" << rate(options.count, throughput_elapsed)
           << ",\"snapshot\":";
    write_snapshot(output, snapshot(latency_book, stats.mutations, 5));
    output << "}\n";
}

}  // namespace

int main(int argc, char* argv[]) {
    if (argc == 2 && std::string_view(argv[1]) == "--help") {
        std::cout << usage;
        return EXIT_SUCCESS;
    }

    Options options;
    FeedStats stats;
    std::cout << std::setprecision(12);
    try {
        options = parse_options(argc, argv);
        if (!options.symbols.empty()) {
            run_multi(options, stats, std::cout);
        } else if (options.mode == "replay") {
            run_replay<ReferenceBook>(options, stats, std::cout);
        } else {
            run_bench<ReferenceBook>(options, stats, std::cout);
        }
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        ++stats.errors;
        write_envelope(std::cout, options, stats);
        std::cout << ",\"error\":";
        write_string(std::cout, error.what());
        std::cout << "}\n";
        return EXIT_FAILURE;
    }
}

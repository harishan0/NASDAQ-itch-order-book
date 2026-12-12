"""Generate a temporary reference-book source that measures price-level finds."""

import argparse
from pathlib import Path
import re


INSTRUMENTATION = r'''
struct SearchProfile {
    using Clock = std::chrono::steady_clock;
    Clock::duration elapsed{};
    std::uint64_t calls{};

    ~SearchProfile() {
        Clock::duration empty{};
        for (std::uint64_t i = 0; i < calls; ++i) {
            const auto start = Clock::now();
            std::atomic_signal_fence(std::memory_order_seq_cst);
            empty += Clock::now() - start;
        }
        std::clog << "{\"level_finds\":" << calls
                  << ",\"find_ns\":" << std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count()
                  << ",\"empty_timer_ns\":" << std::chrono::duration_cast<std::chrono::nanoseconds>(empty).count()
                  << "}\n";
    }
};

SearchProfile search_profile;

template <typename Levels>
auto measured_find(Levels& levels, Price price) {
    const auto start = SearchProfile::Clock::now();
    const auto result = levels.find(price);
    std::atomic_signal_fence(std::memory_order_seq_cst);
    search_profile.elapsed += SearchProfile::Clock::now() - start;
    ++search_profile.calls;
    return result;
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    source = args.source.read_text(encoding="utf-8")
    source, count = re.subn(r"\bside\.find\((state\.price|old\.price)\)",
                            r"measured_find(side, \1)", source)
    if count != 3:
        parser.error(f"expected three resting-order find sites in the baseline, matched {count}")
    source = source.replace("#include <algorithm>", "#include <algorithm>\n#include <atomic>\n"
                            "#include <chrono>\n#include <iostream>", 1)
    source = source.replace("namespace {\n", "namespace {\n" + INSTRUMENTATION, 1)
    args.output.write_text(source, encoding="utf-8")


if __name__ == "__main__":
    main()

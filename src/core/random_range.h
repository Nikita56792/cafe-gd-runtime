#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdlib>

// GDScript integer ranges are inclusive. Widen BEFORE adding one/multiplying:
// RAND_MAX + 1 in signed int overflows on both Espresso and the host.
inline int gd_randi_range(int from, int to) {
    if (from > to) std::swap(from, to);
    const std::uint64_t width = std::uint64_t(std::int64_t(to) - from) + 1;
    const std::uint64_t base = std::uint64_t(RAND_MAX) + 1;
    // Two digits support the full signed-int range even on small-RAND_MAX libc.
    const std::uint64_t space = base * base;
    const std::uint64_t limit = space - space % width;
    std::uint64_t sample;
    do { sample = std::uint64_t(std::rand()) * base + std::rand(); }
    while (sample >= limit);
    return static_cast<int>(std::int64_t(from) + std::int64_t(sample % width));
}

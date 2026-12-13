// SPDX-License-Identifier: GPL-2.0-or-later

#include <bitset>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <random>
#include <string_view>
#include <vector>

#include "video_core/amdgpu/dirty_register_blocks.h"

using u32 = std::uint32_t;
constexpr u32 RegisterCount = 0xD000, BlockWords = 32;
using Dirty = AmdGpu::DirtyRegisterBlocks<RegisterCount, BlockWords>;
using Bits = std::bitset<Dirty::NumBlocks>;

static void Compare(const Dirty& dirty, const Bits& expected) {
    std::vector<u32> actual, reference;
    dirty.ForEach([&](u32 block) { actual.push_back(block); });
    for (u32 block = 0; block < Dirty::NumBlocks; ++block) {
        if (expected.test(block)) {
            reference.push_back(block);
        }
    }
    if (actual != reference) {
        std::fputs("dirty block mismatch\n", stderr);
        std::exit(1);
    }
}

int main(int argc, char** argv) {
    Dirty dirty;
    Bits expected;
    const auto mark = [&](u32 word, u32 count) {
        dirty.Mark(word, count);
        // Independent wide-integer range clamp.
        const auto end = std::min<std::uint64_t>(std::uint64_t{word} + count, RegisterCount);
        for (std::uint64_t i = word; i < end; ++i) {
            expected.set(i / BlockWords);
        }
    };
    Compare(dirty, expected);
    mark(31, 2);
    mark(64 * BlockWords - 1, 3);
    mark(64 * BlockWords, 1);
    mark(RegisterCount - 1, std::numeric_limits<u32>::max());
    mark(RegisterCount, 123);
    mark(0, 0);
    Compare(dirty, expected);
    mark(0, std::numeric_limits<u32>::max());
    Compare(dirty, expected);
    std::mt19937 rng(0x730);
    for (int packet = 0; packet < 25000; ++packet) {
        if (packet % 5 == 0) {
            dirty.Clear();
            expected.reset();
            Compare(dirty, expected);
        }
        mark(rng() % (RegisterCount + 64), rng() % 130);
        Compare(dirty, expected);
    }
    std::puts("PASS: empty, overlapping, boundary, full, overflow and 25,000 random marks");

    if (argc != 2 || std::string_view(argv[1]) != "--bench") {
        return 0;
    }
    // Isolate enumeration on synthetic sparse packets. This is not a frame-time benchmark.
    std::vector<Dirty> sparse(4096);
    std::vector<Bits> reference(sparse.size());
    for (std::size_t i = 0; i < sparse.size(); ++i) {
        const u32 count = rng() % 9;
        for (u32 n = 0; n < count; ++n) {
            const u32 block = rng() % Dirty::NumBlocks;
            sparse[i].Mark(block * BlockWords, 1);
            reference[i].set(block);
        }
    }
    const auto bench = [&](auto&& visit) {
        const auto start = std::chrono::steady_clock::now();
        std::uint64_t checksum = 0;
        constexpr int repeats = 150;
        for (int repeat = 0; repeat < repeats; ++repeat) {
            for (std::size_t i = 0; i < sparse.size(); ++i) {
                visit(i, [&](u32 block) { checksum += block + 1; });
            }
        }
        const auto elapsed = std::chrono::duration<double, std::nano>(
            std::chrono::steady_clock::now() - start).count();
        return std::pair{elapsed / (repeats * sparse.size()), checksum};
    };
    const auto old = bench([&](std::size_t i, auto&& add) {
        const auto& bits = reference[i];
        if (bits.any()) {
            for (u32 block = 0; block < Dirty::NumBlocks; ++block) {
                if (bits.test(block)) add(block);
            }
        }
    });
    const auto now = bench([&](std::size_t i, auto&& add) { sparse[i].ForEach(add); });
    if (old.second != now.second) {
        return 1;
    }
    std::printf("Fallback scan %.1f ns/packet; word bitmap %.1f ns/packet; checksum %llu\n",
                old.first, now.first, static_cast<unsigned long long>(now.second));
#ifdef __GLIBCXX__
    const auto gnu = bench([&](std::size_t i, auto&& add) {
        const auto& bits = reference[i];
        for (auto block = bits._Find_first(); block < bits.size(); block = bits._Find_next(block)) {
            add(static_cast<u32>(block));
        }
    });
    if (gnu.second != now.second) {
        return 1;
    }
    std::printf("Old libstdc++ extension %.1f ns/packet\n", gnu.first);
#endif
}

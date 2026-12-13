// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>

namespace AmdGpu {

// Public, portable set-bit iteration. libc++ (including Android) does not
// expose libstdc++'s std::bitset::_Find_first / _Find_next extensions.
template <std::uint32_t RegisterCount, std::uint32_t BlockWords>
class DirtyRegisterBlocks {
    static_assert(RegisterCount > 0 && BlockWords > 0 && RegisterCount % BlockWords == 0);

public:
    static constexpr std::uint32_t NumBlocks = RegisterCount / BlockWords;

    void Mark(std::uint32_t word, std::uint32_t count) {
        if (count == 0 || word >= RegisterCount) {
            return;
        }
        // Clamp before adding so a large count cannot wrap.
        const auto last = word + std::min(count, RegisterCount - word) - 1;
        for (auto block = word / BlockWords; block <= last / BlockWords; ++block) {
            masks[block / 64] |= std::uint64_t{1} << (block % 64);
        }
    }

    void ForEach(auto&& visit) const {
        for (std::uint32_t i = 0; i < masks.size(); ++i) {
            auto bits = masks[i];
            while (bits != 0) {
                visit(i * 64 + static_cast<std::uint32_t>(std::countr_zero(bits)));
                bits &= bits - 1;
            }
        }
    }

    void Clear() {
        masks.fill(0);
    }

private:
    std::array<std::uint64_t, (NumBlocks + 63) / 64> masks{};
};

} // namespace AmdGpu

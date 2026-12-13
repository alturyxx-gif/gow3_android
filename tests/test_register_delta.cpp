// SPDX-License-Identifier: GPL-2.0-or-later

#include <cstdlib>
#include <cstdio>

#include "video_core/amdgpu/regs.h"

static void Require(bool result) {
    if (!result) {
        std::fputs("register delta replay mismatch\n", stderr);
        std::exit(1);
    }
}

int main() {
    AmdGpu::Regs source{}, replay{};
    AmdGpu::RegDirty dirty;
    AmdGpu::RegDelta delta;
    source.SetDefaults();
    replay.SetDefaults();
    const auto change = [&](u32 i, u32 value) {
        source.reg_array[i] = value;
        dirty.Mark(i, 1);
    };
    const auto capture_and_replay = [&] {
        delta.Capture(source, dirty);
        delta.Apply(replay);
        Require(replay.reg_array == source.reg_array);
    };

    change(2048, 19);
    change(2047, 20);
    change(2047, 23);
    change(AmdGpu::Regs::NumRegs - 1, 42);
    capture_and_replay();
    Require(delta.blocks == std::vector<u16>{63, 64, AmdGpu::RegDirty::NumBlocks - 1});

    // ClearState must discard old pending blocks as well as old values in the receiver.
    dirty.Clear();
    change(500, 3);
    source.SetDefaults();
    dirty.Clear();
    dirty.reset = true;
    change(32, 123);
    source.num_indices = 42;
    dirty.MarkField(source, source.num_indices);
    capture_and_replay();
    Require(delta.reset && delta.blocks.size() == 2);

    dirty.Clear();
    capture_and_replay();
    Require(!delta.reset && delta.blocks.empty() && delta.words.empty());
    std::puts("PASS: register delta replay, ordering, duplicate writes and ClearState");
}

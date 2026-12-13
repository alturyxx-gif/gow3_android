// SPDX-FileCopyrightText: Copyright 2026 SpartanPort
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "video_core/renderer_vulkan/vk_spartan_diag.h"

namespace Vulkan::SpartanDiag {

namespace {

struct PairKey {
    VAddr src, dst;
    bool operator==(const PairKey&) const = default;
};
struct PairHash {
    size_t operator()(const PairKey& key) const noexcept {
        return std::hash<u64>{}(key.src * 0x9E3779B97F4A7C15ull ^ key.dst);
    }
};
struct CopyPair {
    u32 width = 0, height = 0;
    u64 copies = 0, src_changed = 0, dst_written_by_others = 0, repeats = 0;
    u64 last_src_writes = ~0ull, last_dst_writes = ~0ull;
};
struct DispatchStats {
    u64 dispatches = 0, ended_pass = 0, barrier = 0, after_same = 0;
};
/// Images each compute shader wrote (all time), to tell whether anything samples them later.
struct WrittenImages {
    std::unordered_map<VAddr, bool> images; ///< address -> sampled after a write
};
struct AliasKey {
    VAddr address;
    u32 src, dst, width, height;
    bool operator==(const AliasKey&) const = default;
};
struct AliasHash {
    size_t operator()(const AliasKey& key) const noexcept {
        return std::hash<u64>{}(key.address ^ (u64(key.src) << 48) ^ (u64(key.dst) << 32) ^
                                (u64(key.width) << 16) ^ key.height);
    }
};

struct State {
    std::mutex mutex;
    std::unordered_map<VAddr, u64> writes;
    std::unordered_map<PairKey, CopyPair, PairHash> pairs;
    std::unordered_map<u64, DispatchStats> dispatches;
    std::unordered_map<u64, WrittenImages> written_by;
    std::unordered_map<VAddr, std::vector<u64>> writers; ///< image -> shaders that wrote it
    std::unordered_map<AliasKey, u64, AliasHash> aliases;
    u64 last_dispatch_hash = 0;
    u64 passes_at_last_dispatch = 0;
    std::atomic<u64> render_passes{0};
    double present_ms = 0;
    u64 present_samples = 0;
    u64 frames = 0;
    std::chrono::steady_clock::time_point window = std::chrono::steady_clock::now();
};

State& Get() {
    static State state;
    return state;
}

} // namespace

bool Enabled() {
    static const bool enabled = std::getenv("SPARTAN_GPU_PROFILE") != nullptr;
    return enabled;
}

void NoteImageWrite(VAddr address) {
    if (!Enabled() || !address) {
        return;
    }
    auto& s = Get();
    std::scoped_lock lock{s.mutex};
    ++s.writes[address];
}

void NoteRenderPassBegin() {
    if (Enabled()) {
        Get().render_passes.fetch_add(1, std::memory_order_relaxed);
    }
}

void NoteDispatch(u64 hash, bool ended_render_pass, bool barrier, VAddr read_image,
                  VAddr written_image, u32 read_width, u32 read_height, u32 written_width,
                  u32 written_height, u32 num_images) {
    if (!Enabled()) {
        return;
    }
    auto& s = Get();
    std::scoped_lock lock{s.mutex};
    auto& d = s.dispatches[hash];
    ++d.dispatches;
    d.ended_pass += ended_render_pass;
    d.barrier += barrier;
    const u64 passes = s.render_passes.load(std::memory_order_relaxed);
    d.after_same += s.last_dispatch_hash == hash && s.passes_at_last_dispatch == passes;
    s.last_dispatch_hash = hash;
    s.passes_at_last_dispatch = passes;

    if (written_image) {
        auto& images = s.written_by[hash].images;
        if (images.size() < 256 && images.try_emplace(written_image, false).second) {
            s.writers[written_image].push_back(hash);
        }
    }
    // Copy-shaped: one image read, one written, the same size.
    if (num_images != 2 || !read_image || !written_image || read_width != written_width ||
        read_height != written_height) {
        return;
    }
    auto& pair = s.pairs[{read_image, written_image}];
    pair.width = written_width;
    pair.height = written_height;
    const u64 src_now = s.writes[read_image];
    const u64 dst_now = s.writes[written_image]; // before this dispatch's own write
    ++pair.copies;
    if (pair.last_src_writes != ~0ull) {
        const bool src_changed = src_now != pair.last_src_writes;
        const bool dst_other = dst_now != pair.last_dst_writes;
        pair.src_changed += src_changed;
        pair.dst_written_by_others += dst_other;
        pair.repeats += !src_changed && !dst_other;
    }
    pair.last_src_writes = src_now;
    pair.last_dst_writes = dst_now + 1; // the caller notes this dispatch's write next
}

void NoteAliasCopy(VAddr address, u32 src_format, u32 dst_format, u32 width, u32 height) {
    if (!Enabled()) {
        return;
    }
    auto& s = Get();
    std::scoped_lock lock{s.mutex};
    ++s.aliases[{address, src_format, dst_format, width, height}];
    ++s.writes[address];
}

void NoteImageSampled(VAddr address) {
    if (!Enabled() || !address) {
        return;
    }
    auto& s = Get();
    std::scoped_lock lock{s.mutex};
    const auto it = s.writers.find(address);
    if (it == s.writers.end()) {
        return;
    }
    for (const u64 hash : it->second) {
        s.written_by[hash].images[address] = true;
    }
}

void NotePresentGpu(double ms) {
    if (!Enabled()) {
        return;
    }
    auto& s = Get();
    std::scoped_lock lock{s.mutex};
    s.present_ms += ms;
    ++s.present_samples;
}

void FrameTick() {
    if (!Enabled()) {
        return;
    }
    auto& s = Get();
    std::scoped_lock lock{s.mutex};
    ++s.frames;
    const auto now = std::chrono::steady_clock::now();
    if (now - s.window < std::chrono::seconds(5) || s.frames == 0) {
        return;
    }
    s.window = now;
    const double frames = double(s.frames);
    const u64 passes = s.render_passes.exchange(0, std::memory_order_relaxed);
    s.passes_at_last_dispatch = 0;
    std::printf("GPU diag: %.0f frames; %.1f render passes begun per frame; present queue (copy to "
                "the display buffer, overlay) %.3f ms GPU per frame over %llu samples\n",
                frames, passes / frames, s.present_samples ? s.present_ms / s.present_samples : 0.0,
                static_cast<unsigned long long>(s.present_samples));

    std::vector<std::pair<PairKey, CopyPair>> pairs(s.pairs.begin(), s.pairs.end());
    std::ranges::sort(pairs, [](const auto& a, const auto& b) {
        return u64(a.second.width) * a.second.height * a.second.copies >
               u64(b.second.width) * b.second.height * b.second.copies;
    });
    for (size_t i = 0; i < pairs.size() && i < 8; ++i) {
        const auto& [key, p] = pairs[i];
        std::printf("  copy check %#llx -> %#llx %ux%u: %.2f copies/frame; of the repeated copies, "
                    "source changed %llu, destination written by others %llu, identical repeats "
                    "%llu\n",
                    static_cast<unsigned long long>(key.src),
                    static_cast<unsigned long long>(key.dst), p.width, p.height, p.copies / frames,
                    static_cast<unsigned long long>(p.src_changed),
                    static_cast<unsigned long long>(p.dst_written_by_others),
                    static_cast<unsigned long long>(p.repeats));
    }
    s.pairs.clear(); // per window: last_*_writes start over, so the first copy is not judged

    std::vector<std::pair<u64, DispatchStats>> dispatches(s.dispatches.begin(),
                                                          s.dispatches.end());
    std::ranges::sort(dispatches, [](const auto& a, const auto& b) {
        return a.second.dispatches > b.second.dispatches;
    });
    for (size_t i = 0; i < dispatches.size() && i < 10; ++i) {
        const auto& [hash, d] = dispatches[i];
        u32 written = 0, sampled = 0;
        if (const auto it = s.written_by.find(hash); it != s.written_by.end()) {
            for (const auto& [address, was_sampled] : it->second.images) {
                ++written;
                sampled += was_sampled;
            }
        }
        std::printf("  dispatch cs %016llx: %.1f/frame, ended a render pass %.1f/frame, barrier "
                    "first %.1f/frame, right after the same shader %.1f/frame; images written %u, "
                    "of them sampled later by the GPU %u\n",
                    static_cast<unsigned long long>(hash), d.dispatches / frames,
                    d.ended_pass / frames, d.barrier / frames, d.after_same / frames, written,
                    sampled);
    }
    s.dispatches.clear();

    std::vector<std::pair<AliasKey, u64>> aliases(s.aliases.begin(), s.aliases.end());
    std::ranges::sort(aliases, [](const auto& a, const auto& b) { return a.second > b.second; });
    for (size_t i = 0; i < aliases.size() && i < 8; ++i) {
        const auto& [key, count] = aliases[i];
        std::printf("  alias copy %#llx %ux%u vk format %u -> %u: %.2f/frame\n",
                    static_cast<unsigned long long>(key.address), key.width, key.height, key.src,
                    key.dst, count / frames);
    }
    s.aliases.clear();
    s.present_ms = 0;
    s.present_samples = 0;
    s.frames = 0;
}

} // namespace Vulkan::SpartanDiag

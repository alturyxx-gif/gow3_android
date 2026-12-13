// SPDX-FileCopyrightText: Copyright 2026 SpartanPort
// SPDX-License-Identifier: GPL-2.0-or-later

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <system_error>

#include "common/path_util.h"
#include "video_core/renderer_vulkan/vk_driver_pipeline_cache.h"
#include "video_core/renderer_vulkan/vk_instance.h"

namespace Vulkan::DriverPipelineCache {

namespace {

std::atomic<u32> g_built{0};
/// Size of the data loaded at start, then of the last save: a merged cache of the same size holds
/// the same pipelines (cache hits count as built too), so it is not written again.
std::atomic<size_t> g_known_size{0};

constexpr size_t MaxBytes = 512ull << 20;
constexpr auto SaveInterval = std::chrono::seconds(20);

// VkPipelineCacheHeaderVersionOne
struct Header {
    u32 header_size;
    u32 header_version;
    u32 vendor_id;
    u32 device_id;
    u8 uuid[VK_UUID_SIZE];
};
static_assert(sizeof(Header) == 16 + VK_UUID_SIZE);

std::filesystem::path FilePath() {
    return Common::FS::GetUserPath(Common::FS::PathType::CacheDir) / "driver_pipeline_cache.bin";
}

bool Matches(const Instance& instance, std::span<const u8> data) {
    if (data.size() < sizeof(Header)) {
        return false;
    }
    Header header;
    std::memcpy(&header, data.data(), sizeof(header));
    const auto uuid = instance.GetPipelineCacheUUID();
    return header.header_size >= sizeof(Header) && header.header_size <= data.size() &&
           header.header_version == VK_PIPELINE_CACHE_HEADER_VERSION_ONE &&
           header.vendor_id == instance.GetVendorID() &&
           header.device_id == instance.GetDeviceID() &&
           std::memcmp(header.uuid, uuid.data(), VK_UUID_SIZE) == 0;
}

} // namespace

bool Enabled() {
    const char* setting = std::getenv("SPARTAN_DRIVER_PIPELINE_CACHE");
    return !setting || *setting != '0';
}

void NoteBuilt() {
    g_built.fetch_add(1, std::memory_order_relaxed);
}

std::vector<u8> Load(const Instance& instance) {
    if (!Enabled()) {
        std::printf("Driver pipeline cache: off (SPARTAN_DRIVER_PIPELINE_CACHE=0)\n");
        return {};
    }
    const auto path = FilePath();
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec || size == 0) {
        std::printf("Driver pipeline cache: none saved yet\n");
        return {};
    }
    if (size > MaxBytes) {
        std::printf("Driver pipeline cache: %llu bytes, too large: ignored\n",
                    static_cast<unsigned long long>(size));
        return {};
    }
    std::vector<u8> data(size);
    std::FILE* f = std::fopen(path.string().c_str(), "rb");
    const bool read = f && std::fread(data.data(), 1, data.size(), f) == data.size();
    if (f) {
        std::fclose(f);
    }
    if (!read) {
        std::printf("Driver pipeline cache: cannot read %s\n", path.string().c_str());
        return {};
    }
    if (!Matches(instance, data)) {
        std::printf("Driver pipeline cache: saved for another GPU driver: starting over\n");
        return {};
    }
    std::printf("Driver pipeline cache: %.1f MB loaded\n", data.size() / 1048576.0);
    g_known_size.store(data.size(), std::memory_order_relaxed);
    return data;
}

Saver::Saver(const Instance& instance_, std::vector<vk::PipelineCache> caches_)
    : instance{instance_}, caches{std::move(caches_)} {
    saved_count = g_built.load(std::memory_order_relaxed);
    thread = std::jthread([this](std::stop_token stop) { Run(stop); });
}

Saver::~Saver() {
    Stop();
}

void Saver::Stop() {
    if (thread.joinable()) {
        thread.request_stop();
        wake.notify_all();
        thread.join();
    }
}

void Saver::Run(std::stop_token stop) {
    while (!stop.stop_requested()) {
        {
            std::unique_lock lock{wait_mutex};
            wake.wait_for(lock, stop, SaveInterval, [] { return false; });
        }
        // At exit too: the Android app is usually closed by killing the process, so the
        // periodic saves are the ones that count.
        Save();
    }
}

void Saver::Save() {
    std::scoped_lock lock{save_mutex};
    const u32 built = g_built.load(std::memory_order_relaxed);
    if (built == saved_count) {
        return;
    }
    const auto started = std::chrono::steady_clock::now();
    const vk::Device device = instance.GetDevice();
    const auto& dispatch = VULKAN_HPP_DEFAULT_DISPATCHER;
    // The live caches are only read (merge sources and the driver's own locks): the compiler
    // threads keep using them meanwhile.
    VkPipelineCache merged{};
    const VkPipelineCacheCreateInfo create_info{.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    if (dispatch.vkCreatePipelineCache(device, &create_info, nullptr, &merged) != VK_SUCCESS) {
        return;
    }
    std::vector<VkPipelineCache> sources;
    for (const auto cache : caches) {
        sources.push_back(cache);
    }
    std::vector<u8> data;
    size_t size = 0;
    if (dispatch.vkMergePipelineCaches(device, merged, u32(sources.size()), sources.data()) ==
            VK_SUCCESS &&
        dispatch.vkGetPipelineCacheData(device, merged, &size, nullptr) == VK_SUCCESS && size &&
        size <= MaxBytes) {
        data.resize(size);
        if (dispatch.vkGetPipelineCacheData(device, merged, &size, data.data()) != VK_SUCCESS) {
            data.clear();
        }
        data.resize(std::min(size, data.size()));
    }
    dispatch.vkDestroyPipelineCache(device, merged, nullptr);
    if (data.empty() || !Matches(instance, data)) {
        return;
    }
    if (data.size() == g_known_size.load(std::memory_order_relaxed)) {
        saved_count = built; // the warm-up's cache hits: nothing new
        return;
    }
    const auto path = FilePath();
    auto temp = path;
    temp += ".tmp";
    std::FILE* f = std::fopen(temp.string().c_str(), "wb");
    if (!f) {
        return;
    }
    const bool written = std::fwrite(data.data(), 1, data.size(), f) == data.size();
    const bool closed = std::fclose(f) == 0;
    std::error_code ec;
    if (!written || !closed) {
        std::filesystem::remove(temp, ec);
        return;
    }
    std::filesystem::rename(temp, path, ec);
    if (ec) {
        std::filesystem::remove(temp, ec);
        return;
    }
    saved_count = built;
    g_known_size.store(data.size(), std::memory_order_relaxed);
    std::printf("Driver pipeline cache: %.1f MB saved (%u pipelines this run) in %.0f ms\n",
                data.size() / 1048576.0, built,
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() -
                                                          started)
                    .count());
}

} // namespace Vulkan::DriverPipelineCache

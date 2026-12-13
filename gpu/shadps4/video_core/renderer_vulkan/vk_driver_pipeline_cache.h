// SPDX-FileCopyrightText: Copyright 2026 SpartanPort
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <span>
#include <thread>
#include <vector>

#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace Vulkan {

class Instance;

/// spartanport: the driver's compiled pipelines (VkPipelineCache data) kept on disk between runs.
/// The game's shaders were already saved as SPIR-V, but every start handed them to the driver
/// again: 614 pipelines at ~29 ms each on Adreno 830/Turnip, 17.7 CPU-seconds per session and
/// the stutter of any pipeline the warm-up had not reached yet. The driver checks the data
/// itself (vendor, device, pipelineCacheUUID: a new driver build starts over); the header is
/// checked here as well, as some drivers do not survive foreign data.
/// SPARTAN_DRIVER_PIPELINE_CACHE=0 turns it off.
namespace DriverPipelineCache {

/// The saved data when it belongs to this device and driver, else empty.
std::vector<u8> Load(const Instance& instance);

/// Counts a pipeline handed to the driver (the saver writes only after new ones).
void NoteBuilt();

/// Writes the merged contents of `caches` in the background every so often while new pipelines
/// are built, and once more on Stop(). The caches must outlive Stop().
class Saver {
public:
    Saver(const Instance& instance, std::vector<vk::PipelineCache> caches);
    ~Saver();
    /// Final save and end of the thread; safe to call twice.
    void Stop();

private:
    void Save();
    void Run(std::stop_token stop);

    const Instance& instance;
    std::vector<vk::PipelineCache> caches;
    std::mutex save_mutex;
    std::mutex wait_mutex;
    std::condition_variable_any wake;
    u32 saved_count = 0;
    std::jthread thread;
};

bool Enabled();

} // namespace DriverPipelineCache
} // namespace Vulkan

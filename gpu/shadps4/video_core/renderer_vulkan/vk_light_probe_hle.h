// SPDX-FileCopyrightText: Copyright 2026 SpartanPort
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/types.h"

namespace AmdGpu {
struct ComputeProgram;
}
namespace Shader {
struct Info;
}
namespace VideoCore {
class TextureCache;
}

namespace Vulkan {

/// spartanport: the game's ambient-cube light probe, compute shader dc647184f6178b9e, on the CPU.
/// Each dispatch (1x1x6 groups of 8x8: one 8x8 cube map) blends six colors by direction and
/// stores RGBM-packed R8G8B8A8; the game then reads the result back on the CPU, ~14 times a
/// frame. On the GPU every one of them is a tiny dispatch plus a readback, each behind a barrier
/// (~1.1 ms per frame on the Adreno 830). With SpartanSettings::cpu_light_probes the same math
/// runs here and the result goes into guest memory in the layout the readback writes; the GPU
/// image is not updated (experimental: whether any draw samples it is logged with GPU profiling).
inline constexpr u64 LightProbeShaderHash = 0xdc647184f6178b9eull;

/// True when the dispatch was done here (skip the GPU dispatch); false to run it on the GPU
/// (setting off, or a shape this does not know).
bool LightProbeHLE(const Shader::Info& cs, const AmdGpu::ComputeProgram& program,
                   VideoCore::TextureCache& texture_cache);

} // namespace Vulkan

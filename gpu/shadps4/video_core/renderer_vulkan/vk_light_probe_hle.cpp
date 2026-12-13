// SPDX-FileCopyrightText: Copyright 2026 SpartanPort
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#include "core/memory.h"
#include "shader_recompiler/info.h"
#include "spartanport_settings.h"
#include "video_core/amdgpu/regs_shader.h"
#include "video_core/amdgpu/resource.h"
#include "video_core/renderer_vulkan/vk_light_probe_hle.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/texture_cache/texture_cache.h"

namespace Vulkan {

namespace {

std::atomic<u64> g_hle_dispatches{0};

// GCN float ops as the shader runs them: V_MAD_F32 is not fused (a multiply and an add, each
// rounded), so nothing here may be contracted into an FMA.
#pragma clang fp contract(off)

float Mad(float a, float b, float c) {
    const volatile float product = a * b;
    return product + c;
}

u8 ToUnorm8(float value) {
    // Image stores convert with clamping and round-to-nearest-even.
    const float clamped = std::isnan(value) ? 0.0f : std::clamp(value, 0.0f, 1.0f);
    return u8(std::nearbyint(clamped * 255.0f));
}

/// One texel of the probe: the shader's math, step by step (disassembly in the commit message).
std::array<u8, 4> ProbeTexel(u32 x, u32 y, u32 face, const float* c) {
    const float k = std::bit_cast<float>(0x3e924925u); // 2/7: texel 0..7 -> -1..1
    float u = Mad(float(int(x)), k, -1.0f);
    float v = Mad(float(int(y)), k, -1.0f);
    float s = Mad(v, v, 1.0f);
    s = Mad(u, u, s);
    const float r = 1.0f / std::sqrt(s); // V_RSQ_CLAMP_F32 (s >= 1)
    const float X = u * r, Y = v * r, Z = r;
    float a, b, cc;
    switch (face) {
    case 0: a = Z, b = -X, cc = -Y; break;
    case 1: a = -Z, b = -X, cc = Y; break;
    case 2: a = Y, b = Z, cc = X; break;
    case 3: a = Y, b = Z, cc = -X; break;
    case 4: a = Y, b = -X, cc = Z; break;
    default: a = -Y, b = -X, cc = -Z; break;
    }
    const float wz = cc <= 0.0f ? 1.0f : 0.0f;
    const float wy = b <= 0.0f ? 1.0f : 0.0f;
    const float wx = a <= 0.0f ? 1.0f : 0.0f;
    const float rz = Mad(wz, c[15] - c[6], c[6]);
    const float gz = Mad(wz, c[16] - c[7], c[7]);
    const float bz = Mad(wz, c[17] - c[8], c[8]);
    const float ry = Mad(wy, c[12] - c[3], c[3]);
    const float gy = Mad(wy, c[13] - c[4], c[4]);
    const float by = Mad(wy, c[14] - c[5], c[5]);
    const float rx = Mad(wx, c[9] - c[0], c[0]);
    const float gx = Mad(wx, c[10] - c[1], c[1]);
    const float bx = Mad(wx, c[11] - c[2], c[2]);
    const float ax = std::fabs(a), ay = std::fabs(b), az = std::fabs(cc);
    float R = az * rz, G = az * gz, B = az * bz;
    R = Mad(ry, ay, R);
    G = Mad(gy, ay, G);
    B = Mad(by, ay, B);
    R = Mad(rx, ax, R);
    G = Mad(gx, ax, G);
    B = Mad(bx, ax, B);
    // RGBM: M = floor(min(255, max(R, G, B) / 4 * 255 + 1)) / 255, RGB / M.
    float m = std::max(B, std::max(R, G));
    m = 0.25f * m;
    m = Mad(m, 255.0f, 1.0f);
    m = std::min(255.0f, m);
    m = std::floor(m);
    const float alpha = m * std::bit_cast<float>(0x3b808081u);
    const float inv = 1.0f / alpha; // V_RCP_F32
    return {ToUnorm8(R * inv), ToUnorm8(G * inv), ToUnorm8(B * inv), ToUnorm8(alpha)};
}

} // namespace

bool LightProbeHLE(const Shader::Info& cs, const AmdGpu::ComputeProgram& program,
                   VideoCore::TextureCache& texture_cache) {
    if (cs.pgm_hash != LightProbeShaderHash ||
        !SpartanSettings::Get().cpu_light_probes.load(std::memory_order_relaxed)) {
        return false;
    }
    if (program.dim_x != 1 || program.dim_y != 1 || program.dim_z != 6 ||
        program.num_thread_x.full != 8 || program.num_thread_y.full != 8 ||
        program.num_thread_z.full != 1) {
        return false;
    }
    const auto params = AmdGpu::GetParams(program);
    const VAddr constants =
        (u64(params.user_data[1]) << 32 | params.user_data[0]) & ((u64{1} << 48) - 1);
    if (!constants) {
        return false;
    }
    // Dwords 0-17: six RGB colors (+X 0-2, +Y 3-5, +Z 6-8, -X 9-11, -Y 12-14, -Z 15-17);
    // 20-27: the cube map's T#.
    std::array<u32, 28> words{};
    auto* memory = Core::Memory::Instance();
    memory->CopySparseMemory(constants, reinterpret_cast<u8*>(words.data()), sizeof(words));
    AmdGpu::Image image;
    static_assert(sizeof(AmdGpu::Image) == 32);
    std::memcpy(&image, &words[20], sizeof(image));
    if (image.data_format != u64(AmdGpu::DataFormat::Format8_8_8_8) ||
        image.num_format != u64(AmdGpu::NumberFormat::Unorm) || image.width + 1 != 8 ||
        image.height + 1 != 8 || image.NumLayers() != 6 ||
        image.dst_sel_x != u64(AmdGpu::CompSwizzle::Red) ||
        image.dst_sel_y != u64(AmdGpu::CompSwizzle::Green) ||
        image.dst_sel_z != u64(AmdGpu::CompSwizzle::Blue) ||
        image.dst_sel_w != u64(AmdGpu::CompSwizzle::Alpha)) {
        static std::atomic<bool> reported{false};
        if (!reported.exchange(true)) {
            std::printf("CPU light probes: unexpected cube map (dfmt %u nfmt %u %ux%u, %u layers): "
                        "left to the GPU\n",
                        u32(image.data_format), u32(image.num_format), u32(image.width) + 1,
                        u32(image.height) + 1, image.NumLayers());
        }
        return false;
    }
    const VAddr address = u64(image.base_address) << 8;
    const u32 pitch = std::max(8u, image.Pitch());
    const u64 size = u64(pitch) * 8 * 6 * 4;
    float c[18];
    std::memcpy(c, words.data(), sizeof(c));

    // The layout the GPU readback writes (bufferRowLength = pitch, the 6 faces one after another).
    std::vector<u8> texels(size);
    memory->CopySparseMemory(address, texels.data(), size);
    for (u32 face = 0; face < 6; ++face) {
        for (u32 y = 0; y < 8; ++y) {
            for (u32 x = 0; x < 8; ++x) {
                const auto texel = ProbeTexel(x, y, face, c);
                std::memcpy(&texels[((u64(face) * 8 + y) * pitch + x) * 4], texel.data(), 4);
            }
        }
    }
    // An earlier GPU probe's readback still in flight would overwrite this one when it lands.
    texture_cache.CancelReadbacks(address, size);
    memory->TryWriteBacking(reinterpret_cast<void*>(address), texels.data(), size);

    const u64 count = g_hle_dispatches.fetch_add(1, std::memory_order_relaxed) + 1;
    if (count == 1) {
        std::printf("CPU light probes: on (first probe at %#llx, pitch %u)\n",
                    static_cast<unsigned long long>(address), pitch);
    }
    return true;
}

} // namespace Vulkan

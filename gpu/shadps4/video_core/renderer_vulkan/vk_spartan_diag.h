// SPDX-FileCopyrightText: Copyright 2026 SpartanPort
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/types.h"

namespace Vulkan::SpartanDiag {

/// spartanport: GPU-side findings for the S25 Ultra performance work, with SPARTAN_GPU_PROFILE.
/// Every 5 s, in the game log:
/// - Copy check: compute dispatches that read one image and write one image of the same size
///   (the game's 16 MB texture pool copy, ccdebd80f02a77aa). Per source/destination pair: how often
///   the source had been written (by the GPU or by a CPU upload) since the previous copy, and
///   whether anything else wrote the destination in between. A copy whose source did not change and
///   whose destination nobody else wrote repeats the previous one.
/// - Dispatch costs: per compute shader, dispatches per frame, how many ended a render pass (a
///   GMEM store and reload on Adreno), how many needed a barrier first, and how many directly
///   followed a dispatch of the same shader (could be batched).
/// - Alias copies: which images the texture cache copies into another format's image, and how often.
/// - Render passes begun per frame, and present-queue GPU time (the copy to the display buffer).
bool Enabled();

/// A write into the image at `address`: an upload, a render target bind, a dispatch's storage
/// image (the caller notes each after NoteDispatch).
void NoteImageWrite(VAddr address);
void NoteRenderPassBegin();
void NoteDispatch(u64 hash, bool ended_render_pass, bool barrier, VAddr read_image,
                  VAddr written_image, u32 read_width, u32 read_height, u32 written_width,
                  u32 written_height, u32 num_images);
void NoteAliasCopy(VAddr address, u32 src_format, u32 dst_format, u32 width, u32 height);
void NotePresentGpu(double ms);
/// The image at `address` was bound as a texture (sampled) by a draw or dispatch.
void NoteImageSampled(VAddr address);
/// Once per guest frame (GPU command thread): prints every 5 s.
void FrameTick();

} // namespace Vulkan::SpartanDiag

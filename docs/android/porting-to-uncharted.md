# Porting checklist: the S25 Ultra work to the Uncharted Android port

For a new Claude Code session on the owner's fork of `eladharels/uncharted_android` (Uncharted:
The Nathan Drake Collection on Android). Source of the changes: `alturyxx-gif/gow3_android`,
branch `claude/s25-deep-review` (fetch it as a second remote to read the commits:
`git remote add gow3 https://github.com/alturyxx-gif/gow3_android && git fetch gow3 claude/s25-deep-review`).

Background reading in that branch: `docs/android/deep-review.md` (all findings and the reasoning),
`docs/android/handoff.md` (build and adb loop).

## Goal and starting point

- Owner's phone: Galaxy S25 Ultra (SM-S938U, Snapdragon 8 Elite for Galaxy, Adreno 830,
  2 × 4.47 GHz + 6 × 3.53 GHz Oryon cores), Turnip A8XX-Y-v3.2 driver.
- God of War III went from ~80 to ~90-93 FPS at 1080p with this work. The Uncharted README reports
  20-30 FPS at 540p (Uncharted 1, on an S24 Ultra), so the first question is what limits it.
- Build only the S25 Ultra variant (`oryon-1`) unless the owner asks otherwise.

## Differences that stop a plain cherry-pick

The Uncharted port branched from an older line of the same code base:

| GoW3 branch | Uncharted port |
|---|---|
| `SPARTAN_*` environment variables | `GOW3_*` (for example `GOW3_GPU_PROFILE`, `GOW3_FRAME_STATS`, `GOW3_PERF_DIAG`) |
| `gpu/shim/spartanport_settings.*`, `spartanport_overlay.cpp` | `gpu/shim/gow3_settings.*`, `gow3_overlay.cpp` |
| `SpartanSettings`, `SpartanStats` | check the names in the fork before porting |
| build: `SPARTAN_LTO`, `SPARTAN_CPU_TUNE` | `tools/android/build_bionic.sh` hard-codes `-DGOW3_LTO=OFF`, no `-mcpu` |
| Uncharted runs game threads as fibers (`src/runtime_fiber*.c`) | GoW3 has plain threads |

Port each change by reading its diff (`git show <hash>`) and applying it by hand to the matching
code. Build and test after each step, one commit per change.

## Step 1: build flags (biggest win for the least work)

From GoW3 commits `71ea970a` (GPU engine at -O3) and the earlier LTO/CPU-tune work in
`tools/android/build_bionic.sh` (see `git show gow3/claude/s25-deep-review:tools/android/build_bionic.sh`):

- [ ] ThinLTO for the GPU library (GoW3 `SPARTAN_LTO=ON`; the Uncharted script forces it OFF; check
      why first: a GCC miscompile note in the old GoW3 Android line did not apply to the NDK's clang).
- [ ] `-mcpu=oryon-1` for every native library (GPU library, runtime, FEX's `TUNE_CPU`).
- [ ] GPU library at `-O3` (`CMAKE_{C,CXX}_FLAGS_RELWITHDEBINFO="-O3 -g -DNDEBUG"`).
- Check: the build log's flags; the game starts; FPS against the unmodified build.

## Step 2: measure before game-specific work

- [ ] Port the thread profiler: `src/runtime_threadprof.c` (GoW3 commits `5ed5bd78`, `8f36b559`,
      `38c82b1e`) and its hook in the runtime start; it logs each thread's CPU use and cores every
      5 s when the GPU profile is on. Thread names differ in Uncharted: read them from the log.
- [ ] Make the GPU profile switch also set the frame stats and wait diagnostics (GoW3 `554d1c78`,
      in `tools/android/device/run-bionic.sh`: `GOW3_GPU_PROFILE=1 GOW3_FRAME_STATS=1 GOW3_PERF_DIAG=1`).
- [ ] Port the GPU diagnostics (`0db02022`: `vk_spartan_diag.*`, display pass labels, present-queue
      timer) and the compute shader dump (`11bdcb1d`, `3fc5fd78`), plus the host GCN decoder used
      to read dumps (built from `shader_recompiler/frontend/decode.cpp`, `format.cpp`,
      `instruction.cpp` with stub `common/assert.h` and `common/logging/log.h`).
- [ ] One profiling run of Uncharted 1 at 540p/30 and at 540p/60 in the same spot.
- Decide from it: CPU-bound (which threads: game fibers, FEX JIT, GPU command thread, draw
  preparation, recorder) or GPU-bound (which passes).

## Step 3: general engine fixes (each applies to the same code in the fork)

Verified present in the fork (October 24 snapshot) unless marked otherwise:

- [ ] Driver pipeline cache saved between launches (`95fa4761`, `02fc7c79`): the fork still creates
      an empty `VkPipelineCache` (`vk_pipeline_cache.cpp`). Load time and first-play stutter.
- [ ] Per-draw dirty register scan (`e4133cec`, `1c622bb1`): the fork has the same libc++ fallback
      that scans all 1,664 blocks per draw (`vk_rasterizer.cpp`, `_Find_first` / `blocks.test`).
      CPU time on the draw preparation thread.
- [ ] RCAS at native size without the 1:1 EASU pass (`93c7a6b4`, `host_passes/fsr_pass.cpp`).
- [ ] Present without the full-screen clear when the frame covers the surface (`eaa6e93e`,
      `vk_presenter.cpp`).
- [ ] FEX thread creation hook (`4ea9725c`, `cpu/guest_cpu_fex.cpp`): required before turning on
      FEX's code disk cache, which otherwise aborts at start.
- [ ] Fast cores for the render chain, with the fixed affinity compare (`5ed5bd78`, `8f36b559`,
      `38c82b1e`); check which Uncharted threads form the chain first.
- [ ] Screen refresh follows the frame rate cap (`d7e9b05c`, `GameActivity.pickRefreshRate`):
      the fork's launcher may differ; check how it picks the display mode.
- [ ] PS4 MXCSR (flush-to-zero, denormals-are-zero) for game threads (`d7e9b05c`): the fork
      saves and restores MXCSR per fiber context (`guest_cpu_fex.cpp`), so set 0x9FC0 where a
      thread or fiber context is first created, and set FPCR.FZ on the host thread. Keep it a switch.
- [ ] Deferred readbacks on by default (GoW3 `deferred_readback=1`, `stale_readback=1`): halved
      GoW3's frame rate when off on Adreno 830. Check the fork's default.

## Step 3b: later GoW3 work (v21-v34, from the session on the owner's computer)

General engine changes (read each commit message: they carry the measurements and the reasons):

- [ ] `3cd3cf15`, `fad4e1fc`, `f9e7c5d9`: draw-pipe drains and host-copy waits sleep instead of
      `sched_yield` (simpleperf: 55% of the GPU command thread was yielding); `M_DECAY_TIME` so
      Scudo stops returning and re-faulting freed pages (~11% of that thread); lock-free guest
      memory reads in a cached region.
- [ ] `c96372b0`: recycle draw-preparation submissions and their 64 KiB chunks (~14% of the GPU
      command thread in madvise).
- [ ] `8bcfabb2`: the GPU command thread backs off when its queues only poll waits (86% of a core
      spinning at a 60 FPS cap at 540p). Matters most at capped frame rates: heat.
- [ ] `62206f00`: draw workers skip draws the GPU thread already passed; fetch shader parse
      without a heap allocation.
- [ ] `09a2fc7e`, `df675aac`, `bb6f4808`: direct present (post-process straight into a free display
      buffer; a plain copy when the pass is an identity).
- [ ] `25e349bf`: without an upscaler, the display buffers take the scene's size and SurfaceControl
      scales them (a 1080p buffer for a 540p scene shaded 4x the pixels). Likely large for
      Uncharted at 540p.
- [ ] `17a16674`, `b7e99563`, `de06a29b`: framebuffer compression (UBWC) through view format lists,
      and LRZ loss per render pass in the GPU profile. **Off by default since v34**: 10 s GPU hangs
      seen only with it on. Port it as a switch and treat it as unproven.
- [ ] `20ec1cee`: force_degamma through sRGB image views instead of pow() in shaders; off by
      default with v34 (darker main menu models). Same caution.
- [ ] `de06a29b`: shader cache writer lost-update fix (the IO thread spun at 100% after a cache
      version bump: 7 FPS). Port this one in any case if the fork has `Storage::ProcessIO`.
- [ ] `9bc80763`: PGO training with the Android (Clang) build.

GoW3-specific, for reference only: `896d0273` (alias collapse for one GoW3 image), `4d6baa20`
(CPU light probes on by default).

## Step 4: Adreno-specific general work (not done in GoW3 yet)

- [ ] Image compression (UBWC): see Step 3b (done in GoW3 as a switch, with open hangs).
- [ ] Render pass load/store ops (`vk_scheduler.cpp` `BeginRendering`): always `eLoad`/`eStore`
      unless clearing. On a tiler each pass then loads and stores its attachments in full.
      Track which attachments a pass fully overwrites and which are never read after.
- [ ] Barriers: Turnip turns many barriers into a wait-for-idle; batch them where consecutive work
      is independent.

## Step 5: game-specific work (after Step 2 says where the time goes)

GoW3 examples of what this looked like: effect-disabling patches (`patches/*.xml`), the CPU path
for a small compute shader (`58170f4f`, `vk_light_probe_hle.cpp`: decode the shader from the dump,
port its math exactly, keep it behind a live switch), and removing a redundant display pass.

## Pitfalls met in the GoW3 work

- Marker helpers (`ScopeMarkerBegin/End`, `ScopedMarkerInsert`) start with `DrainDrawPipe()`:
  skipping them when markers are off froze the game in gameplay (reverted in `74394f19`).
- On Bionic, `sched_getaffinity` leaves the tail of `cpu_set_t` uninitialized: zero it and
  compare core by core.
- userfaultfd write-protection is refused by the S25 Ultra's kernel (EINVAL at `UFFDIO_API`).
- A transient glitch after an update (squares on the floor) went away on restart; rule that out
  before reverting a change.
- After each build, reset the FSR submodule: `git -C gpu/third_party/fsr-vulkan checkout -- .`;
  never commit the submodule pointer.
- Sign every build with the same key, or Android refuses the update (an uninstall deletes saves).
- Two "Sharpening" settings existed in GoW3 (the upscaler's, which does nothing with the upscaler
  off, and the display's RCAS): check what the fork's settings actually control.

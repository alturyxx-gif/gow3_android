# Porting checklist: the S25 Ultra work to Uncharted on Android

Target: the owner's fork of **`revvv991/uncharted-android`** (Uncharted: The Nathan Drake Collection
on Android, version 0.3.8 at the time of writing; all three games playable). It is a fork of
SuperMedo's `uncharted_pc` 0.3.15 with its own Android work marked `g2-arm64:` in the code, and
the Android build under `android/` (`android/scripts/build_all.sh`, step scripts in
`android/scripts/port-arm64/`).

Source of the changes: `alturyxx-gif/gow3_android`, branch `claude/s25-deep-review`:

```bash
git remote add gow3 https://github.com/alturyxx-gif/gow3_android
git fetch gow3 claude/s25-deep-review
git show gow3/claude/s25-deep-review:docs/android/deep-review.md    # findings and reasoning
```

`eladharels/uncharted_android` is another, older Uncharted port of the GoW3 lineage; it is not the
target (Uncharted 1 at 20-30 FPS at 540p on an S24 Ultra against revvv991's 30-43 at 720p on a
Retroid Pocket G2).

## Goal and starting point

- Owner's phone: Galaxy S25 Ultra (SM-S938U, Snapdragon 8 Elite for Galaxy, Adreno 830,
  2 × 4.47 GHz + 6 × 3.53 GHz Oryon cores, 4 KB pages), Android 17.
- God of War III went from ~80 to ~90-93 FPS at 1080p with this work. The owner wants Uncharted
  close to that.
- revvv991 was tested on a Retroid Pocket G2 (Adreno 735) and a Nothing Phone 3 (Adreno 825), both
  much slower than the S25 Ultra: **measure the unmodified 0.3.8 release on the phone first**
  (Uncharted 1, 2 and 3, a few fixed places, 720p, frame limit off and at 60).
- Build only an S25 Ultra variant unless the owner asks otherwise. revvv991 bundles its own Turnip
  (Mesa with KGSL patches, libadrenotools): keep its driver unless the profile points at it.

## Code lineage: port by hand

revvv991 is not the GoW3 code base, so commits do not cherry-pick. Names differ: environment
variables are `BB_*` (`BB_GPU_PROFILE`, `BB_FRAME_STATS`, `BB_AFFINITY*`…), the GPU library build
option is `BB_LTO`, comments say `bbport:` / `g2-arm64:`. Many files keep the same paths
(`gpu/shadps4/video_core/...`). The runtime is in `src/` (FEX glue: `src/guest_cpu_fex.cpp`), game
threads include fibers (`src/runtime_fiber.c`). Read each GoW3 commit (`git show <hash>`), then
change the matching code in the fork, one commit per change, building and testing each.

## Already in revvv991 (skip, or compare)

Checked in 0.3.8 (`aa151a5`):

- Per-draw dirty register scan with `countr_zero` (`regs.h ForEachBlock`): GoW3 `e4133cec` not needed.
- PS4 MXCSR 0x9FC0 for game threads (`src/guest_cpu_fex.cpp`). GoW3 `d7e9b05c` also sets FPCR.FZ
  on the host thread (FEX takes DAZ from the state on entry but FTZ only on LDMXCSR): check whether
  revvv991 does; if not, that part may still apply.
- Driver pipeline cache saved between runs (`vk_pipeline_cache.cpp`, header check): GoW3 `95fa4761`.
- FEX code cache on disk (~130 MB, FEX patch `fex-0004-...`).
- Thread affinity and priorities (`BB_AFFINITY`, `BB_AFFINITY_MAP`, `BB_THREAD_PRIO`): GoW3's
  fast-cores switch is redundant there; use theirs with the S25 Ultra's core layout (cpu6-7 fast).
- Many profiling counters (`BB_GPU_PROFILE`, `BB_FRAME_STATS`, `BB_SUBMIT_STATS`,
  `BB_SYNC_STATS`, `BB_IDLE_STATS`, `BB_SKIN_BATCH_STATS`…) and its own measuring scripts
  (`android/scripts/g2/`: `fps_sample.sh`, `frame_trace.py`, `gprof_split.py`, `cpu_place.sh`).

## Step 1: build flags (cheapest likely win)

- [ ] FEX tuned for the S25 Ultra: `android/scripts/port-arm64/build_fex_android.sh` defaults
      `TUNE_CPU=cortex-a78`; build with `TUNE_CPU=oryon-1` (no SVE on Qualcomm, as the script notes).
- [ ] GPU library: `-mcpu=oryon-1` in its C/C++ flags (`build_gpu_android.sh`), and the runtime and
      other native code the same.
- [ ] ThinLTO for the GPU library: `-DBB_LTO=OFF` is forced in `build_gpu_android.sh`; try ON
      (check the `bbport` reason for OFF first).
- [ ] `-O3` for the GPU library (it builds RelWithDebInfo, -O2): GoW3 `71ea970a`.
- Check: flags in the build logs; same places, same settings, FPS against the release build.

## Step 2: measure where the time goes

- [ ] One run per game with `BB_GPU_PROFILE` and the frame/sync stats on (see which variables the
      fork's launcher sets), at 720p, limit off.
- [ ] Per-thread CPU and core placement: revvv991's `cpu_place.sh` or GoW3's thread profiler
      (`src/runtime_threadprof.c`, GoW3 `5ed5bd78`, `8f36b559`, `38c82b1e`).
- [ ] simpleperf on the S25 Ultra (the GoW3 session used it: debuggable build, see GoW3
      `4d6baa20` `GOW3_DEBUGGABLE=1`).
- Decide: CPU-bound (game job threads / fibers, FEX, GPU command processing, draw preparation) or
  GPU-bound (which passes); Uncharted 3 is known to draw 2,300-2,700 draws a frame.

## Step 3: GoW3 changes that look missing in revvv991

General engine changes; each was measured on the S25 Ultra in GoW3:

- [ ] Sleeping waits instead of `std::this_thread::yield` (GoW3 `3cd3cf15`, `f9e7c5d9`): revvv991
      still yields in `vk_draw_pipe.h` (drain) and `vk_scheduler.cpp`. In GoW3, 55% of the GPU
      command thread's samples were `sched_yield` in the draw-pipe drain.
- [ ] Scudo `M_DECAY_TIME` (GoW3 `fad4e1fc`): not set in revvv991. In GoW3, ~11% of the GPU
      command thread was madvise from freed pages faulted back.
- [ ] Recycle draw-preparation submissions (GoW3 `c96372b0`), the GPU command thread backing off
      when its queues only poll waits (`8bcfabb2`: 86% of a core at a 60 FPS cap), draw workers
      skipping draws the GPU thread passed (`62206f00`): check whether revvv991's staged pipeline
      has the same patterns before porting.
- [ ] Present: skip the full-screen clear when the frame covers the display buffer (GoW3
      `eaa6e93e`; revvv991 clears every frame in `vk_presenter.cpp`), direct present (`09a2fc7e`,
      `df675aac`, `bb6f4808`), display buffers at the scene's size without an upscaler (`25e349bf`).
- [ ] RCAS at native size without the 1:1 EASU pass (GoW3 `93c7a6b4`; same code in
      `host_passes/fsr_pass.cpp`): matters only if RCAS is on.
- [ ] Shader cache writer counter (GoW3 `de06a29b`): revvv991's `cache_storage.cpp ProcessIO`
      has the same `num_requests` pattern; check it for the lost update that left GoW3's IO thread
      spinning at 100%.
- [ ] Framebuffer compression: Turnip turns UBWC off for mutable-format images without a
      `VkImageFormatListCreateInfo` (GoW3 `17a16674`, `b7e99563`); revvv991 has no format lists.
      **Off by default in GoW3 since `de06a29b`** (10 s GPU hangs with it on): port as a switch.
- [ ] force_degamma through sRGB views instead of pow() in shaders (GoW3 `20ec1cee`); revvv991
      still uses `ApplyForceDegamma`. Off by default in GoW3 (darker menu models): a switch.
- [ ] Display refresh following the frame cap (GoW3 `d7e9b05c`, `02fc7c79`): revvv991's app does
      not pick a display mode; at a 30 or 60 cap the panel may run at 120 Hz.
- [ ] GPU profile labels for the display passes and present-queue timing (GoW3 `0db02022`), the
      compute shader dump and GCN decoder (`11bdcb1d`, `3fc5fd78`), LRZ loss per render pass
      (`b7e99563`): only what revvv991's own profiling lacks.

## Step 4: Adreno work open in both ports

- [ ] Render pass load/store ops: `vk_scheduler.cpp` loads every attachment unless clearing and
      always stores. On a tiler each of these is a full-screen load or store.
- [ ] Storage usage on every color image (`texture_cache/image.cpp`): costs compression unless the
      format lists above are in.
- [ ] Barriers that become a wait-for-idle on Turnip between small independent jobs.

## Step 5: game-specific work

After Step 2. GoW3 examples: effect patches (`patches/`), a small compute shader done on the CPU
(GoW3 `58170f4f`, `vk_light_probe_hle.cpp`: decode the shader from a dump, port its math exactly,
keep it behind a live switch), a redundant alias copy retired (`896d0273`). revvv991 already has
its own of this kind (batched skinning, small-readback gating).

## Pitfalls met in the GoW3 work

- Marker helpers (`ScopeMarkerBegin/End`, `ScopedMarkerInsert`) start with `DrainDrawPipe()`:
  skipping them when markers are off froze the game in gameplay (reverted in `74394f19`).
- On Bionic, `sched_getaffinity` leaves the tail of `cpu_set_t` uninitialized: zero it and
  compare core by core.
- userfaultfd write-protection is refused by the S25 Ultra's kernel (EINVAL at `UFFDIO_API`).
- A transient glitch after an update (squares on the floor) went away on restart: rule that out
  before reverting a change.
- Sign every build with the same key, or Android refuses the update (an uninstall deletes saves).
- Measure on the phone with the phone cool: FPS falls about 25% within minutes at full load.

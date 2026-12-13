# S25 Ultra deep performance review (v9–v11)

Branch `claude/s25-deep-review`, built on v8 (`claude/eloquent-ptolemy-8w5nhj` at 8f36b559). Each
change is its own commit, so any one can be reverted on its own.

Device: Galaxy S25 Ultra (SM-S938U, Snapdragon 8 Elite for Galaxy, Adreno 830, 2 × 4.47 GHz +
6 × 3.53 GHz Oryon cores), Turnip A8XX-Y-v3.2.

## What the profiles said (v5–v8 runs, 1080p, 120 cap)

| Measure | Value |
|---|---|
| GPU time per frame | 13.8–15.6 ms cool, 21 ms hot |
| Biggest pass | main scene 1920×1080, 3.3–3.8 ms |
| GPU idle between submissions | 2.2–2.5 ms per frame, 2 gaps per frame |
| Tiny compute dispatch `dc647184` | 28–29 per frame, 0.9–1.0 ms in all |
| Full-frame alias copy (Srgb → Unorm, 1080p) | 0.28 ms per frame |
| Busiest threads | main 42–57%, GpuComm 36–51%, draw prep 33–45%, Vulkan recorder 26–34% |
| Pipelines compiled by the driver per session | 614, 28.9 ms each, **17.7 s of CPU** |
| Thermal | FPS falls ~25% within minutes at 1080p/120 |

Ruled out by tests: present thread waiting on the GPU (early hand-off fixed the wait, not the FPS),
frames queued 2 (no change), slow cores (fast cores: +0–5%), a single overloaded thread (none above
60%).

## Changes in v9

### 1. The driver's compiled pipelines are kept on disk (on by default)
`gpu/shadps4/video_core/renderer_vulkan/vk_driver_pipeline_cache.{h,cpp}`

The engine already saved the game's shaders (SPIR-V) and replayed them at start ("Pipeline warm-up:
505 of 506 pipelines in 5.73 s"). But the Vulkan `VkPipelineCache` was created empty every run, so
Turnip compiled every pipeline from scratch: 614 × 28.9 ms = 17.7 CPU-seconds each session, on six
threads during the first seconds of play, plus stutter for every pipeline the warm-up had not
reached yet.

Now the cache starts from the previous run's data and a background thread saves it every 20 s while
new pipelines are being built (the app is usually closed by killing the process, so there is no
reliable "save at exit"). The file is `driver_pipeline_cache.bin` in the engine's cache folder,
next to the saved shaders. Its header (vendor,
device, pipelineCacheUUID) is checked before use, so a different driver build starts over instead
of feeding the driver foreign data.

Expected: from the second start on, the warm-up should take a fraction of its 5.7 s, and the "Pipeline
build time: … ms each" line in the log should fall from ~29 ms to a few ms. The log reports
"Driver pipeline cache: … MB loaded/saved".

Off switch: `SPARTAN_DRIVER_PIPELINE_CACHE=0`.

### 2. No full-screen clear before the present copy (on)
`vk_presenter.cpp`. Every frame the present step cleared the whole output image to black, waited
for that, then copied the frame over it. On a phone the output surface is the output resolution,
1:1 with the frame, so every pixel was written twice. The clear now runs only when the frame leaves
black bars, and a same-size copy uses nearest filtering (an exact copy). Saves a full-screen write
and a barrier per frame: small on its own, but it's bandwidth, which is power.

### 3. GPU engine built at -O3 (on)
`tools/android/build_bionic.sh`. The GPU library was built as CMake RelWithDebInfo, which is -O2;
upstream shadPS4's release builds are -O3. Debug info is kept for crash backtraces. FEX was already
-O3. Expect a few percent less CPU time on the GPU command, draw preparation and recorder threads.

### 4. "Save translated CPU code (experimental)" switch (off)
Settings → Performance. Turns on FEX's own disk cache (`FEX_DISKCACHE=1`): translated blocks of the
game's x86 code are kept in `home/gow3port/.cache/fex-emu/DiskCache` and reused next start. Blocks
are found by a hash of their x86 bytes, so a patch or game update misses instead of running stale
code. This is new FEX code that has never run on this port; it's off until you test it. What to look
for: shorter level loads and less stutter in the first minute of a level; turn it off if the game
crashes or acts strangely.

### 5. GPU profiling logs more (when the switch is on)
`gpu_profile=1` now also sets `SPARTAN_FRAME_STATS=1` and `SPARTAN_PERF_DIAG=1`, which were already in
the engine:
- **Frame stats** every 5 s: compile time, GPU command thread µs per draw and idle %, and how long it
  was blocked on the recorder, host copies, copy threads and GPU ticks.
- **Draw pipe**: how often and where the GPU command thread waited for the draw preparation thread.
- **Wait sites**: every place the CPU stopped to wait for the GPU, with call counts and time.

These are what's needed to explain the 2.3 ms GPU idle gap (see below).

### Also in this branch
- Fast cores fix: inherited affinity masks are compared core by core (the Bionic `cpu_set_t` bug from
  the v8 run). Still off by default.

## Second pass (v10)

### 6. PS4 floating-point mode for the game's threads (on)
`cpu/guest_cpu_fex.cpp`. The PS4 runs game threads with flush-to-zero and denormals-are-zero set
(MXCSR 0x9FC0). The x86-64 build sets that on every game thread (`runtime_orbis_fpu`, with a note
that physics can drift without it), but that code only runs on x86 hosts: under FEX every thread
started at FEX's default 0x1F80, and the game never loads MXCSR itself. Now each guest thread starts
with 0x9FC0, and FPCR.FZ is set on its host thread (FEX takes DAZ from the guest state on every
entry, but FTZ only from the host register). Neither the old v4 build nor v1–v9 had this, and the
game ran, so it is a switch: Settings → Performance → **PS4 floating-point mode**. Turn it off if
physics or animation look different.

### 7. Screen refresh follows the frame rate cap (on)
`GameActivity.pickRefreshRate`. The display mode was only chosen when frame generation was on, and
this build no longer has frame generation, so a 60 FPS cap left the 120 Hz panel refreshing twice per
game frame. Now the slowest refresh that is a whole multiple of the cap is used (60 Hz for 30 or 60,
120 for 120, the fastest when uncapped). Settings → Performance → **Match screen refresh to the frame
rate cap**. The trade-off: when the game drops below 60, a 60 Hz panel holds a frame for two refreshes
(33 ms) where 120 Hz could show it after 25 ms. Turn it off if that judder bothers you.

### 8. Faster GPU memory tracking switch (off)
`page_manager.cpp`. On Android the engine watches the game's writes to GPU-cached memory with
`mprotect` and SIGSEGV. Each protection change takes the whole process's memory-map lock for
writing, and each fault is a signal through FEX. The engine already had a userfaultfd version
(write-protect bits changed under the read lock, faults served by one thread) behind
`SPARTAN_UFFD=1`. It's now a switch, **Faster GPU memory tracking (experimental)**, and it first checks
that the kernel can write-protect a page of shared memory (what the guest memory is), falling back to
signals if not. Before, a kernel that accepted the API but not shared memory would have left writes
untracked (stale textures). The profiling run's "write faults/s" in the frame stats line says whether
this matters for this game.

### Checked and fine
- Environment lookups in per-draw code: all cached in statics.
- The app shows frames with `ASurfaceControl` buffers (zero copy, scaled by the display hardware).
- AHB release fences are imported as semaphores (no CPU wait per frame).
- Pad input: a `stat` every 4 ms, the file is read only when it changed. Performance overlay: once a
  second.
- Frame limiter: sleeps, no busy wait.

### Still open
- The alias copy (C above): the Srgb and Unorm requests are Vulkan-compatible, so the texture cache's
  "use a view" branch should have taken them. Something else (block size, size or pool-reuse branch in
  `ResolveOverlap`) makes a second image. `SPARTAN_PERF_DIAG` logs the images created most often, so
  the profiling run should show which.

## Third pass (v11)

### Fixes to this branch's own changes
- **Driver pipeline cache rewrote the whole file every start.** Cache hits count as built pipelines, so
  after the warm-up it saved an identical file (tens of MB) each session. It now skips the write when
  the merged data is the same size as what was loaded or last saved.
- **Refresh matching could pick a 30 Hz mode** for a 30 FPS cap if the panel lists one, which would
  also slow the touch controls and menus. It now never goes below 60 Hz.

### Checked and fine
- Command recording uses in-place chunks (no allocation per command); descriptors are pushed
  (`vkCmdPushDescriptorSetKHR`) with their data copied into the same chunks.
- Read-only buffers up to the stream threshold go through a device-local stream buffer filled by copy
  threads, so render passes are not broken for uploads.
- Robust buffer/image access stays on: the game relies on out-of-bounds reads returning zero, as on
  GCN hardware.
- Guest code only runs on the game's own threads (thread entry, module init, exit handlers), so the
  PS4 floating-point mode does not reach the engine's shader compiler or GPU threads.
- Three present buffers between the engine and the app.

### Found, not changed
- **An extra full-screen pass per frame on the present path.** The game's image goes through the
  post-process pass (gamma/HDR) into an intermediate frame image, which is then copied into the
  display buffer. Writing the post-process straight into the display buffer would save a full-screen
  write and read per frame (an estimated 0.2–0.4 ms of GPU at 1080p, and bandwidth). The frame queue
  between the GPU thread and the present thread is built around that intermediate image, so this is
  a restructuring, best done with a phone to test on.
- `SPARTAN_BUFFER_STATS` would add useful data to profiling runs, but its counters are unlocked maps
  that more than one thread may update: not turned on with GPU profiling.

## Findings not changed tonight (need on-device data or are risky blind)

### A. The GPU idle gap (2.3 ms per frame, 2 gaps)
Two submissions per frame and the GPU waits ~1.2 ms before each. Since none of the frame hand-off
settings changed it, the likely causes are:
1. **The CPU chain takes slightly longer per frame than the GPU** (~15 ms vs ~13 ms when cool). Then
   the GPU waits no matter how work is split. Threads are only 40–55% busy because they hand off to
   each other (GpuComm → draw prep → recorder → GPU), and each waits on the next at certain packets
   (`DrainDrawPipe`).
2. **A mid-frame `scheduler.Finish()`** (CPU waits for the GPU to go idle, then the GPU waits for the
   CPU). Several texture cache paths still do this (readback pressure, `CanFit` overflow).

The new profiling output tells these apart: (1) shows as high "stage A waited %" and drain reasons;
(2) shows as wait sites in the `SPARTAN_PERF_DIAG` table. Fixes differ: (1) means removing drains on
specific packet types, or PGO; (2) means making that wait deferred.

Splitting each frame into more submissions would not raise the frame rate if (1) is the cause; it
only lowers latency.

### B. The 28 tiny compute dispatches (`dc647184`, 1×1×6 groups)
~35 µs each, almost all of it barrier and pipeline drain overhead rather than work: the shader runs 6
workgroups. The engine can't merge them without knowing what they do. If the frame stats show the
GPU as the limit, the next step is to dump this shader and see if it can be handled on the CPU (as
shadPS4's `ExecuteShaderHLE` already does for some), or batched.

### C. The per-frame alias copy (0.28 ms at 1080p)
The game renders into an sRGB target and reads the same memory as UNORM. The texture cache keeps two
images and copies one into the other (`TextureCache::SynchronizeAlias`). A single image created with
`VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT` and viewed as both formats would make the copy unnecessary. This
touches the texture cache's overlap rules, which have broken textures before (#138, #194), so it
needs a test session to confirm the right image is being aliased.

### D. Profile-guided optimization
Already wired: `SPARTAN_PGO=generate` builds an instrumented engine, the app's log export collects
`logs/pgo/*.profraw`, and `SPARTAN_PGO=use` builds with the profile. Typical gains on emulator
front-ends are 5–15% CPU. It's worth doing once the remaining CPU stalls are understood, since every
code change after the profile reduces its value. Needs one 10–15 minute session on the instrumented
build.

### E. FEX settings
Our `fex-compatible.json` already has the fast choices: TSO off (with the switch for crashes),
x87 reduced precision, multiblock JIT, the L2 lookup cache on and a fixed-size L1 (less stutter, a
bit more memory). FEX detects the CPU's features at run time, so the Oryon cores' atomics and
ordered loads (LSE, LRCPC2) are used without flags. Nothing else in FEX's option list is a clear
win for this game.

### F. Thermal throttling
At 1080p/120 the GPU runs near its limit and the phone throttles within minutes. Every saving above
also delays throttling. For long sessions the biggest single lever remains the frame rate cap and
render resolution.

### G. Shader cache on a driver change
The SPIR-V cache doesn't depend on the driver, but the new driver pipeline cache does: after
switching Turnip versions, the first run rebuilds it (the log says "saved for another GPU driver:
starting over"). That's expected.

## Settings to check after installing v11
- **Frames queued**: set it back to **1** if it's still 2 from the earlier test (2 didn't help and
  adds a frame of input lag).
- **GPU profiling**: off for normal play.

## Test plan for v11
1. **Load time**: start the game twice. On the second start, compare the time to get in-game, and
   send the log: I'm looking for "Driver pipeline cache: … MB loaded" and the "Pipeline warm-up" and
   "Pipeline build time" lines.
2. **Same spot, 1080p/120, profiling off**: FPS against the 78 baseline.
3. **Profiling run** (as before, about a minute): the new stall breakdown tells us which of A(1) or
   A(2) is behind the idle gap.
4. Optional, one at a time: the experimental CPU code cache switch (two starts in a row, same checks
   as step 1) and the faster GPU memory tracking switch (look for texture problems; the log says
   "memory tracking with userfaultfd" or why it fell back).

#!/system/bin/sh
# gport: the standalone Android app's launch script, run in the app sandbox by GameActivity with
# Android's own /system/bin/sh (toybox only: no bash, no rootfs). It turns the app's environment
# (GOW3_*, the contract with android-launcher) into the runtime's (SPARTAN_*) and hands over to
# run.py, the same launch path as the desktop and nixport builds: run.py prepares the game (patches,
# mods, the pause menu, the linked boot image) with the bundled Python and starts
# bionic/bin/spartanport-probe.
#
# usage: run-bionic.sh [game|vulkan]
set -eu
files=${FXD_FILES:-/data/user/0/com.spartanport.android/files}
base="$files/gow3port"
bionic="$base/bionic"
python="$base/python"
export PATH=/system/bin
export HOME="$files/home/gow3port"
export TMPDIR="$files/tmp" XDG_RUNTIME_DIR="$files/tmp"
mkdir -p "$HOME" "$TMPDIR"

# ---- Settings and data: the app's gow3.ini and gow3data (kept across runtime updates) ----
data_root=${GOW3_DATA_DIR:-$files/gow3data}
export SPARTAN_DATA_DIR="$data_root"
export SPARTAN_CONFIG="${GOW3_CONFIG:-$data_root/gow3.ini}"
export SPARTAN_USER_DIR="${GOW3_USER_DIR:-$data_root/user}"
export SPARTAN_LOG_DIR="${GOW3_LOG_DIR:-$data_root/logs}"
mkdir -p "$data_root" "$SPARTAN_USER_DIR" "$SPARTAN_LOG_DIR" "$SPARTAN_LOG_DIR/failed-shaders"
[ -f "$SPARTAN_CONFIG" ] || cp "$base/gow3.default.ini" "$SPARTAN_CONFIG"
setting() { sed -n "s/^$1=//p" "$SPARTAN_CONFIG" 2>/dev/null | tail -n 1; }
[ -n "${GOW3_GAME_DIR:-}" ] && export SPARTAN_GAME_DIR="$GOW3_GAME_DIR"
[ -n "${GOW3_PATCH_DIR:-}" ] && export SPARTAN_PATCH_DIR="$GOW3_PATCH_DIR"
export SPARTAN_FAILED_SHADER_DIR="$SPARTAN_LOG_DIR/failed-shaders"
# In-game "Apply and restart" starts this script again (src/probe.c runtime_restart).
export SPARTAN_ANDROID_RUN="$base/run-bionic.sh"

# ---- Input: the app's PadBridge writes every controller (touch and physical) to a file ----
export SPARTAN_ANDROID_INPUT=1
export SPARTAN_PAD_FILE="$base/android-pad.state" SPARTAN_PAD_QUIET=1
export SPARTAN_PAD_RUMBLE_FILE="$base/android-pad.rumble"
export SPARTAN_IME_FILE="$base/ime.request"

# ---- Display: frames go to the app through the present socket (AHardwareBuffers) ----
export SPARTAN_PRESENT_SOCKET="${GOW3_PRESENT_SOCKET:-$files/gow3present.sock}"
# The present surface: the output resolution the app's settings chose (1:1 with the scene when the
# upscaler is off, the usual case on a phone).
output=$(setting output_res)
case $output in 1920x1080|1600x900|1280x720|960x540|854x480) ;; *) output=1280x720 ;; esac
# Without an upscaler (upscaler off, FSR 1 off) the display buffers take the scene's size and the
# phone's display hardware scales them to the screen (gow3present: SurfaceControl geometry). A
# 1080p buffer for a 540p scene made the post-process pass shade four times the pixels (0.48 ms of
# GPU per frame at 540p on the S25 Ultra) only to upscale what the display scales for free.
if [ "$(setting upscaler)" = off ] && [ "$(setting fsr1)" != 1 ]; then
    case "$(setting render_resolution)" in
        480p) output=854x480 ;; 540p) output=960x540 ;; 720p) output=1280x720 ;; 900p) output=1600x900 ;;
    esac
fi
export SPARTAN_SCREEN_W="${GOW3_SCREEN_W:-${output%x*}}" SPARTAN_SCREEN_H="${GOW3_SCREEN_H:-${output#*x}}"
export SPARTAN_FULLSCREEN=1
# Profile-guided optimization: an instrumented GPU library (SPARTAN_PGO=generate) writes its
# counters here every 30 s; other builds ignore it.
export SPARTAN_PGO_FILE="$files/gow3data/pgo/gpu-%m.profraw"
mkdir -p "$files/gow3data/pgo" 2>/dev/null
# VSync (vsync=1): the app shows every frame for at least one refresh, in order; 0: the newest frame
# wins. The app reads the choice from the HELLO message (gow3_present_proto.h).
if [ "$(setting vsync)" = 1 ]; then export SPARTAN_VSYNC=1; else export SPARTAN_VSYNC=0; fi
# ahb_early_export (on unless set to 0): hand each frame over with a pending GPU fence instead of
# waiting for the GPU to finish it (vk_presenter.cpp AhbEarlyExport): the present thread no longer
# stalls a whole frame on the GPU. Stable on Turnip on the S25 Ultra; set it to 0 if the game loses
# the GPU (exit 23, "device lost") with a driver that cannot take it.
[ "$(setting ahb_early_export)" != 0 ] && export SPARTAN_AHB_EARLY_EXPORT=1
# Deferred GPU readbacks are on unless the player turned them off: the engine's ARM default is off
# (device loss on a tablet with stock drivers), which halved the frame rate on the S25 Ultra, where
# the Android line always shipped them on. A settings file that never chose gets the key written.
grep -q '^deferred_readback=' "$SPARTAN_CONFIG" 2>/dev/null || printf 'deferred_readback=1\n' >> "$SPARTAN_CONFIG"
grep -q '^stale_readback=' "$SPARTAN_CONFIG" 2>/dev/null || printf 'stale_readback=1\n' >> "$SPARTAN_CONFIG"
# gpu_profile=1: the engine's GPU profiler (timestamps around every pass; it ends render passes to
# take them, so the game runs slower while it is on): per-pass costs in the log every 5 s, and each
# thread's CPU use and cores (src/runtime_threadprof.c), and where the GPU command thread waits for
# the draw recording thread and what the shader compiles cost (SPARTAN_FRAME_STATS), and every place
# the CPU stops to wait for the GPU, with its cost (SPARTAN_PERF_DIAG).
[ "$(setting gpu_profile)" = 1 ] && export SPARTAN_GPU_PROFILE=1 SPARTAN_FRAME_STATS=1 SPARTAN_PERF_DIAG=1
# fast_cores=1: the game's main thread and the GPU command thread run on the fastest cores
# (src/runtime_threadprof.c): each frame passes through them in turn.
[ "$(setting fast_cores)" = 1 ] && export SPARTAN_FAST_CORES=1

# ---- GPU driver (gow3.ini gpu_driver): the phone's own, or an adrenotools-style package the app
# installed under files/drivers/<name>/ (DriverManager). Empty / auto / a vanished id: automatic.
gpu_driver=$(setting gpu_driver)
case $gpu_driver in
    ''|auto|system|.*|*/*) gpu_driver= ;;
esac
unset SPARTAN_VULKAN_DRIVER
if [ -n "$gpu_driver" ] && [ -f "$files/drivers/$gpu_driver/driver.lib" ]; then
    driver_lib=$(cat "$files/drivers/$gpu_driver/driver.lib" 2>/dev/null || true)
    case $driver_lib in
        ''|*/*|.*) echo "GPU driver $gpu_driver is not installed: system driver" ;;
        *) if [ -f "$files/drivers/$gpu_driver/$driver_lib" ]; then
               export SPARTAN_VULKAN_DRIVER="$files/drivers/$gpu_driver/$driver_lib"
               echo "GPU driver: $gpu_driver"
           fi ;;
    esac
fi
[ -n "${SPARTAN_VULKAN_DRIVER:-}" ] || echo 'GPU driver: system (stock)'

# ---- Sound: SDL's disk driver writes s16 stereo 48 kHz into the FIFO the app plays (AudioBridge);
# only when the app made it, since a FIFO nobody reads fills up.
if [ -p "$base/audio.fifo" ] && [ -f "$base/audio.fifo.ready" ]; then
    export SDL_AUDIO_DRIVER=disk SDL_AUDIO_DISK_OUTPUT_FILE="$base/audio.fifo"
    export SDL_AUDIO_DISK_TIMESCALE=0 SDL_AUDIO_DEVICE_SAMPLE_FRAMES=512
else
    echo "Android audio bridge is not ready (expected $base/audio.fifo.ready)" >&2
    exit 12
fi

# ---- CPU emulation: FEXCore settings for the game's x86-64 code ----
# FEXCore reads its Config.json from here (only the guest's code runs on it: no rootfs or loader).
export FEX_APP_CONFIG_LOCATION="$HOME/.fex-emu/"
export FEX_APP_DATA_LOCATION="$HOME/.fex-emu/"
export FEX_APP_CACHE_LOCATION="$HOME/.cache/fex-emu/"
mkdir -p "$HOME/.fex-emu" "$HOME/.cache/fex-emu"
cp "$base/fex-compatible.json" "$HOME/.fex-emu/Config.json"
# fex_tso (gow3.ini): 0 (default) emulates x86 memory ordering only where the game needs it, as the
# Android line always shipped; 1 orders every memory access as x86 does - slower, for a crash or
# a corruption that only shows on this device.
if [ "$(setting fex_tso)" = 1 ]; then
    export FEX_TSOENABLED=1 FEX_VECTORTSOENABLED=1 FEX_MEMCPYSETTSOENABLED=1 FEX_HALFBARRIERTSOENABLED=1
    echo "FEX: x86 memory ordering on every access (fex_tso=1)"
fi
# guest_ftz (gow3.ini): 1 (default) runs the game's threads with the PS4's MXCSR (flush-to-zero,
# denormals-are-zero; cpu/guest_cpu_fex.cpp); 0 keeps FEXCore's x86 default.
[ "$(setting guest_ftz)" = 0 ] && export SPARTAN_GUEST_FTZ=0
# uffd_tracking (gow3.ini): 1 tracks the game's writes to GPU-cached memory with userfaultfd
# write-protection (gpu/shadps4/video_core/page_manager.cpp) instead of mprotect and SIGSEGV.
# Experimental: falls back to signals if the kernel refuses userfaultfd.
[ "$(setting uffd_tracking)" = 1 ] && export SPARTAN_UFFD=1
# prep_workers (gow3.ini): draw preparation threads (vk_draw_prep.cpp); auto (unset) = half the cores.
# fb_compression (gow3.ini, on unless 0): view format lists on the engine's images, so Turnip keeps UBWC
# compression on render targets and uncompressed textures (image.cpp).
[ "$(setting fb_compression)" != 0 ] && export SPARTAN_UBWC=1
# srgb_views=0 (gow3.ini): keep the shader-side sRGB decode for force_degamma samplers.
[ "$(setting srgb_views)" = 0 ] && export SPARTAN_SRGB_VIEWS=0
# tu_debug / ir3_debug (gow3.ini, not in the app): Turnip's TU_DEBUG and its shader compiler's
# IR3_SHADER_DEBUG flags for a test run, e.g. tu_debug=perf, ir3_debug=disasm.
[ -n "$(setting tu_debug)" ] && export TU_DEBUG="$(setting tu_debug)"
[ -n "$(setting ir3_debug)" ] && export IR3_SHADER_DEBUG="$(setting ir3_debug)"
# dump_shaders=1 (gow3.ini, not in the app): the game's shaders and their SPIR-V translations,
# saved as they are built (pipeline_cache.cpp DumpShader).
[ "$(setting dump_shaders)" = 1 ] && export SPARTAN_DUMP_SHADERS=1
case "$(setting prep_workers)" in 1|2|3) export SPARTAN_PREP_WORKERS="$(setting prep_workers)" ;; esac
# jit_disk_cache (gow3.ini): 1 keeps FEX's translated blocks of the game's code in
# $HOME/.cache/fex-emu/DiskCache for the next start (blocks found by a hash of their x86 bytes,
# so a patch or update misses instead of running stale code). Experimental, off by default.
if [ "$(setting jit_disk_cache)" = 1 ]; then
    export FEX_DISKCACHE=1
    echo "FEX: translated code kept on disk (jit_disk_cache=1)"
fi

# ---- Profile-guided optimization: an instrumented build (SPARTAN_PGO=generate) writes its counters
# here every 30 s (gpu/shim/spartanportgpu.cpp), merged per library (%m); the app's log export
# carries them out. Other builds ignore the variable.
mkdir -p "$SPARTAN_LOG_DIR/pgo"
export LLVM_PROFILE_FILE="$SPARTAN_LOG_DIR/pgo/spartanport-%m.profraw"

# ---- Python (the launch logic, run.py) ----
export PYTHONHOME="$python" PYTHONUTF8=1
export PYTHONPYCACHEPREFIX="$files/tmp/pycache"
export SPARTAN_PROBE="$bionic/bin/spartanport-probe"
LD_LIBRARY_PATH="$bionic/lib:$python/lib"; export LD_LIBRARY_PATH
unset LD_PRELOAD

# This device's own overrides (experiments, tuning): sourced last, not part of the runtime.
[ -f "$base/bionic-local.sh" ] && . "$base/bionic-local.sh"
cd "$base"
[ -x "$SPARTAN_PROBE" ] || { echo "The runtime is missing: $SPARTAN_PROBE" >&2; exit 2; }

case ${1:-game} in
    vulkan)
        exec "$SPARTAN_PROBE" --vulkan-only
        ;;
    game)
        [ -n "${SPARTAN_GAME_DIR:-}" ] && [ -f "$SPARTAN_GAME_DIR/eboot.bin" ] ||
            { echo "Game missing: ${SPARTAN_GAME_DIR:-(not chosen)}" >&2; exit 2; }
        # SPARTAN_GAME_CPUS: the CPUs the game may use (a taskset -c list), e.g. 2-7 for the big cores.
        if [ -n "${SPARTAN_GAME_CPUS:-}" ]; then
            exec /system/bin/taskset -c "$SPARTAN_GAME_CPUS" "$bionic/bin/spartanport-python" "$base/run.py"
        fi
        exec "$bionic/bin/spartanport-python" "$base/run.py"
        ;;
    *) echo 'usage: run-bionic.sh game|vulkan' >&2; exit 2 ;;
esac

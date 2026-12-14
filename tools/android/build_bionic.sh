#!/usr/bin/env bash
# gport: the Android (NDK / Bionic) build of the native game process, the standalone APK's only
# runtime: libgportcpu.so (FEXCore), libgportgpu.so (GPU / HLE), spartanport-probe (the runtime
# executable) and kgsl-chip-id. Output: out/bionic/{bin,lib}.
# Needs tools/android/build_bionic_deps.sh (the NDK and the third-party libraries) first.
# STL: c++_shared everywhere (libgportcpu, libgportgpu and the probe share one libc++_shared.so; a
# static libc++ in several DSOs would give each its own exception/RTTI/new state).
#
#   SPARTAN_NDK            the NDK r29 (default: .local-deps/android/sdk or the Android SDK's)
#   SPARTAN_ARM64_HEADERS  header-only packages (robin-map, VMA, Boost >= 1.87, magic_enum)
#   SPARTAN_BOOST_DIR / SPARTAN_BOOST_HEADERS_DIR  Boost's CMake package directories
#   SPARTAN_JOBS           parallel jobs (default: every core)
#   SPARTAN_LTO            ON / OFF: link-time optimization of libgportgpu (default ON)
#   SPARTAN_CPU_TUNE       -mcpu for the GPU library and the probe (default: generic armv8.2-a, the
#                          same floor FEXCore is built for)
set -euo pipefail
# conda-forge compilers export the host's (x86-64) flags and library paths: the Android
# cross-compile must not see them.
unset CFLAGS CPPFLAGS LDFLAGS CXXFLAGS LIBRARY_PATH CPATH C_INCLUDE_PATH CXX_INCLUDE_PATH
cd -- "$(dirname -- "$0")/../.."
out=out/bionic
root=$PWD/.local-deps/android

ndk=${SPARTAN_NDK:-}
if [[ -z $ndk || ! -f "$ndk/build/cmake/android.toolchain.cmake" ]]; then
    for candidate in \
        "$root/sdk/ndk/29.0.14206865" \
        "${ANDROID_HOME:-}/ndk/29.0.14206865" \
        "${ANDROID_SDK_ROOT:-}/ndk/29.0.14206865" \
        "$HOME/Library/Android/sdk/ndk/29.0.14206865" \
        "$HOME/Android/Sdk/ndk/29.0.14206865"; do
        if [[ -f "$candidate/build/cmake/android.toolchain.cmake" ]]; then
            ndk=$candidate
            break
        fi
    done
fi
api=${SPARTAN_ANDROID_API:-30}
prefix=$root/bionic-prefix
headers=${SPARTAN_ARM64_HEADERS:-$PWD/.local-deps/root/usr}
toolchain=$ndk/build/cmake/android.toolchain.cmake
llvm=$(find "$ndk/toolchains/llvm/prebuilt" -maxdepth 1 -type d -name "*x86_64" | head -1)
J=${SPARTAN_JOBS:-$(nproc 2>/dev/null || sysctl -n hw.ncpu)}
lto=${SPARTAN_LTO:-ON}
[[ -f $toolchain ]] || { echo "No NDK: $ndk (tools/android/build_bionic_deps.sh)" >&2; exit 1; }
[[ -f $prefix/.done-ffmpeg ]] || { echo "No Bionic deps in $prefix (tools/android/build_bionic_deps.sh)" >&2; exit 1; }
[[ -d $headers/share/cmake/tsl-robin-map ]] || { echo "No header-only packages in $headers" >&2; exit 1; }
mkdir -p "$out"
ndk_cmake=(-DCMAKE_TOOLCHAIN_FILE="$toolchain" -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-$api -DANDROID_STL=c++_shared)

# Target CPU: FEXCore is built for armv8.2-a (LSE atomics, half precision, dot product off), so the
# package already needs it; the GPU library and the probe use the same floor instead of the NDK's
# armv8-a default (atomics through outline helpers). SPARTAN_CPU_TUNE overrides it for a build made
# for one phone.
cpu_flags=${SPARTAN_CPU_TUNE:+-mcpu=$SPARTAN_CPU_TUNE}
cpu_flags=${cpu_flags:--march=armv8.2-a}

# FEX: no glibc jemalloc hook (glibc only; it serves thunks, which this build does not use). Its
# own code follows SPARTAN_CPU_TUNE too (FEX's TUNE_CPU); the JIT picks the phone's features at
# run time either way.
fex_tune=${SPARTAN_CPU_TUNE:-generic}
if [[ -f $out/fex/CMakeCache.txt ]] && ! grep -q "^TUNE_CPU:STRING=$fex_tune$" "$out/fex/CMakeCache.txt"; then
    rm -f "$out/fex/CMakeCache.txt" "$out/fex/build.ninja"
fi
if [[ ! -f $out/fex/build.ninja ]]; then
    cmake -S third_party/FEX -B "$out/fex" -G Ninja "${ndk_cmake[@]}" \
        -DCMAKE_BUILD_TYPE=Release -DCMAKE_PROJECT_FEX_INCLUDE="$PWD/cpu/fex_project.cmake" \
        -DBUILD_TESTING=OFF -DBUILD_THUNKS=OFF -DBUILD_FEXCONFIG=OFF -DBUILD_STEAM_SUPPORT=OFF \
        -DBUILD_FEX_LINUX_TESTS=OFF -DENABLE_ZYDIS=OFF -DTUNE_ARCH=armv8.2-a -DTUNE_CPU="$fex_tune" \
        -DENABLE_JEMALLOC_GLIBC_ALLOC=OFF >/dev/null
fi
ninja -C "$out/fex" -j "$J" gportcpu > "$out/fex-build.log" 2>&1 || { grep -E "error|FAILED" "$out/fex-build.log" | head -40 >&2; exit 1; }

# GPU library: no libvulkan (gpu/shim/vk_driver_loader.cpp loads the driver), no X11.
export PKG_CONFIG_PATH=$prefix/lib/pkgconfig:$prefix/share/pkgconfig
export PKG_CONFIG_LIBDIR=$PKG_CONFIG_PATH
boost_dir=${SPARTAN_BOOST_DIR:-}
boost_headers_dir=${SPARTAN_BOOST_HEADERS_DIR:-}
if [[ -z $boost_dir ]]; then
    boost_dir=$(compgen -G "$headers/lib/cmake/Boost-*/BoostConfig.cmake" | head -1 | xargs -r dirname || true)
fi
if [[ -z $boost_headers_dir ]]; then
    boost_headers_dir=$(compgen -G "$headers/lib/cmake/boost_headers-*/boost_headers-config.cmake" | head -1 | xargs -r dirname || true)
fi
[[ -n $boost_dir && -f $boost_dir/BoostConfig.cmake ]] || {
    echo "No Boost CMake package (set SPARTAN_BOOST_DIR or install Boost headers)" >&2; exit 1; }
# The FSR SDK patches (gpu/patches/fsr-vulkan), as the desktop build.sh applies them.
if [[ -d gpu/third_party/fsr-vulkan ]]; then
    for patch in gpu/patches/fsr-vulkan/*.patch; do
        [[ -f $patch ]] || continue
        if ! git -C gpu/third_party/fsr-vulkan apply --reverse --check "$PWD/$patch" 2>/dev/null; then
            git -C gpu/third_party/fsr-vulkan apply "$PWD/$patch"
        fi
    done
fi
# A changed LTO or CPU choice needs a new configure (CMake keeps both in its cache).
if [[ -f $out/gpu/CMakeCache.txt ]] && ! grep -q "^SPARTAN_LTO:BOOL=$lto$" "$out/gpu/CMakeCache.txt"; then
    rm -f "$out/gpu/CMakeCache.txt"
fi
if [[ -f $out/gpu/CMakeCache.txt ]] && ! grep -qF -- "$cpu_flags" "$out/gpu/CMakeCache.txt"; then
    rm -f "$out/gpu/CMakeCache.txt"
fi
# -O3 as upstream shadPS4's Release builds (CMake's RelWithDebInfo is -O2), with the debug info kept
# for crash backtraces.
gpu_opt="-O3 -g -DNDEBUG"
if [[ -f $out/gpu/CMakeCache.txt ]] && ! grep -qF -- "CMAKE_CXX_FLAGS_RELWITHDEBINFO:STRING=$gpu_opt" "$out/gpu/CMakeCache.txt"; then
    rm -f "$out/gpu/CMakeCache.txt"
fi
# A different PGO mode (off, generate, use) needs a new configure: the cache keeps the old one.
if [[ -f $out/gpu/CMakeCache.txt ]] && ! grep -qx -- "SPARTAN_PGO:STRING=${SPARTAN_PGO:-off}" "$out/gpu/CMakeCache.txt"; then
    rm -f "$out/gpu/CMakeCache.txt"
fi
# The conda environment must not be in FIND_ROOT_PATH/PREFIX_PATH (its x86-64 libm/libatomic):
# the header-only packages come through their *_DIR below.
if [[ ! -f $out/gpu/CMakeCache.txt ]]; then
    cmake -S gpu -B "$out/gpu" -G Ninja "${ndk_cmake[@]}" \
        -DCMAKE_BUILD_TYPE=RelWithDebInfo -DSPARTAN_PGO=${SPARTAN_PGO:-off} -DSPARTAN_LTO="$lto" \
        -DSPARTAN_ARM=ON \
        "-DCMAKE_C_FLAGS=$cpu_flags" "-DCMAKE_CXX_FLAGS=$cpu_flags" \
        "-DCMAKE_C_FLAGS_RELWITHDEBINFO=$gpu_opt" "-DCMAKE_CXX_FLAGS_RELWITHDEBINFO=$gpu_opt" \
        "-DCMAKE_FIND_ROOT_PATH=$prefix" -DCMAKE_FIND_ROOT_PATH_MODE_PACKAGE=BOTH \
        -DCMAKE_FIND_ROOT_PATH_MODE_INCLUDE=BOTH \
        -DCMAKE_PREFIX_PATH="$prefix" \
        -Dtsl-robin-map_DIR="$headers/share/cmake/tsl-robin-map" \
        -DVulkanMemoryAllocator_DIR="$headers/share/cmake/VulkanMemoryAllocator" \
        -DBoost_DIR="$boost_dir" \
        ${boost_headers_dir:+-Dboost_headers_DIR="$boost_headers_dir"} \
        -Dmagic_enum_DIR="$headers/share/cmake/magic_enum" >/dev/null
fi
ninja -C "$out/gpu" -j "$J" spartanportgpu > "$out/gpu-build.log" 2>&1 || { grep -v '^\[' "$out/gpu-build.log" | grep -B2 -A6 "error" | head -80 >&2; exit 1; }

# Android's linker binds every symbol at load: a vk* symbol left undefined (code calling Vulkan
# directly, with no libvulkan linked) would stop the game from starting on the phone. Those calls go
# through gpu/shim/vk_forwarders_android.cpp (tools/android/gen_vk_forwarders.py adds them).
undefined_vk=$("$llvm/bin/llvm-nm" -D --undefined-only "$out/gpu/libgportgpu.so" | awk '$2 ~ /^vk/ {print $2}')
if [[ -n $undefined_vk ]]; then
    echo "libgportgpu.so calls Vulkan functions nothing defines on Android:" $undefined_vk >&2
    echo "  add them: python3 tools/android/gen_vk_forwarders.py <vulkan_core.h> gpu/shim/vk_forwarders_android.cpp <names>" >&2
    exit 1
fi

mkdir -p "$out/bin" "$out/lib"
# Release payloads are stripped (RelWithDebInfo's -g makes libgportgpu.so >100 MB); the build
# directories keep the unstripped copies for symbolizing crashes.
"$llvm/bin/llvm-strip" -o "$out/lib/libgportcpu.so" "$out/fex/libgportcpu.so"
"$llvm/bin/llvm-strip" -o "$out/lib/libgportgpu.so" "$out/gpu/libgportgpu.so"
# The probe links SDL3: the game's audio goes through SDL's disk driver into the app's FIFO
# (AudioBridge), so libSDL3.so is a required part of the payload.
[[ -f $prefix/lib/libSDL3.so ]] || {
    echo "libSDL3.so missing in $prefix (tools/android/build_bionic_deps.sh builds it)" >&2
    exit 1
}
cp -f "$prefix/lib/libSDL3.so" "$out/lib/"
cp -f "$llvm/sysroot/usr/lib/aarch64-linux-android/libc++_shared.so" "$out/lib/"

cc=("$llvm/bin/aarch64-linux-android$api-clang" -fuse-ld=lld $cpu_flags)
mkdir -p "$out/atrac9"
for source in third_party/LibAtrac9/C/src/*.c; do
    "${cc[@]}" -std=c99 -O2 -g -w -fPIC -c "$source" -o "$out/atrac9/$(basename "${source%.c}").o"
done
"$llvm/bin/llvm-ar" rcs "$out/libatrac9.a" "$out"/atrac9/*.o
# PIE (Android requires it; the desktop build is -no-pie for its brk heap, see src/probe.c main),
# -rdynamic: libgportgpu resolves the runtime_* symbols against the executable. Only the NDK
# sysroot is linked: no libvulkan.
export PKG_CONFIG_SYSROOT_DIR=
read -r -a pv_includes <<< "$(pkg-config --cflags libavcodec libavutil libswscale libswresample sdl3)"
read -r -a pv_libraries <<< "$(pkg-config --libs libavcodec libavutil libswscale libswresample sdl3)"
links=(-L"$out/lib" -lgportgpu -lgportcpu -Wl,-rpath,'$ORIGIN/../lib' -rdynamic -pie)
"${cc[@]}" -std=c11 -O2 -g -Wall -Wextra -pthread -I"$prefix/include" -I. -Isrc \
    "${pv_includes[@]}" \
    src/probe.c src/runtime*.c src/vulkan_smoke.c "$out/libatrac9.a" -lm "${links[@]}" \
    "${pv_libraries[@]}" \
    -o "$out/bin/spartanport-probe"
"${cc[@]}" -std=c11 -O2 -Wall -Wextra -Werror tools/android/build/kgsl_chip_id.c -pie \
    -o "$out/bin/kgsl-chip-id"

echo "Built $out/bin/spartanport-probe, $out/lib/libgportgpu.so, $out/lib/libgportcpu.so (Bionic, API $api, $cpu_flags, LTO $lto)"

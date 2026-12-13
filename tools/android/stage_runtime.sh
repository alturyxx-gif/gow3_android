#!/usr/bin/env bash
# gport: the standalone APK's runtime payload (android-launcher's RuntimeInstaller unpacks it into
# files/gow3port). Inputs: out/bionic (tools/android/build_bionic.sh) and python.org's Android
# build of CPython (fetched once into .local-deps/android/python). Output: runtime.payload and
# runtime.sha256 in out/android-release/assets and out/android-debug/assets (the APK's assets).
#
# Layout (the top-level roots match tools/android/runtime/runtime-manifest.bionic.json):
#   gow3port/run-bionic.sh, run.py, scripts/, patches/, config/gport-build-flags.json,
#            gow3.default.ini, fex-compatible.json
#   gow3port/bionic/bin/spartanport-probe, spartanport-python, kgsl-chip-id
#   gow3port/bionic/lib/libgportgpu.so, libgportcpu.so, libc++_shared.so, libSDL3.so
#   gow3port/python/lib/libpython3.X.so, python3.X/ (the standard library, trimmed)
#   home/gow3port/
set -euo pipefail
cd -- "$(dirname -- "$0")/../.."
root=$PWD
out=out/bionic
python_version=${SPARTAN_PYTHON_VERSION:-3.14.2}
python_sha256=${SPARTAN_PYTHON_SHA256:-}
python_dir=$root/.local-deps/android/python
tree=out/android-runtime-tree
archive=out/android-runtime/runtime.payload

die() { echo "stage_runtime: $*" >&2; exit 1; }
[[ -x $out/bin/spartanport-probe ]] || die "build the runtime first: bash tools/android/build_bionic.sh"

ndk=${SPARTAN_NDK:-${ANDROID_HOME:-}/ndk/29.0.14206865}
llvm=$(find "$ndk/toolchains/llvm/prebuilt" -maxdepth 1 -type d -name "*x86_64" | head -1)
[[ -n $llvm ]] || die "no NDK toolchain under $ndk (set SPARTAN_NDK)"
api=${SPARTAN_ANDROID_API:-30}

# ---- CPython for Android (python.org's official build: an embeddable libpython, no executable) ----
if [[ ! -f $python_dir/prefix/lib/libpython${python_version%.*}.so ]]; then
    rm -rf "$python_dir" && mkdir -p "$python_dir"
    curl -sSfL -o "$python_dir/python.tar.gz" \
        "https://www.python.org/ftp/python/$python_version/python-$python_version-aarch64-linux-android.tar.gz"
    if [[ -n $python_sha256 ]]; then
        echo "$python_sha256  $python_dir/python.tar.gz" | sha256sum -c - >/dev/null || die "Python archive checksum mismatch"
    fi
    tar -xzf "$python_dir/python.tar.gz" -C "$python_dir"
    rm -f "$python_dir/python.tar.gz"
fi
pyver=${python_version%.*}
prefix=$python_dir/prefix
# The interpreter executable: Py_BytesMain over libpython (tools/android/python/spartanport_python.c).
"$llvm/bin/aarch64-linux-android$api-clang" -O2 -Wall -Wextra -fPIE -pie \
    -I"$prefix/include/python$pyver" tools/android/python/spartanport_python.c \
    -L"$prefix/lib" -lpython"$pyver" -Wl,-rpath,'$ORIGIN/../../python/lib' \
    -o "$out/bin/spartanport-python"

# ---- The tree ----
rm -rf "$tree" && mkdir -p "$tree/gow3port/bionic/bin" "$tree/gow3port/bionic/lib" "$tree/gow3port/config" \
    "$tree/gow3port/python/lib" "$tree/home/gow3port"
g=$tree/gow3port
cp -f "$out/bin/spartanport-probe" "$out/bin/spartanport-python" "$out/bin/kgsl-chip-id" "$g/bionic/bin/"
cp -f "$out/lib/libgportgpu.so" "$out/lib/libgportcpu.so" "$out/lib/libc++_shared.so" "$out/lib/libSDL3.so" "$g/bionic/lib/"
install -m755 tools/android/device/run-bionic.sh "$g/run-bionic.sh"
cp -f run.py "$g/run.py"
cp -R scripts "$g/scripts"
cp -R patches "$g/patches"
find "$g/scripts" -name __pycache__ -prune -exec rm -r {} +
cp -f tools/android/config/gow3-default.ini "$g/gow3.default.ini"
cp -f tools/android/config/gow3-fex-compatible.json "$g/fex-compatible.json"
# The Python side of the CMake options (scripts/build_flags.py): ARM device defaults (720p, 60 FPS,
# no deferred readback on Adreno), not the nixport host.
printf '{\n  "arm": true,\n  "nixport": false\n}\n' > "$g/config/gport-build-flags.json"
# Python: libpython and the standard library without what the launch never imports (tests, IDLE,
# Tk, turtle, pip bootstrap, docs, the build configuration).
cp -f "$prefix/lib/libpython$pyver.so" "$g/python/lib/"
cp -R "$prefix/lib/python$pyver" "$g/python/lib/"
std=$g/python/lib/python$pyver
rm -rf "$std/test" "$std/idlelib" "$std/tkinter" "$std/turtledemo" "$std/ensurepip" "$std/pydoc_data" \
    "$std/lib2to3" "$std/venv" "$std/sqlite3" "$std/curses" "$std/_pyrepl" "$std/site-packages" \
    "$std"/config-* "$std/turtle.py" "$std/__phello__"
find "$std" -name __pycache__ -prune -exec rm -r {} +
find "$std" -type d -name tests -prune -exec rm -r {} +
# Extension modules that need libraries the payload does not ship (OpenSSL, SQLite, Tk, curses):
# hashlib falls back to its built-in algorithms.
rm -f "$std"/lib-dynload/_ssl.* "$std"/lib-dynload/_hashlib.* "$std"/lib-dynload/_sqlite3.* \
    "$std"/lib-dynload/_tkinter.* "$std"/lib-dynload/_curses*.* 2>/dev/null || true
cp -f tools/android/runtime/runtime-manifest.bionic.json "$tree/runtime-manifest.json"

mkdir -p "$(dirname "$archive")"
tar --sort=name --mtime='2026-01-01 00:00Z' --owner=0 --group=0 --numeric-owner \
    -czf "$archive" -C "$tree" gow3port home runtime-manifest.json
sha=$(sha256sum "$archive" | cut -d' ' -f1)
for assets in out/android-release/assets out/android-debug/assets; do
    mkdir -p "$assets"
    cp -f "$archive" "$assets/runtime.payload"
    printf '%s\n' "$sha" > "$assets/runtime.sha256"
done
echo "Runtime payload: $archive ($(du -h "$archive" | cut -f1), sha256 $sha)"

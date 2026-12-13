# Handoff: continuing the S25 Ultra work on a local machine

For a Claude Code session on the owner's Arch Linux machine (with `adb` and the phone attached),
picking up from the cloud session that produced v9–v20 on branch `claude/s25-deep-review`.

Read first: `docs/android/standalone-apk.md` (build and settings) and
`docs/android/deep-review.md` (all findings so far).

## State

- Branch: `claude/s25-deep-review`; the latest APK built is **3.0.0-bionic-v20**
  (`android-launcher/app/build.gradle.kts`). Bump `versionName`/`versionCode` for each build so
  it installs as an update.
- The phone runs v20 (or v19). App id `com.spartanport.android`.
- **Signing key:** the cloud builds were signed with a generated development key. Put that same
  keystore (sent to the owner as `gow3-signing.keystore`) at
  `.local-deps/android/gow3.keystore` before building, or Android refuses the update and the app
  must be uninstalled, which deletes its data (saves too). Never commit the keystore.

## Build (what worked in the cloud container)

```bash
# once
bash tools/android/build_bionic_deps.sh
# every build: the S25 Ultra build only (Snapdragon 8 Elite), as the owner asked
SPARTAN_LTO=ON SPARTAN_CPU_TUNE=oryon-1 bash tools/android/build_bionic.sh
GOW3_BUILD_TOOLS=35.0.0 bash tools/android/apk/build_release_apk.sh   # -> out/release/*.apk
# app unit tests (2 known failures: GamePrefsTest perf hud default; RuntimeInstallerTest
# exec bit, which only fails when run as root)
(cd android-launcher && ./gradlew :app:testDebugUnitTest)
```

Environment the cloud build used (adapt the paths): `SPARTAN_NDK` (NDK r29, 29.0.14206865),
`ANDROID_HOME`, `JAVA_HOME` (17), `SPARTAN_ARM64_HEADERS` (a prefix with Boost 1.87 headers and
tsl-robin-map; the system Boost 1.83 did not work with the NDK's libc++),
`SPARTAN_BOOST_DIR`/`SPARTAN_BOOST_HEADERS_DIR`, `SPARTAN_JOBS`.

After a build, the FSR SDK submodule (`gpu/third_party/fsr-vulkan`) has the repo's patches applied
to its files: `git -C gpu/third_party/fsr-vulkan checkout -- .`; never commit the submodule pointer.

## Phone loop with adb

```bash
adb install -r out/release/SpartanPort-android-<version>.apk
# game log while playing (the app writes it here)
adb shell run-as com.spartanport.android cat files/gow3data/logs/android-game.log   # needs a debuggable build
adb logcat -v threadtime | grep -iE "gow3|spartan|DEBUG|libc"
```

The release APK is not debuggable, so `run-as` fails: use the app's log export (About → Logs),
or add `android:debuggable`/`profileable` to a test build. For CPU profiling, `simpleperf` needs
`<profileable android:shell="true"/>` in the manifest (API 29+).

## GPU profile at 1080p/120 (v17, ~15.3 ms GPU per frame)

| Item | ms/frame | Status |
|---|---|---|
| Main scene pass | 3.4 | the game |
| Display FSR/RCAS pass | 1.13 | v18: 1:1 EASU removed; the owner keeps sharpening off |
| Light probe dispatches (`dc647184`, ~14/frame + readbacks) | 1.1 | v20: CPU path, switch `cpu_light_probes`, **needs the owner's test** |
| Copy shader `ccdebd80` (texture pool / frame rows) | 0.72 | real work: sources change every copy |
| Display post-process pass | 0.46 | candidate: merge with the copy to the display buffer |
| Present queue copy to the display buffer | 0.36 | |
| Alias copy R8G8B8A8Uint 1920x1079 -> Unorm 1920x1080 | 0.27 | next: one image viewed in both formats |

FPS at the owner's test spot (1080p/120, GPU profiling on): ~80 at the start of this work, ~90 on
v15, 89–93 with sharpening off.

## Next steps

1. v20 test: CPU light probes on/off (live, in-game menu → Image → Lighting): lighting must look
   the same. The log's `GPU diag` lines say whether any draw samples the probe images
   ("images written N, of them sampled later by the GPU M"): if M > 0, the CPU path must also
   upload the result to the GPU image (`vk_light_probe_hle.cpp`).
2. Alias copy: the game writes rows of the frame as R8G8B8A8Uint (1920x1079) and reads them as
   Unorm 1920x1080 (`TextureCache::ResolveOverlap`, `SynchronizeAlias`).
3. Display path: post-process straight into the display buffer (one full-screen pass less).
4. CPU: function-level profile (simpleperf with a profileable build), then PGO
   (`SPARTAN_PGO=generate` / `use`, see standalone-apk.md).

# Standalone Android APK (3.0 runtime)

The APK runs the same 3.0 engine as the desktop and nixport builds: FEXCore for the game's
x86-64 code, the shadPS4-based GPU library on Vulkan (Turnip or the phone's own driver), and
3.0's own `run.py` to prepare the game (patches, mods, pause menu), run by a Python bundled in
the APK.

## Build

```bash
bash tools/android/build_bionic_deps.sh        # once: NDK r29 third-party libraries
bash tools/android/build_bionic.sh             # engine: out/bionic
bash tools/android/apk/build_release_apk.sh    # payload + signed APK: out/release/
```

`build_bionic.sh` options (environment):

| Variable | Default | Effect |
|---|---|---|
| `SPARTAN_LTO` | `ON` | ThinLTO for libgportgpu.so |
| `SPARTAN_CPU_TUNE` | unset (`-march=armv8.2-a`) | `-mcpu=` for every native library. `oryon-1` = Snapdragon 8 Elite (Galaxy S25 series): **that build crashes on other phones** |
| `SPARTAN_PGO` / `SPARTAN_PGO_DIR` | `off` | `generate`: instrumented build; `use`: build with a profile (see below) |

Without a signing key in `GOW3_KEYSTORE*`, the APK is signed with a local development key.
The app id is `com.spartanport.android` ("SpartanPort"): it installs beside the 2.x
"God of War III" app (`com.gow3.android.bionic`) and never replaces it. The two keep separate
data, so saves made in the old app stay there: export them there and import them here
(About → Saves) to carry them over.

## Settings that matter for speed

In the app: Settings → Performance.

| Setting (gow3.ini key) | Default | What it does |
|---|---|---|
| Render resolution (`render_resolution`) | 720p | The game's own render size (a resolution patch). The largest single cost on the GPU |
| Frame rate limit / engine FPS | 60 / 60 | 120 needs the 120 FPS patch (engine FPS 120) |
| Strict x86 memory ordering (`fex_tso`) | off | On = FEX orders every memory access as x86 does: safer, clearly slower |
| Early frame hand-off (`ahb_early_export`) | off | On = no CPU wait for the GPU before each frame goes to the screen. Experimental |

Not in the UI: the in-game menu (R3+L2) keeps 3.0's graphics options (shadows, motion blur,
bloom, sharpening, readbacks). `deferred_readback` stays off on Adreno 830: it caused Vulkan
device loss there.

## Measuring (A/B)

1. Turn on the performance HUD (in-game drawer) and pick one repeatable place (the first
   Poseidon fight, or standing still at a save point looking the same way).
2. Change one setting, restart the game, wait 30 s for shaders to settle, note average FPS and
   the frame time spread. Change it back and repeat once.
3. Send back: the numbers, and the log export (About → Logs → Export) from each run.

Worth testing first, in this order: `ahb_early_export` on/off, render resolution 720p vs 900p vs
1080p, then (only if something crashes) `fex_tso`.

## Profile-guided optimization (PGO)

A build tuned with counters from real gameplay. It speeds up the CPU side of the GPU library (shader translation, command recording); how much depends on the scene, so measure it as above:

1. Build and install the instrumented APK:
   `SPARTAN_PGO=generate SPARTAN_LTO=OFF bash tools/android/build_bionic.sh` then
   `bash tools/android/apk/build_release_apk.sh`. It runs noticeably slower: that is expected.
2. Play 10–15 minutes covering menus, a cutscene, a fight and a walk through a large area.
   The counters are written every 30 s into `logs/pgo/`.
3. About → Logs → Export, and send the zip.
4. On the build machine: `llvm-profdata merge -o pgo/default.profdata logs/pgo/*.profraw`,
   then build with `SPARTAN_PGO=use SPARTAN_PGO_DIR=$PWD/pgo` (plus LTO and the CPU tune).

# OpenXR Vulkan Multiview MSAA Test

## Project Purpose

Benchmarking app for standalone VR headsets that tests GPU rendering optimizations:
multiview, MSAA strategies (explicit vs MSRTSS), foveated rendering,
depth submission, 120Hz, and Application SpaceWarp — all in a single
C++ codebase with A/B profiling.

## Build & Deploy

```bash
cd Projects/Android
./gradlew clean && rm -rf .cxx build
./gradlew assembleDebug -PMSAA_MODE=2   # 0=none, 1=explicit 4x, 2=MSRTSS (default)
quest-dev deploy build/outputs/apk/debug/VulkanMultiviewMsaa-debug.apk
```

**ALWAYS use `quest-dev deploy`** — never raw `adb install` + `am start`. The daemon
keeps the Quest awake, disables guardian/sleep dialogs, and suppresses OS interstitials
that block app launches.

## Benchmark Variants

```bash
./gradlew assembleDebug -PMSAA_MODE=0                          # No MSAA
./gradlew assembleDebug -PMSAA_MODE=1                          # Explicit 4x (transient+lazy)
./gradlew assembleDebug -PMSAA_MODE=2                          # MSRTSS 4x (default)
./gradlew assembleDebug -PMSAA_MODE=2 -PUSE_FOVEATION=1       # + foveation
./gradlew assembleDebug -PMSAA_MODE=2 -PUSE_SPACEWARP=1       # + spacewarp
```

Run all combinations: `./benchmark.sh` (results in `benchmark_results/`).

## Structure

```
Src/main.cpp                # Single-file app: OpenXR + Vulkan + multiview + MSAA
Src/shaders/                # GLSL shaders + pre-compiled SPIR-V C headers
Src/tinyobjloader/          # Vendored OBJ loader
assets/                     # OBJ scene models (packaged into APK)
CMakeLists.txt              # Native build
Projects/Android/           # Gradle build (Meta OpenXR SDK pattern)
  build.gradle              # AGP 8.1.4, NDK r26d, prefab OpenXR loader
  AndroidManifest.xml       # NativeActivity + VR intent categories
java/                       # Minimal NativeActivity Java wrapper
res/                        # Android resources
docs/                       # Per-optimization detail pages
benchmark_results/          # Captured performance data
```

## Key Details

- Package: `com.meta.xr.msrtss`
- NDK: r26d (26.3.11579264), minSdk 29 (Vulkan 1.1)
- OpenXR loader: `org.khronos.openxr:openxr_loader_for_android:1.1.53` (prefab)
- Shaders compiled to SPIR-V and embedded as C arrays (no runtime file loading)
- Vulkan headers MUST be included before `openxr_platform.h`

## Shader Recompilation

```bash
cd Src/shaders
for s in tri tri_mv tri_noview; do
  [ -f ${s}.vert ] && glslangValidator --target-env vulkan1.1 -V ${s}.vert -o ${s}.vert.spv && xxd -i ${s}.vert.spv > ${s}_vert_spv.h
  [ -f ${s}.frag ] && glslangValidator --target-env vulkan1.1 -V ${s}.frag -o ${s}.frag.spv && xxd -i ${s}.frag.spv > ${s}_frag_spv.h
done
```

# OpenXR Vulkan Rendering Optimization Lab

A C++ benchmarking app for standalone VR headsets that tests every GPU-level
rendering optimization available on the platform — multiview, MSAA strategies,
foveated rendering, depth submission, Application SpaceWarp — all in one
codebase with A/B profiling. Tested on Quest 3 (Adreno 740).

## Credits

- **Build system** adapted from [Meta OpenXR SDK](https://github.com/meta-quest/Meta-OpenXR-SDK)
  samples (Gradle + CMake + NativeActivity pattern)
- **OBJ scene models** (Ruins, Car, Beetle, Bike, Logo) from
  [openxr-vulkan-example](https://github.com/janhsimon/openxr-vulkan-example)
  by Jan Hsimon
- **Foveation implementation** referenced from [Godot Engine](https://github.com/godotengine/godot)
  ([PR #99768](https://github.com/godotengine/godot/pull/99768),
  [PR #112994](https://github.com/godotengine/godot/pull/112994) by dsnopek)
- **tinyobjloader** for OBJ loading

---

## Optimizations Tested

### 1. Multiview Stereo Rendering

Instead of drawing the whole scene once for your left eye, then again
for your right eye (2 full render passes), multiview draws it once and the GPU
automatically sends it to both eyes. Cuts draw calls in half.

**Result:** Baseline — all tests use multiview. Non-multiview comparison not yet
benchmarked (requires separate swapchains per eye and a non-multiview shader).

[Full details →](docs/MULTIVIEW.md)

---

### 2. MSAA: Explicit vs MSRTSS

Anti-aliasing smooths jagged edges. The normal way (explicit MSAA)
creates big temporary textures to do this. MSRTSS
(`VK_EXT_multisampled_render_to_single_sampled`) lets the GPU do the same thing
using only its fast on-chip memory — no big textures needed. Same quality, simpler
code.

**Result:** On our 843K vertex test scene, both perform within ~1% of each other
when depth is submitted. MSRTSS's smaller GMEM footprint (2 attachments vs 4) may
show larger gains on heavier scenes. MSRTSS wins on code simplicity: no resolve
management, depth submission is free.

| Metric | No MSAA | Explicit 4x | MSRTSS 4x |
|--------|---------|-------------|-----------|
| GPU (72Hz) | 3.21 ms | 5.92 ms | 5.84 ms |
| GPU (120Hz) | 3.98 ms | 7.34 ms | 7.32 ms |
| Attachments | 2 | 4 | 2 |

**Key finding:** MSRTSS requires `XR_META_vulkan_swapchain_create_info` to pass
`VK_IMAGE_CREATE_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_BIT_EXT` to swapchain images.
Without this, framebuffer creation crashes.

[Full details →](docs/MSRTSS.md)

---

### 3. Transient + Lazy-Allocated MSAA Images

On mobile GPUs, MSAA data naturally lives in fast tile memory during
rendering. By marking the MSAA images as "transient" and "lazily allocated," you
tell the driver to never actually allocate real memory for them — the data stays
in tile SRAM and gets resolved on the fly. Zero VRAM cost for MSAA.

**Result:** Memory for MSAA color+depth drops from ~94MB to near zero. No
performance difference — the GPU was already keeping the data on-tile.

[Full details →](docs/TRANSIENT_MSAA.md)

---

### 4. Depth Submission (`XR_KHR_composition_layer_depth`)

Normally if your app is late rendering a frame, the compositor can only
rotate the image to match your head movement. By giving the compositor your depth
buffer too, it can do parallax-correct reprojection — shifting nearby objects more
than distant ones. Reduces swim/wobble on missed frames.

**Result:** Adds ~0.3ms StoreDepth cost but enables positional timewarp. For
explicit MSAA, inline depth resolve via `VkSubpassDescriptionDepthStencilResolve`
avoids a separate resolve pass. For MSRTSS, depth is already single-sampled — zero
extra cost.

| Mode | Without depth | With depth |
|------|--------------|------------|
| Explicit 4x | 2.24 ms | 3.01 ms |
| MSRTSS 4x | 3.00 ms | 2.99 ms |

**Key finding:** With depth submission, MSRTSS and explicit MSAA perform
identically. The previous 0.76ms gap was because MSRTSS stored depth while
explicit didn't.

[Full details →](docs/DEPTH_SUBMISSION.md)

---

### 5. Foveated Rendering (`VK_EXT_fragment_density_map`)

Your eyes can only see detail in the center of your vision. Foveated
rendering tells the GPU to shade fewer pixels at the edges of the screen where you
can't see detail anyway. Uses a small "density map" texture that controls how many
pixels the GPU actually shades in each region.

**Result:** GPU utilization dropped from 82% to 56% (26 percentage point
reduction). Visually imperceptible with smooth radial gradient density map.

| Metric | Without FDM | With FDM |
|--------|-------------|----------|
| GPU Utilization | 82% | 56% |
| App GPU | ~14.3 ms | ~11-13 ms |

**Key finding:** Quest 3 runtime does NOT provide fragment density map VkImages
via `XrSwapchainImageFoveationVulkanFB` (returns null). We generate our own FDM
manually: R8G8_UNORM at 1/32 resolution, smooth radial gradient, per-eye
nose-ward offset. This works and the GPU actually shades fewer fragments.

[Full details →](docs/FOVEATION.md)

---

### 6. 120Hz Refresh Rate (`XR_FB_display_refresh_rate`)

The headset can refresh the display 120 times per second instead of the
default 72. Smoother head tracking and less motion blur, but your app has to render
faster — 8.3ms per frame budget instead of 13.9ms.

**Result:** All modes hit 120/120 FPS on the base scene (843K vertices). The
stress test (native resolution + 9x instancing) drops to 40 FPS, which is the
baseline for testing other optimizations.

[Full details →](docs/REFRESH_RATE.md)

---

### 7. Application SpaceWarp (`XR_FB_space_warp`)

Your app renders at half the framerate (e.g. 60 FPS) and also outputs
"motion vectors" showing which direction each pixel moved. The Quest compositor
uses these to synthesize the missing frames, so the user still sees 120 FPS. Up to
70% additional compute headroom.

**Result:** Working. Compositor detects spacewarp submission (`ShrpR=0.500`),
synthesizing 50% of frames. Display maintains 120Hz while the app renders at a
reduced rate. Motion vector pass runs at runtime-recommended resolution (420x440,
roughly 1/4 of the eye buffer) with no MSAA — dramatically cheaper than the main
pass.

30 animated helix spheres provide real per-object motion for testing MV quality.

**Key finding:** Both `XR_FB_space_warp` (Meta, v2) and `XR_EXT_frame_synthesis`
(Khronos, v1) are available on Quest 3 with latest firmware. Implementation uses
the FB extension.

[Full details →](docs/SPACEWARP.md)

---

## Test Scene

843K vertices from [openxr-vulkan-example](https://github.com/janhsimon/openxr-vulkan-example)
(Ruins, Car, Beetle, Bike, Logo), instanced in a 3x3 grid = 63 draw calls,
~7.6M vertices drawn. Plus 30 animated helix spheres (procedural icosphere,
rainbow HSV colors, wall-clock animation) for motion vector testing = 93 total
draw calls. Native Quest 3 resolution (2064x2208 per eye), 120Hz.

## Device

- Quest 3 (Adreno 740, Vulkan 1.3.0)
- Firmware: UP1A.231005.007.A1

## Prerequisites (Debian/Ubuntu + mise)

### System packages

```bash
sudo apt install openjdk-21-jdk glslang-tools xxd adb
```

### Android SDK + NDK

```bash
# Install Android command-line tools
mise use android-sdk@latest

# Or manually download:
#   SDK: https://developer.android.com/studio#command-line-tools-only
#   NDK: https://developer.android.com/ndk/downloads (r26d)

# Install required SDK components
sdkmanager "build-tools;34.0.0" "platforms;android-32"
```

### local.properties

Create `Projects/Android/local.properties` pointing to your SDK and NDK:

```properties
sdk.dir=/path/to/android-sdk
ndk.dir=/path/to/android-ndk-r26d
```

The NDK version must be **r26d** (`26.3.11579264`) — this is pinned in `build.gradle`.

### Versions used

| Tool | Version |
|------|---------|
| JDK | OpenJDK 21 |
| Gradle | 8.5 (via wrapper) |
| AGP | 8.1.4 |
| NDK | r26d (26.3.11579264) |
| compileSdk | 32 |
| minSdk | 29 |
| glslangValidator | 15.2.0 |
| OpenXR loader | 1.1.53 (Maven prefab, fetched by Gradle) |

## Build

```bash
cd Projects/Android
./gradlew clean && rm -rf .cxx build
./gradlew assembleDebug \
  -PMSAA_MODE=2 \           # 0=none, 1=explicit 4x, 2=MSRTSS
  -PUSE_FOVEATION=1 \       # 0=off, 1=fragment density map
  -PUSE_SPACEWARP=0          # 0=off, 1=motion vectors + ASW
```

### Deploy to Quest

```bash
adb connect <quest-ip>:5555
adb install -r build/outputs/apk/debug/VulkanMultiviewMsaa-debug.apk
```

Or with [quest-dev](https://github.com/myers/quest-dev) (recommended — keeps Quest
awake, captures logcat, detects crashes):

```bash
quest-dev deploy build/outputs/apk/debug/VulkanMultiviewMsaa-debug.apk
```

### Recompile shaders (only if you edit .vert/.frag)

```bash
cd Src/shaders
for s in tri tri_mv tri_noview; do
  [ -f ${s}.vert ] && glslangValidator --target-env vulkan1.1 -V ${s}.vert -o ${s}.vert.spv && xxd -i ${s}.vert.spv > ${s}_vert_spv.h
  [ -f ${s}.frag ] && glslangValidator --target-env vulkan1.1 -V ${s}.frag -o ${s}.frag.spv && xxd -i ${s}.frag.spv > ${s}_frag_spv.h
done
```

### Benchmark suite

Runs all variant combinations (MSAA modes x foveation x spacewarp), captures
GPU traces, VrApi timing, and memory stats:

```bash
./benchmark.sh
# Results saved to benchmark_results/
```

## Architecture

Single-file C++ app (`Src/main.cpp`) with minimal dependencies:

- **Build**: Gradle + CMake (Meta OpenXR SDK pattern)
- **OpenXR loader**: Maven prefab (`org.khronos.openxr:openxr_loader_for_android:1.1.53`)
- **Graphics**: Vulkan 1.1+, multiview, push constants for per-model world matrices
- **Shaders**: SPIR-V compiled offline, embedded as C header arrays
- **Scene**: OBJ models from Android assets via tinyobjloader
- **No GLFW, no GLM, no desktop window** — standalone VR NativeActivity

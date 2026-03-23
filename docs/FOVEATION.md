# Foveated Rendering (`VK_EXT_fragment_density_map`)

## How It Works

A small "density map" texture (render resolution / 32, e.g. 65x69 for 2064x2208)
controls how many pixels the GPU shades in each region. Full density (1.0) at the
center where your eyes focus, reduced density (0.25) at the edges where the lens
already blurs your peripheral vision. The GPU skips fragment shading work in
low-density regions.

## Implementation

### Compositor-Level Foveation (works but no app GPU savings)

- Enable `XR_FB_foveation` + `XR_FB_foveation_configuration`
- Create foveation profile at HIGH level
- Apply to swapchain via `xrUpdateSwapchainFB`
- VrApi reports `Fov=3` but app GPU time unchanged

### App-Level Foveation via Manual FDM (WORKING)

Quest 3 runtime returns null `VkImage` from `XrSwapchainImageFoveationVulkanFB`.
We generate our own fragment density map:

```cpp
// Create FDM: R8G8_UNORM, 1/32 resolution, LINEAR tiling
VkImageCreateInfo fdmCI{};
fdmCI.format = VK_FORMAT_R8G8_UNORM;
fdmCI.extent = {(W + 31) / 32, (H + 31) / 32, 1};
fdmCI.arrayLayers = eyeCount;
fdmCI.usage = VK_IMAGE_USAGE_FRAGMENT_DENSITY_MAP_BIT_EXT;

// Fill with smooth radial gradient, per-eye nose-ward offset
float eyeOffsetX = (layer == 0) ? 0.1f : -0.1f;  // left eye right, right eye left
float dist = sqrt(fx*fx + fy*fy);
float density = fmax(0.25f, 1.0f - dist * 0.75f);

// Attach to render pass via VkRenderPassFragmentDensityMapCreateInfoEXT
// Transition to VK_IMAGE_LAYOUT_FRAGMENT_DENSITY_MAP_OPTIMAL_EXT
```

### Render Pass Changes

FDM added as the last attachment in all 3 MSAA mode render passes:
- MSRTSS: 2→3 attachments
- No MSAA: 2→3 attachments
- Explicit MSAA: 4→5 attachments

## Benchmark Results

### Stress test (native res 2064x2208, 9x instancing, 120Hz, MSRTSS)

| Metric | Without FDM | With FDM |
|--------|-------------|----------|
| GPU Utilization | 82% | 56% |
| App GPU | ~14.3 ms | ~11-13 ms |
| Visible quality loss | — | Imperceptible |

**26 percentage point GPU utilization reduction** with smooth radial gradient FDM.

## Key Findings

1. **Quest runtime returns null FDM VkImages** via `XrSwapchainImageFoveationVulkanFB`
   on current firmware. Godot's [PR #99768](https://github.com/godotengine/godot/pull/99768)
   gets valid images — may be firmware-dependent.

2. **Manual FDM generation works** — create your own R8G8_UNORM texture with a
   radial density gradient. The GPU honors it and actually shades fewer fragments.

3. **Compositor-level foveation (`Fov=3`) does not reduce app GPU time** — it only
   affects the compositor's resampling/distortion pass.

4. **`SCALED_BIN` flag is GLES-only** — on Vulkan you must use `FRAGMENT_DENSITY_MAP`.

5. **`VK_IMAGE_CREATE_FRAGMENT_DENSITY_MAP_OFFSET_BIT_QCOM` is only for eye-tracked
   foveation** (dynamic offset), not basic FFR.

## References

- [VK_EXT_fragment_density_map spec](https://registry.khronos.org/vulkan/specs/latest/man/html/VK_EXT_fragment_density_map.html)
- [Meta FFR documentation](https://developers.meta.com/horizon/documentation/native/android/os-fixed-foveated-rendering/)
- [Qualcomm FDM blog](https://www.qualcomm.com/developer/blog/2022/08/improving-foveated-rendering-fragment-density-map-offset-extension-vulkan)
- [Godot PR #99768](https://github.com/godotengine/godot/pull/99768) — XR_FB_foveation_vulkan integration
- [Godot PR #99551](https://github.com/godotengine/godot/pull/99551) — Manual FDM generation
- [Godot PR #112994](https://github.com/godotengine/godot/pull/112994) — Quest 3 FDM fixes
- [Godot FDM tracker](https://github.com/godotengine/godot/issues/102780)

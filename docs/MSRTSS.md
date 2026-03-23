# MSAA: Explicit vs MSRTSS

## How MSRTSS Works

`VK_EXT_multisampled_render_to_single_sampled` (MSRTSS) lets the GPU perform MSAA
entirely in tile SRAM. All attachments remain single-sampled VkImages. The driver
creates multisampled storage only in tile memory, replicates loaded pixel data into
N samples at load time, and auto-resolves back to the single-sampled attachment at
store time. No VRAM allocated for multisampled data.

## How Explicit MSAA Works

Traditional approach: create separate `VK_SAMPLE_COUNT_4_BIT` images for color and
depth (marked transient with lazy allocation for zero VRAM), plus single-sampled
resolve targets. The render pass resolves MSAA → single-sampled on `vkCmdEndRenderPass`.

## Integration Requirements (MSRTSS + OpenXR)

1. Enable `XR_META_vulkan_swapchain_create_info` OpenXR extension
2. Chain `XrVulkanSwapchainCreateInfoMETA` with `additionalCreateFlags =
   VK_IMAGE_CREATE_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_BIT_EXT` into both
   color AND depth swapchain creation
3. Use `VkRenderPassCreateInfo2` with `VkMultisampledRenderToSingleSampledInfoEXT`
   chained into subpass pNext
4. Pipeline `rasterizationSamples` must match MSRTSS `rasterizationSamples` (4x)
5. Load `vkCreateRenderPass2` dynamically (NDK Vulkan 1.1 stubs don't export it;
   Quest 3 has Vulkan 1.3)

**Without step 2, framebuffer creation crashes** — the Vulkan spec requires the
MSRTSS flag on all single-sampled images used in an MSRTSS render pass.

## Benchmark Results

### 72Hz, 843K vertices, depth submission enabled

| Stage | No MSAA | Explicit 4x | MSRTSS 4x |
|-------|---------|-------------|-----------|
| Mode | HwBinning | HwBinning | HwBinning |
| Bins | 16 @ 864x224 | 63 @ 192x256 | 63 @ 192x256 |
| Binning | 1.42 ms | 1.76 ms | 1.75 ms |
| Render | 1.17 ms | 2.35 ms | 2.30 ms |
| StoreColor | 0.31 ms | 0.63 ms | 0.58 ms |
| StoreDepth | 0.09 ms | 0.34 ms | 0.37 ms |
| **Total** | **3.21 ms** | **5.92 ms** | **5.84 ms** |

### 120Hz, same scene

| Metric | No MSAA | Explicit 4x | MSRTSS 4x |
|--------|---------|-------------|-----------|
| FPS | 120/120 | 120/120 | 120/120 |
| App GPU | 2.95 ms | 4.41 ms | 4.44 ms |
| GPU % | 50% | 68% | 69% |

## Key Finding

With depth submission enabled, **MSRTSS and explicit MSAA perform identically**.
MSRTSS's advantage is architectural:
- 2 framebuffer attachments instead of 4
- No separate MSAA image allocation
- No resolve attachment management
- Depth naturally single-sampled (ready for compositor submission)

## Confirmed On

- Quest 3, Adreno 740, Vulkan 1.3.0
- First known public demonstration of MSRTSS + multiview + OpenXR

## References

- [VK_EXT_multisampled_render_to_single_sampled spec](https://registry.khronos.org/vulkan/specs/latest/man/html/VK_EXT_multisampled_render_to_single_sampled.html)
- [Extension proposal](https://github.com/KhronosGroup/Vulkan-Docs/blob/main/proposals/VK_EXT_multisampled_render_to_single_sampled.adoc)
- [Android NDK reference implementation](https://github.com/android/ndk-samples/pull/995)
- [Shahbaz Youssefi's tutorial](https://medium.com/androiddevelopers/multisampled-anti-aliasing-for-almost-free-on-tile-based-rendering-hardware-21794c479cb9)
- [Meta's traditional MSAA guide](https://developers.meta.com/horizon/documentation/native/android/mobile-msaa-analysis/)

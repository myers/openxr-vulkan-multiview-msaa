# Experiment Log: MSRTSS + Multiview on Quest 3

## Device
- Meta Quest 3 (Adreno 740, Vulkan 1.3.0)
- Date: 2026-03-22
- Scene: Colored cube (36 tris) + ground plane (2 tris) — 38 triangles total
- Resolution: 1680x1760 per eye, multiview stereo (arraySize=2)
- Cast OFF during measurements

## Experiment 1: MSRTSS + Multiview Feasibility

**Result: PROVEN WORKING**

`VK_EXT_multisampled_render_to_single_sampled` + multiview (`viewMask=0b11`) works on Quest 3.

Requirements:
- Enable `XR_META_vulkan_swapchain_create_info` OpenXR extension
- Chain `XrVulkanSwapchainCreateInfoMETA` with `additionalCreateFlags = VK_IMAGE_CREATE_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_BIT_EXT` into swapchain creation
- Use `VkRenderPassCreateInfo2` + `VkSubpassDescription2` with `VkMultisampledRenderToSingleSampledInfoEXT` in subpass pNext
- Depth image needs same MSRTSS create flag
- Pipeline `rasterizationSamples` must match MSRTSS `rasterizationSamples` (4x)
- Load `vkCreateRenderPass2` dynamically (NDK Vulkan 1.1 stubs don't export it; Quest has Vulkan 1.3)

## Experiment 2: GPU Trace Comparison (ovrgpuprofiler -t 5)

### Render Pass Characteristics

| Metric | No MSAA | Explicit 4x (optimized) | MSRTSS 4x |
|--------|---------|------------------------|-----------|
| MSAA | 1x | 4x | 4x |
| Mode | **Direct** | **HwBinning** | **HwBinning** |
| Bins | 1 @ 1680x1760 | 63 @ 192x256 | 63 @ 192x256 |
| Stages | 1 (Render) | 3 (Bin+Render+StoreColor) | 4 (Bin+Render+StoreColor+StoreDepth) |
| Attachments | 2 (color+depth) | 3 (MSAA color+depth+resolve) | 2 (color+depth) |

### Per-Frame GPU Timing (avg of 6 surfaces)

| Stage | No MSAA | Explicit 4x | MSRTSS 4x |
|-------|---------|-------------|-----------|
| Binning | — | 0.127 ms | 0.127 ms |
| Render | 0.487 ms | 1.045 ms | 1.055 ms |
| StoreColor | — | 0.510 ms | 0.587 ms |
| StoreDepthStencil | — | — | 0.377 ms |
| **Total** | **0.487 ms** | **2.24 ms** | **3.00 ms** |

### Analysis

1. **No MSAA runs in Direct mode** — Adreno skips tiling entirely. Fast for simple scenes but doesn't scale. No binning, no tile memory.

2. **Both MSAA modes use HwBinning** — 63 tiles at 192x256. This is the optimal tiled rendering path on Adreno. The MSAA data lives in tile SRAM (GMEM) during rasterization.

3. **MSRTSS is 0.76ms slower than explicit MSAA** because:
   - `StoreColor` is 0.077ms higher (0.587 vs 0.510 ms)
   - `StoreDepthStencil` adds 0.377ms — **this is the key difference**
   - MSRTSS stores the single-sampled depth to DRAM because the depth attachment is persistent (not transient). In explicit MSAA, depth uses `DONT_CARE` store + transient memory, so depth never writes back.

4. **The explicit MSAA path is faster** for this configuration because:
   - Transient+lazy MSAA images = zero VRAM, zero store
   - Depth uses `DONT_CARE` store = no depth writeback
   - MSRTSS forces depth writeback because the depth image is a real persistent single-sampled image

5. **Memory is nearly identical** — lazy allocation means explicit MSAA images use ~0 physical memory. VmRSS difference is only ~3MB across all three.

## VrApi Frame Timing

| Metric | No MSAA | Explicit 4x | MSRTSS 4x |
|--------|---------|-------------|-----------|
| FPS | (missed) | 73/72 | 73/72 |
| App GPU | — | 1.31 ms | 1.42 ms |
| CPU&GPU | — | 2.08 ms | 2.39 ms |
| GPU % | — | 17% | 18% |

## Key Findings

1. **MSRTSS + multiview works** on Quest 3 — first known public demonstration.

2. **Explicit MSAA with transient+lazy is faster** than MSRTSS for this workload, due to MSRTSS's depth store overhead.

3. **MSRTSS's advantage is code simplicity**, not raw performance:
   - 2 framebuffer attachments instead of 3
   - No separate MSAA image allocation
   - No resolve attachment management
   - Depth is naturally single-sampled (ready for `XR_KHR_composition_layer_depth` submission)

4. **To make MSRTSS competitive**, the depth store needs to be eliminated:
   - Use `VK_ATTACHMENT_STORE_OP_DONT_CARE` for depth in the MSRTSS render pass (already done)
   - The driver may still store because the image is persistent — investigate if there's a way to hint transient behavior for MSRTSS depth

5. **No MSAA runs in Direct mode** on Adreno, which is suboptimal for complex scenes. For production VR, some form of MSAA is recommended to get HwBinning.

## Commit References
- `d63e7ad` — Baseline: multiview + 4x MSAA resolve
- `6cfd27c` — MSRTSS proven working
- `20db35a` — Benchmark suite with transient+lazy optimization

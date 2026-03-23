# Depth Submission (`XR_KHR_composition_layer_depth`)

## How It Works

Submits a depth buffer to the OpenXR compositor alongside the color image. The
compositor uses it for:

1. **Positional timewarp** — when a frame is late, the compositor reprojects it
   using depth for parallax-correct warping (nearby objects shift more than distant
   ones). Reduces swim/wobble on missed frames.
2. **Depth-based composition** — passthrough and multiple layers use depth for
   correct occlusion/blending.

## Implementation

- Create a separate depth swapchain (`VK_FORMAT_D32_SFLOAT`, `arraySize = eyeCount`)
- For MSRTSS/no-MSAA: render directly into depth swapchain image (it IS the depth attachment)
- For explicit MSAA: inline depth resolve via `VkSubpassDescriptionDepthStencilResolve`
  (resolve mode `VK_RESOLVE_MODE_SAMPLE_ZERO_BIT`) — 4th framebuffer attachment
- Chain `XrCompositionLayerDepthInfoKHR` into each `XrCompositionLayerProjectionView`
- Set `nearZ = 0.01f`, `farZ = 100.0f`, `minDepth = 0.0f`, `maxDepth = 1.0f`

## MSRTSS Advantage

With MSRTSS, the depth attachment is already single-sampled — ready for compositor
submission with zero extra work. Explicit MSAA requires either a separate depth
resolve pass or inline resolve via `VkSubpassDescriptionDepthStencilResolve`
(which requires `VkRenderPassCreateInfo2`).

## Benchmark Results

### Before depth submission (843K vertices, 72Hz)

| Stage | Explicit 4x | MSRTSS 4x |
|-------|-------------|-----------|
| Total | 2.24 ms | 3.00 ms |
| StoreDepth | — | 0.377 ms |
| **Delta** | | **+0.76 ms** |

### After depth submission (both store depth)

| Stage | Explicit 4x | MSRTSS 4x |
|-------|-------------|-----------|
| Total | 3.01 ms | 2.99 ms |
| **Delta** | | **tied** |

## Key Finding

The previous 0.76ms gap between MSRTSS and explicit MSAA was because MSRTSS stored
depth (needed for compositor) while explicit didn't. Once both store depth, costs
equalize. Depth submission is architecturally simpler with MSRTSS.

## References

- [XR_KHR_composition_layer_depth spec](https://registry.khronos.org/OpenXR/specs/1.0/man/html/XR_KHR_composition_layer_depth.html)
- [VK_KHR_depth_stencil_resolve spec](https://registry.khronos.org/vulkan/specs/latest/man/html/VK_KHR_depth_stencil_resolve.html)

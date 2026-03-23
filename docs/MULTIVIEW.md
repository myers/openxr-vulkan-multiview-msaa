# Multiview Stereo Rendering

## How It Works

Multiview uses `VkRenderPassMultiviewCreateInfo` with `viewMask = 0b11` to render
both eyes in a single render pass. The vertex shader uses `gl_ViewIndex` to select
the correct view-projection matrix per eye. The GPU broadcasts geometry processing
to both views simultaneously.

## Implementation

- Swapchain created with `arraySize = 2` (one layer per eye)
- Image views use `VK_IMAGE_VIEW_TYPE_2D_ARRAY` with `layerCount = 2`
- Framebuffer `layers = 1` (multiview handles layer selection via viewMask)
- Vertex shader: `gl_Position = viewProjection.matrices[gl_ViewIndex] * worldPos`
- Correlation mask `0b11` hints the GPU that both views are similar

## Results

All benchmarks in this project use multiview. It is the baseline, not a toggle.
Without multiview, the scene would need to be rendered in two separate passes
(one per eye), roughly doubling draw calls and GPU time.

## Vulkan Extensions

- `VK_KHR_multiview` (device feature)
- `VkRenderPassMultiviewCreateInfo` or `VkSubpassDescription2::viewMask`

## OpenXR Extensions

- `XR_KHR_vulkan_enable2` (Vulkan device/instance creation via OpenXR)

## References

- [OpenXR multiview tutorial](https://openxr-tutorial.com/linux/vulkan/6-next-steps.html)
- [VK_KHR_multiview spec](https://registry.khronos.org/vulkan/specs/latest/man/html/VK_KHR_multiview.html)

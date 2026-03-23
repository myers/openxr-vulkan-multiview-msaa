# Transient + Lazy-Allocated MSAA Images

## How It Works

On tile-based GPUs (Adreno on Quest), MSAA data naturally lives in tile SRAM during
rasterization. By creating MSAA images with:

- `VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT` — tells the driver the data is temporary
- `VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT` — driver skips physical memory allocation

The GPU knows the multisampled data never needs to leave tile SRAM. Combined with
`VK_ATTACHMENT_STORE_OP_DONT_CARE`, the MSAA data is never written to main memory.

## Implementation

```cpp
// Image creation
ci.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT;

// Memory allocation
VkMemoryPropertyFlags props = VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT |
                              VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
// Falls back to DEVICE_LOCAL if lazy not available

// Render pass
attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;  // MSAA color
attachments[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;  // MSAA depth
attachments[2].storeOp = VK_ATTACHMENT_STORE_OP_STORE;       // resolved color
```

## Results

Quest 3 confirms `LAZILY_ALLOCATED` memory type is available. Memory for MSAA 4x
at 1680x1760x2 (multiview) drops from ~94MB to near zero physical allocation.
No performance difference — the hardware was already keeping data on-tile.

```
Using LAZILY_ALLOCATED memory for transient image (1680x1760, 2 layers, 4x)
```

## References

- [Vulkan MSAA best practices for tile-based GPUs](https://docs.vulkan.org/samples/latest/samples/performance/msaa/README.html)
- [Meta: Vulkan for Mobile VR Rendering](https://developers.meta.com/horizon/blog/vulkan-for-mobile-vr-rendering/)

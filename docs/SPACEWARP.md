# Application SpaceWarp (`XR_FB_space_warp`)

## How It Works

The app renders at half framerate and provides "motion vectors" — per-pixel
clip-space velocity — plus a depth buffer for the motion vector pass. The Quest
compositor uses these to synthesize the missing frames via reprojection, maintaining
120Hz display while the app only renders 60 frames per second. Meta claims up to 70%
additional compute headroom.

The motion vector pass is dramatically cheaper than the main pass:
- No lighting, no textures, no MSAA
- Lower resolution (420x440 vs 2064x2208 — roughly 1/25 the pixels)
- Simplest possible shader: output `currentNDC - previousNDC`

## Implementation

### Extension Detection

Both extensions are available on Quest 3 (latest firmware):
- `XR_FB_space_warp` (v2) — Meta-specific, used in this implementation
- `XR_EXT_frame_synthesis` (v1) — Khronos standard (what Godot uses)

Recommended MV resolution queried via `XrSystemSpaceWarpPropertiesFB`:
```cpp
XrSystemSpaceWarpPropertiesFB spaceWarpProps{XR_TYPE_SYSTEM_SPACE_WARP_PROPERTIES_FB};
XrSystemProperties sysProps{XR_TYPE_SYSTEM_PROPERTIES};
sysProps.next = &spaceWarpProps;
xrGetSystemProperties(instance, systemId, &sysProps);
// Quest 3: 420x440
```

### Swapchains

| Swapchain | Format | Resolution | Usage |
|-----------|--------|------------|-------|
| MV color | `VK_FORMAT_R16G16B16A16_SFLOAT` | 420x440 | COLOR_ATTACHMENT + SAMPLED |
| MV depth | `VK_FORMAT_D24_UNORM_S8_UINT` | 420x440 | DEPTH_STENCIL_ATTACHMENT + SAMPLED |

Both created with `arraySize=eyeCount` for multiview.

### Motion Vector Shaders

**Vertex shader** (`tri_mv.vert`):
- Binding 0: current VP matrices (2x mat4, per eye)
- Binding 1: previous VP matrices (2x mat4, per eye)
- Push constants: current world matrix + previous world matrix (128 bytes = Vulkan minimum guarantee)
- Outputs both current and previous clip-space positions

**Fragment shader** (`tri_mv.frag`):
```glsl
outMotionVector = clipPos / clipPos.w - prevClipPos / prevClipPos.w;
```

### Render Pass

MV render pass is simple compared to the main pass:
- 2 attachments (RGBA16F color + D24S8 depth)
- Multiview (`viewMask=0b11`)
- No MSAA, no foveation
- Standard `VkRenderPassCreateInfo` (not CreateInfo2)

Both passes share the same command buffer (main render pass → MV render pass → submit).

### Per-Frame Flow

```
1. Locate views, compute current VP matrices
2. Animate helix spheres (predictedDisplayTime)
3. Acquire main color + depth + MV color + MV depth swapchain images
4. Update main uniform buffer (current VP)
5. Update MV uniform buffer (previous VP)
6. Begin main render pass
   - Draw all 93 models with current world matrices (64-byte push constant)
7. End main render pass
8. Begin MV render pass (if not first frame)
   - Draw all 93 models with {current, previous} world matrices (128-byte push constant)
9. End MV render pass
10. Submit command buffer, wait fence
11. Release all swapchain images
12. Store prevVpMatrices = currentVpMatrices
13. Store prevWorldMatrices[i] = sceneOffset * models[i].worldMatrix
14. Chain XrCompositionLayerSpaceWarpInfoFB → depthInfo → projView
15. xrEndFrame
```

### Composition Layer Chaining

SpaceWarpInfoFB chains after the depth info on each projection view:

```
projView.next → depthInfo.next → spaceWarpInfoFB
```

```cpp
XrCompositionLayerSpaceWarpInfoFB swInfo{};
swInfo.type = XR_TYPE_COMPOSITION_LAYER_SPACE_WARP_INFO_FB;
swInfo.motionVectorSubImage.swapchain = mvSwapchain;
swInfo.motionVectorSubImage.imageArrayIndex = eye;
swInfo.appSpaceDeltaPose = identityPose; // no artificial locomotion
swInfo.depthSubImage.swapchain = mvDepthSwapchain;
swInfo.nearZ = 0.01f;
swInfo.farZ = 100.0f;
```

`appSpaceDeltaPose` is identity because our scene doesn't have controller-driven
locomotion. If you add teleportation or smooth movement, you'd compute
`inverse(prevSpacePose) * currentSpacePose`.

### Animated Test Objects

30 procedural icospheres (subdivision level 1, 80 triangles each) arranged in a
double-helix pattern. Each sphere has a unique HSV rainbow color and animates
via `predictedDisplayTime`:
- Helix radius: 3m, centered 4m in front of HMD
- Vertical extent: 3m, centered at 1.5m above floor
- Per-sphere bobbing motion for additional vertical movement

These provide real per-object motion vectors (not just camera motion), which is
the harder case for spacewarp reprojection.

## Verification

Compositor logs confirm spacewarp is active:
```
SpaceWarp: ASW: SpaceWarp Resource precached
AppMVSource: ASW: resource allocated with respecting Input Motion Vector Texture Size: Width 420 Height 440
```

VrApi metrics:
```
FPS=45/120  ShrpR=0.500  ShrpLCnt=1  DR120
```

- `ShrpR=0.500` — compositor synthesizing 50% of frames
- `ShrpLCnt=1` — one spacewarp-enabled layer
- `DR120` — display refresh at 120Hz

## Key Considerations

- **First frame**: No previous matrices → skip MV submission, chain only depth info
- **Static objects**: `prevWorldMatrix == worldMatrix`, motion vectors near-zero from
  geometry perspective. Only head movement contributes. This is the ideal case for ASW.
- **Moving objects** (helix spheres): Non-zero per-vertex motion vectors. Worst case for
  reprojection artifacts — look at sphere edges for quality assessment.
- **Push constant limit**: 2x mat4 = 128 bytes, exactly the Vulkan guaranteed minimum.
  If you need more data per model, switch to a storage buffer.
- **No MSAA on MV pass**: Meta recommends no MSAA for motion vectors.

## References

- [Meta ASW Developer Guide](https://developers.meta.com/horizon/documentation/native/android/mobile-asw/)
- [XR_FB_space_warp spec](https://registry.khronos.org/OpenXR/specs/1.0/man/html/XR_FB_space_warp.html)
- Meta SDK sample: `Meta-OpenXR-SDK/Samples/XrSamples/XrSpaceWarp/`
- Godot's `XR_EXT_frame_synthesis` implementation: `modules/openxr/extensions/openxr_frame_synthesis_extension.cpp`

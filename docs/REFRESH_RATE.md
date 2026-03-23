# 120Hz Refresh Rate (`XR_FB_display_refresh_rate`)

## How It Works

Quest 3 supports 72/80/90/120Hz display refresh rates. Request 120Hz via
`xrRequestDisplayRefreshRateFB(session, 120.0f)` after the session begins. The
frame budget shrinks from 13.9ms (72Hz) to 8.33ms (120Hz).

## Implementation

```cpp
PFN_xrRequestDisplayRefreshRateFB xrRequestDisplayRefreshRateFB = nullptr;
xrGetInstanceProcAddr(instance, "xrRequestDisplayRefreshRateFB", ...);
xrRequestDisplayRefreshRateFB(session, 120.0f);
```

## Benchmark Results

### 843K vertices, recommended resolution (1680x1760)

All modes hit 120/120 FPS with zero stale frames:

| Metric | No MSAA | Explicit 4x | MSRTSS 4x |
|--------|---------|-------------|-----------|
| FPS | 120/120 | 120/120 | 120/120 |
| App GPU | 2.95 ms | 4.41 ms | 4.44 ms |
| GPU % | 50% | 68% | 69% |

### Stress test (native 2064x2208, 9x instancing)

Massively over budget — useful baseline for testing optimizations:

| Metric | No MSAA | Explicit 4x | MSRTSS 4x |
|--------|---------|-------------|-----------|
| FPS | 60/120 | 40/120 | 41/120 |
| App GPU | 12.28 ms | 14.48 ms | 14.39 ms |
| Stale | 60 | 119 | 118 |

## References

- [XR_FB_display_refresh_rate spec](https://registry.khronos.org/OpenXR/specs/1.0/man/html/XR_FB_display_refresh_rate.html)

#!/bin/bash
# Benchmark: No MSAA vs Explicit 4x (optimized) vs MSRTSS 4x
# Runs ovrgpuprofiler trace + VrApi timing for each variant
set -e

cd "$(dirname "$0")"
PROJDIR="Projects/Android"
APK="$PROJDIR/build/outputs/apk/debug/VulkanMultiviewMsaa-debug.apk"
PKG="com.meta.xr.msrtss"
RESULTS="benchmark_results"
mkdir -p "$RESULTS"

# Stop cast to avoid GPU noise
curl -s -X POST http://127.0.0.1:8092/cast/stop 2>/dev/null || true

run_variant() {
    local mode=$1
    local fov=$2
    local label=$3
    local asw=${4:-0}
    echo ""
    echo "============================================"
    echo "  Building MSAA_MODE=$mode USE_FOVEATION=$fov USE_SPACEWARP=$asw ($label)"
    echo "============================================"

    # Clean and rebuild with new defines
    cd "$PROJDIR"
    ./gradlew clean 2>&1 | tail -1
    rm -rf .cxx build
    ./gradlew assembleDebug -PMSAA_MODE=$mode -PUSE_FOVEATION=$fov -PUSE_SPACEWARP=$asw 2>&1 | tail -3
    cd ../..

    echo "  Deploying via quest-dev..."
    quest-dev deploy "$APK" --crash-wait 10000 2>&1 | tail -5
    if ! adb shell pidof "$PKG" > /dev/null 2>&1; then
        echo "  ERROR: App crashed! Skipping benchmark."
        return 1
    fi

    # Check our log output from the deploy logcat
    LOGFILE=$(ls -t Projects/Android/logs/logcat/logcat_*.txt 2>/dev/null | head -1)
    echo "  App logs:"
    grep "VkMultiviewMSAA" "$LOGFILE" | grep "MSAA_MODE\|MSRTSS\|render pass\|framebuffer\|LAZILY\|transient\|No MSAA" | tail -10

    echo "  Waiting for app to stabilize (10s)..."
    sleep 10

    # Enable detailed profiling — requires restart
    echo "  Enabling GPU profiler..."
    adb shell ovrgpuprofiler -e "$PKG" 2>/dev/null || true
    sleep 2

    # Restart app with profiler enabled
    quest-dev deploy "$APK" --crash-wait 10000 2>&1 | tail -3
    sleep 10

    # Capture trace
    echo "  Capturing GPU trace (5s)..."
    adb shell ovrgpuprofiler -t 5 > "$RESULTS/${label}_trace.txt" 2>&1

    # Capture real-time metrics
    echo "  Capturing real-time metrics (15s)..."
    timeout 15 adb shell "ovrgpuprofiler --realtime='78,2,16,31,11,12'" > "$RESULTS/${label}_realtime.txt" 2>&1 || true

    # Capture VrApi timing
    echo "  Capturing VrApi timing (10s)..."
    adb logcat -c
    sleep 10
    adb logcat -d -s VrApi:I > "$RESULTS/${label}_vrapi.txt" 2>&1

    # Memory info
    local pid=$(adb shell pidof "$PKG")
    if [ -n "$pid" ]; then
        adb shell "cat /proc/$pid/status" 2>/dev/null | grep -E 'VmRSS|VmSize|VmPeak' > "$RESULTS/${label}_memory.txt"
    fi

    # Disable profiler
    adb shell ovrgpuprofiler -d 2>/dev/null || true

    echo "  Done: $label"
}

echo "=== MSAA Benchmark Suite ==="
echo "Device: $(adb shell getprop ro.product.model)"
echo "Date: $(date -Iseconds)"
echo ""

# Run all 6 variants (3 MSAA modes x foveation on/off)
run_variant 0 0 "no_msaa"
run_variant 0 1 "no_msaa_fov"
run_variant 1 0 "explicit_4x"
run_variant 1 1 "explicit_4x_fov"
run_variant 2 0 "msrtss_4x"
run_variant 2 1 "msrtss_4x_fov"

# SpaceWarp variants (MSRTSS + ASW, with/without foveation)
run_variant 2 0 "msrtss_4x_asw" 1
run_variant 2 1 "msrtss_4x_fov_asw" 1

echo ""
echo "============================================"
echo "  All benchmarks complete!"
echo "  Results in: $RESULTS/"
echo "============================================"
ls -la "$RESULTS/"

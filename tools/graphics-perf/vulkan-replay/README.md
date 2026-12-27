# Kawase final-pass Vulkan replay

For the automatic app and wallpaper path, see [exact comparison of the final input](README-exact.md). It covers unchanged and mutated images, the rendering cost of verification and isolated command recording.

The replay draws the opaque, eight-tap final lag upsample into an offscreen RGBA8 image. It compares the whole image, including alpha and the region outside an odd scissor, against the ordinary eight-tap draw. The direct quad replay uses a separate pipeline to tag tail pixels in alpha and verify that their RGB still matches. The scratch-seed replay repeats eligible cases after reuploading different source pixels to verify that the scratch strip is refreshed. The default benchmark uses the baseline. Use `--measure-shared` to include the candidate in paired timing. Geometry with no eligible padding still uses one ordinary draw.

The direct quad draw uses a single axis-specific fragment shader inside a trailing scissor. The conservative split is the first destination pixel center whose lower tap bound reaches the upper source clamp plus one source texel. The ordinary draw covers the prefix in the same render pass. The specialized tail shader pins its shared coordinate to the upper clamp for every invocation, including helpers across an odd scissor seam. Each lane samples four taps, exchanges values with its neighbor, then adds all eight taps in their original order. It uses explicit LOD 0, single-sample rasterization, one full-screen triangle, a linear sampler, and no discard. Core sharing requires fragment-stage BASIC and QUAD subgroup operations. Vulkan requires sufficient helpers for fragment QuadSwap and keeps helpers eligible for quad operations. The optional FullQuadsKHR path additionally queries and enables its device extension, feature and dependencies. Use `--force-core` to select the core path on a device that advertises both.

Use `--stamp` for the Android branch's scratch-seed algorithm. The dominant-axis guard requires a saturated tail covering at least half the backing and saving at least 256 pixels after charging for the seed strip. The seed evaluates the ordinary shader over one row or column of a full-size matching scratch image. The main render pass copies the seed into the tail using a single integer texel fetch per fragment, then draws the ordinary interior. Timed commands include rendering the seed and transitioning the scratch image from sampled to writable and back. A scratch run loads only the vertex, baseline and stamp-copy shader modules and requires no subgroup extensions or operations. The default seed pass uses `DONT_CARE` with a strip-sized render area and may understate hardware traffic if Graphite preserves the rest of the scratch image. Use `--stamp --load-scratch` to measure a full-render-area `LOAD` with the same seed scissor. The replay initializes the scratch image before timing in this mode.

The 52-case matrix includes 748×748 physical lag outputs with portrait, landscape and square logical geometry, odd-sized scissor and attachment edges, different texture contents, fractional transforms and tap radii, and a one-texel clamp. The two realistic padded cases use 374×374 physical sources, logical bounds of 168×374 or 374×168, and the final filter step derived from Android blur radius 60. The baseline represents the common final upsample in upstream and the intermediate-clipping branch with the same source image. Earlier blur stages and Android driver integration are outside the isolated render.

## Linux

Run from the replay directory. Supply the path to the existing `kawase-lag-quad.frag` and use Vulkan headers and loader from your system. The build uses Python 3 and libshaderc for offline SPIR-V generation, then a C++17 compiler for the replay binary.

~~~sh
python3 kawase-vulkan-compile.py ../blur-quad/kawase-lag-quad.frag ./spv
c++ -std=c++17 -O2 kawase-vulkan-replay.cpp -lvulkan -o kawase-vulkan-replay
./kawase-vulkan-replay --shaders ./spv --samples 0 --require-shared
./kawase-vulkan-replay --shaders ./spv --samples 40 --require-shared \
    --measure-shared --csv quad.csv
./kawase-vulkan-replay --shaders ./spv --samples 40 --stamp \
    --measure-shared --csv stamp.csv
~~~

Use `--validation` if the Khronos validation layer is installed, `--device INDEX` to choose a physical device, or `--baseline-only` to exercise the fallback. Add `--conditional-pilot` to reproduce the older single-draw variant whose branch tests clamp saturation in the fragment shader. The compiler checks the SPIR-V shader instructions. Each specialized tail has four explicit texture samples and four quad swaps. The stamp copy has one integer texel fetch. Timed cases that fall back to one ordinary draw get a second identical baseline sample per pair to measure timing jitter when `--measure-shared` is enabled.

## Android

Build the SPIR-V modules on the host using the same Python command. Set `ANDROID_NDK_HOME` to your NDK, choose the host toolchain tag, and use API level 29 or later for the device executable. This example targets arm64 Android from Linux x86-64.

~~~sh
"$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android29-clang++" \
    -std=c++17 -O2 -static-libstdc++ kawase-vulkan-replay.cpp -lvulkan -o kawase-vulkan-replay-android
adb shell mkdir -p /data/local/tmp/kawase-vk
adb push kawase-vulkan-replay-android /data/local/tmp/kawase-vk/
adb push spv /data/local/tmp/kawase-vk/
adb shell 'cd /data/local/tmp/kawase-vk && chmod 755 kawase-vulkan-replay-android &&
    ./kawase-vulkan-replay-android --shaders ./spv --samples 40 --require-shared \
    --measure-shared --csv timing.csv'
adb pull /data/local/tmp/kawase-vk/timing.csv .
~~~

The replay records three measurements for each draw. Submit-to-fence wall time includes the wait. Process CPU time starts before command recording and covers CPU consumption from the application and any in-process driver workers through fence completion. Timestamps span the offscreen render pass and are reported only for queues that support them. On a CPU Vulkan device they are labeled software-device timestamps. Warm-up, pipeline compilation, image upload, readback and query retrieval are outside the measured intervals. Command recording is included only in process CPU time. Pair order is shuffled and balanced for an even number of samples. Run `python3 kawase-vulkan-stats.py run1.csv run2.csv` on repetitions of the same mode to calculate median paired reductions and 95% bootstrap intervals. On Linux, `sh run-vulkan-paired.sh ./kawase-vulkan-replay ./spv ./results 0,1` runs both modes twice on the requested CPU list. Android GPU and power measurements require a physical device and meter or supported power counters.

## Negative controls

Run the following from this directory with a Vulkan device that supports fragment quad operations. It uses the selected ICD, inherits the caller's affinity, and creates all modified shaders in a temporary directory. It checks that both clean runs pass and each intentional error causes a pixel mismatch. Use a fresh report directory.

```sh
python3 check-vulkan-negative.py --binary ./kawase-vulkan-replay --output ./negative-reports
```

See the [software results](../blur-final/results.md) and the [Khronos Vulkan specification on quad group operations](https://docs.vulkan.org/spec/latest/chapters/shaders.html#shaders-quad-operations).

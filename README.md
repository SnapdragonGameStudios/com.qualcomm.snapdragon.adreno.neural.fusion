# Adreno Neural Fusion (ANF) for Unity

**Adreno Neural Fusion (ANF) Super Resolution** for Unity's Universal Render Pipeline (URP).

ANF supports both Unity Upscaler Framework APIs. Match the Editor with the
Core and URP package families below; the framework setup and selection UI
are version-specific.

| Unity Editor | Core and URP packages | Framework setup and ANF selection |
|---|---|---|
| Any Unity `6000.6.x` (6.6) | `17.6.x` | Define-gated framework; select **ANF Upscaler** in the URP Asset's single upscaler field. |
| Any Unity `6000.7.x` (6.7) | `17.7.x` | Always-on framework; select the stable ID `qualcomm.anf` from the URP Asset's upscaler priority list. |

Unity Editors newer than `6000.7.x` use the 6.7 code path but are not verified.

| Identity | Value |
|---|---|
| Unity 6.7 URP upscaler ID | `qualcomm.anf` |
| Display name | **ANF Upscaler** |

## Resources

| Resource | |
|---|---|
| [Adreno Neural Fusion Native SDK](https://github.com/SnapdragonGameStudios/adreno-neural-fusion) | Native Android Vulkan setup, rendering requirements, technique creation, dispatch, synchronization, validation, and release checks |
| [Snapdragon™ Profiler](https://www.qualcomm.com/developer/software/snapdragon-profiler) | Profile and analyze ANF-enabled applications on Snapdragon™ devices |
| [Snapdragon Game Toolkit](https://www.qualcomm.com/developer/snapdragon-game-toolkit) | Comprehensive resources for Snapdragon devices that use Android, Linux, and Windows.  |


## Requirements

| Requirement | |
|---|---|
| Unity | Unity 6000.6.x or 6000.7.x, paired with the matching package family above |
| Render pipeline | Core and Universal Render Pipeline 17.6.x for Unity 6000.6.x, or 17.7.x for Unity 6000.7.x |
| Target platform | Android (Snapdragon 8 Elite Extreme Gen 6) |
| CPU architecture | ARM64 only |
| Scripting backend | IL2CPP |
| Graphics API | Vulkan only |
| Native plugins | `libanf_unity.so` and `libanf.so`, included under `Runtime/Plugins/Android/arm64-v8a/` |

The package includes the required Android native binaries. Consumers do not
need to build native code.

The C/C++ source and headers for the native plugin are included for reference
under `Native~/` (`src/` and `include/`). See
[License and Redistribution](#license-and-redistribution).

## Installation

### Package Manager

1. In Unity, open **Window -> Package Manager**.
2. Select **+ -> Add package from git URL**.
3. Enter:

   ```text
   git://github.com/SnapdragonGameStudios/com.qualcomm.snapdragon.adreno.neural.fusion.git
   ```

Git must be installed and available on your system for Unity to install a Git
package.

### `manifest.json`

Alternatively, add the following entry to your project's `Packages/manifest.json`:

```json
"com.qualcomm.snapdragon.adreno.neural.fusion": "git://github.com/SnapdragonGameStudios/com.qualcomm.snapdragon.adreno.neural.fusion.git"
```

For a package checked out locally, use Unity's **Add package from disk** option
and select its `package.json` file.

## Project Setup

### 1. Enable the framework in Unity 6.6

For every target platform, add `ENABLE_UPSCALER_FRAMEWORK` under **Player
Settings -> Other Settings -> Scripting Define Symbols**. Without the define,
the package compiles its Unity 6.6 framework integration out and logs one
Editor warning; ANF is unavailable in the project. Unity 6.7 does not use this
define because its framework is always enabled.

### 2. Configure every active URP Asset

Projects can select different URP Assets for different quality levels. Repeat
the matching setup for each URP Asset that the project can use:

| Editor and package family | URP Asset setup |
|---|---|
| Unity 6000.6.x with Core/URP 17.6.x | Select **ANF Upscaler** in the URP Asset's single upscaler field. |
| Unity 6000.7.x with Core/URP 17.7.x | Set **Scaling Mode** to **Upscaling**; add **ANF Upscaler** (`qualcomm.anf`) first in the upscaler priority list and keep **Auto** last. |

When upgrading a project from Unity 6.6 to 6.7, re-add ANF to the priority
list. Unity migrates a 6.6 custom selection with an empty 6.7 priority list.

### 3. Configure Android Player Settings

Under **File -> Build Profiles -> Android -> Player Settings**, configure:

| Setting | Required value |
|---|---|
| Scripting Backend | IL2CPP |
| Target Architectures | ARM64 |
| Graphics APIs | Vulkan; remove other graphics APIs for the Android target |

### 4. Configure the Camera and Renderer for Temporal Upscaling

For each game camera that selects ANF, meet all of these URP requirements:

| Requirement | Configuration |
|---|---|
| Renderer | Use the Universal Renderer; the 2D Renderer is unsupported. |
| Post-processing | Enable Post Processing on both the camera and its renderer. |
| MSAA | Turn MSAA off on the active URP Asset. |
| Camera stacking | Do not use camera stacking for the ANF camera. |
| Dynamic resolution | Turn **Allow Dynamic Resolution** off on the camera. |
| Camera data | Ensure a `UniversalAdditionalCameraData` component is attached to the camera. |

### 5. Build and Deploy

Build and deploy to a supported Android device.

ANF uses a fixed input resolution of exactly half the display resolution; URP's
**Render Scale** does not control ANF's input. For example, a 1920x1080 display
uses a 960x540 input. The output width and height must be even.

## Runtime Requirements and Limitations

ANF processes a frame only when all of the following are true:

| Requirement | Constraint |
|---|---|
| Input resolution | Fixed at half the display resolution for exact 2x upscaling; URP Render Scale does not control it |
| Views | One active view; XR and multiview are unsupported |
| Dynamic resolution | Unsupported |
| Input color | `B10G11R11_UFloatPack32` |
| Depth | 24-bit or 32-bit depth |
| Motion vectors | `R16G16_SFloat` |
| Sharpening | Unsupported |
| Frame generation | Not included in this package |
| Reactive mask | Not consumed; the ANF SR API exposes no reactive/transparency-mask input |

ANF's SDK input and output use `B10G11R11_UFloatPack32`, which has no alpha
channel, so ANF never produces valid output alpha. When a camera outputs alpha,
URP selects an alpha-capable color format, which ANF does not accept, so ANF
bypasses those frames (see the format row above). Unity 6.7 (Core/URP 17.7)
has an `AlphaUpscaler` pass that can rebuild alpha after an upscaler; Unity 6.6
(Core/URP 17.6) has none. Alpha output with ANF active is not verified on
either version.

The input color, depth, and motion-vector formats are supplied by URP. If a
custom renderer feature, render target, or pipeline setting changes them to an
unsupported format, ANF bypasses that frame.

On an unsupported graphics API, unsupported runtime path, incompatible format,
or native initialization failure, ANF logs a warning and bypasses its upscale
pass. Check the Unity Console or device log before reporting an issue.

The package is intended for Android ARM64 Vulkan builds. Do not enable ANF for
other build targets or Android CPU architectures.

## Verification and Troubleshooting

| Symptom | Check |
|---|---|
| **ANF Upscaler** is absent or cannot be selected | On Unity 6.6, confirm `ENABLE_UPSCALER_FRAMEWORK` is defined for the active target and select ANF in the URP Asset's single upscaler field. On Unity 6.7, confirm the matching 17.7.x packages, **Scaling Mode: Upscaling**, and ANF in the priority list; check the Console for package compilation errors. |
| ANF logs an unsupported graphics API warning | Configure Android to use Vulkan only. |
| ANF logs an unsupported dispatch-path warning | Use one view, disable XR and dynamic resolution, and ensure the final output dimensions are even with a 2x input/output relationship. |
| **ANF Upscaler** is selected but no reconstruction occurs | Confirm the camera uses the Universal Renderer, Post Processing is enabled on both camera and renderer, MSAA is off, camera stacking is disabled, Allow Dynamic Resolution is off, and `UniversalAdditionalCameraData` is attached. |
| URP warns that hardware dynamic resolution is unsupported with a temporal upscaler | Disable **Allow Dynamic Resolution** on that camera; URP skips temporal upscaling for it. |
| URP warns that the camera has no `UniversalAdditionalCameraData`/`MotionVectorsPersistentData` | Ensure `UniversalAdditionalCameraData` is attached to the camera; URP skips upscaling without the required camera data. |
| ANF logs an invalid format warning | Check custom render targets and renderer features. ANF requires the formats listed above. |
| ANF appears configured but output is bypassed | Confirm the build is Android ARM64, IL2CPP, Vulkan, and running on supported hardware. |
| The app takes several seconds to close after using ANF | Do not register a managed delegate with `AnfSetUnityLogCallback` on devices. Native threads (including the render thread) would call into managed code on every log line, IL2CPP attaches them, and `Runtime::Shutdown` then waits for them. Leave it unset so native logs go straight to logcat. |

Managed messages use the `[ANF/Info]`, `[ANF/Debug]`, and `[ANF/Trace]` prefixes.
To increase managed and native logging verbosity during diagnosis:

```csharp
using Qualcomm.ANF.Runtime;

ANFLogger.Level = AnfLogLevel.Debug;
```

On a connected Android device, inspect ANF-related output with:

```text
adb logcat -s Unity:* "[ANF-Native]:*"
```

Include the Unity version, URP version, device model, SoC, Android version,
graphics API, and relevant Unity Console or logcat output when filing a bug.

## Support and Reporting Issues

Use the repository's [issue tracker](https://github.com/SnapdragonGameStudios/com.qualcomm.snapdragon.adreno.neural.fusion/issues)
for bug reports and feature requests. See the [changelog](CHANGELOG.md) for
release history.

## License and Redistribution

The precompiled ANF SDK binary at
`Runtime/Plugins/Android/arm64-v8a/libanf.so` is distributed under the
[QTI No-Login Binary License](LICENSE.md).

The C# plugin source under `Runtime/` and the precompiled Unity plugin binary
at `Runtime/Plugins/Android/arm64-v8a/libanf_unity.so` are available under the
[BSD 3-Clause License](LICENSE-BSD-3-Clause.md).

The C/C++ source and headers under `Native~/` (`src/` and `include/`) are
provided as reference-only. Unity does not import or compile them; 
directories ending in `~` are ignored by the Unity importer.
They are distributed under the same [BSD 3-Clause License](LICENSE-BSD-3-Clause.md)
and carry `SPDX-License-Identifier: BSD-3-Clause-Clear` headers.
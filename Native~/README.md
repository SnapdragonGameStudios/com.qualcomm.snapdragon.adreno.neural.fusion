# ANF Unity Native Plugin Sources

The files under `Native~/` (`src/` and `include/`) are the C/C++ source and headers of the ANF Unity native plugin. They are provided for reference and source-code availability **only**.

Unity does not import or compile anything under `Native~/`, because directories ending in `~` are ignored by the Unity importer.

The Unity plugin actually uses is the precompiled `libanf_unity.so` under `Runtime/Plugins/Android/arm64-v8a/`, alongside the ANF SDK binary `libanf.so`. The files here are not meant to be buildable in isolation, and no build-system files are provided.

## Layout

- `Native~/src/`: implementation files (`AnfUnityNativeBridge.cpp`, `AnfBackendAdapter.cpp`, `AnfLog.cpp`).
- `Native~/include/`: headers (`AnfUnityNativeBridge.h`, `AnfBackendAdapter.h`, `AnfLog.h`).

## External Dependencies (Not Included)

- **ANF SDK headers** (`anf.h`, `anf_types_vk.h`, and related): from the Adreno Neural Fusion Native SDK at https://github.com/SnapdragonGameStudios/adreno-neural-fusion
- **Unity Native Plugin API headers** (`IUnityInterface.h`, `IUnityGraphics.h`, `IUnityGraphicsVulkan.h`, `IUnityRenderingExtensions.h`): from the Unity Editor installation under `Editor/Data/PluginAPI`. Use is subject to the Unity Companion License.
- **Vulkan and Android NDK headers**: `vulkan/vulkan.h` from the Vulkan SDK or the Android NDK sysroot, and Android NDK system headers such as `android/log.h`.

## License

The sources carry `SPDX-License-Identifier: BSD-3-Clause-Clear` headers and are distributed under the same BSD license as this package. See [../LICENSE-BSD-3-Clause.md](../LICENSE-BSD-3-Clause.md).

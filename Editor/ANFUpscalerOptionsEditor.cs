//=============================================================================
//
// Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
// SPDX-License-Identifier: BSD-3-Clause-Clear
//
//=============================================================================

#if ANF_CORE_17_7 || (ANF_CORE_17_6 && ENABLE_UPSCALER_FRAMEWORK)
using Qualcomm.ANF.Runtime;
using UnityEditor;

namespace Qualcomm.ANF.Editor
{
    /// <summary>
    /// Explains the fixed resolution and platform requirements for ANF options.
    /// </summary>
    [CustomEditor(typeof(ANFUpscalerOptions))]
    public class ANFUpscalerOptionsEditor : UpscalerOptionsEditor
    {
        // ANF's GetResolutionInfo always returns Fixed(displayResolution / 2) and
        // ignores resolutionMode, so the framework Resolution Mode control stays hidden.
        // ANF does not support reactive-mask generation, so its framework control stays hidden too.
        protected override void DrawOptions()
        {
            EditorGUILayout.HelpBox(
                "ANF renders at exactly half of the display resolution (2x upscaling), ignores the URP Render Scale, and requires Android with Vulkan.",
                MessageType.Info);
        }
    }
}
#endif

//=============================================================================
//
// Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
// SPDX-License-Identifier: BSD-3-Clause-Clear
//
//=============================================================================

#if UNITY_EDITOR && ANF_CORE_17_6 && !ENABLE_UPSCALER_FRAMEWORK
using UnityEditor;
using UnityEngine;

namespace Qualcomm.ANF.Editor
{
    [InitializeOnLoad]
    internal static class ANFFrameworkDefineDiagnostic
    {
        private const string SessionWarningKey = "Qualcomm.ANF.EnableUpscalerFrameworkWarningShown";

        static ANFFrameworkDefineDiagnostic()
        {
            if (SessionState.GetBool(SessionWarningKey, false))
            {
                return;
            }

            SessionState.SetBool(SessionWarningKey, true);
            Debug.LogWarning(
                "ANF Upscaler: Unity 6000.6 requires ENABLE_UPSCALER_FRAMEWORK in " +
                "Player Settings > Other Settings > Scripting Define Symbols. " +
                "The ANF upscaler is disabled until this define is added.");
        }
    }
}
#endif

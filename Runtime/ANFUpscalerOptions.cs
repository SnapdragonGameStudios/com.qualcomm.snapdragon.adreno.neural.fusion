//=============================================================================
//
// Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries. 
// SPDX-License-Identifier: BSD-3-Clause-Clear
//
//=============================================================================

using System;
using UnityEngine;
#if ANF_CORE_17_7 || (ANF_CORE_17_6 && ENABLE_UPSCALER_FRAMEWORK)
using UnityEngine.Rendering;
#endif

namespace Qualcomm.ANF.Runtime
{
#if ANF_CORE_17_7 || (ANF_CORE_17_6 && ENABLE_UPSCALER_FRAMEWORK)
    [Serializable]
    public sealed class ANFUpscalerOptions : UpscalerOptions
    {
    }
#elif ANF_CORE_17_6
    // The real options type is compiled when ENABLE_UPSCALER_FRAMEWORK is set.
    // This placeholder keeps the sample assembly type-safe while the Editor warning
    // tells the project owner how to enable the optional framework integration.
    [Serializable]
    public sealed class ANFUpscalerOptions : ScriptableObject
    {
    }
#endif
}

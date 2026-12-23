//=============================================================================
//
// Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
// SPDX-License-Identifier: BSD-3-Clause-Clear
//
//=============================================================================

#if ANF_CORE_17_6 && !ENABLE_UPSCALER_FRAMEWORK
namespace Qualcomm.ANF.Runtime
{
    /// <summary>
    /// Keeps sample references resolvable when Unity 6.6's optional upscaler
    /// framework define is missing. The Editor diagnostic explains how to enable it.
    /// </summary>
    public sealed class ANFUpscaler
    {
        public const string UpscalerName = "ANF Upscaler";
        public const string UpscalerId = "qualcomm.anf";

        public bool isSupportedOnDevice => false;
    }
}
#endif

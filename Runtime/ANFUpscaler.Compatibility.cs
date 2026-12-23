//=============================================================================
//
// Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
// SPDX-License-Identifier: BSD-3-Clause-Clear
//
//=============================================================================

using UnityEngine;
using UnityEngine.Experimental.Rendering;
using UnityEngine.Scripting;
using UnityEngine.Rendering;
#if UNITY_EDITOR
using UnityEditor;
#endif

namespace Qualcomm.ANF.Runtime
{
    // ANF_CORE_17_7 means Core 17.7 or newer. Newer Unity versions use the latest
    // code path and fail at compile time if the Core API has changed.
#if ANF_CORE_17_7
#if UNITY_EDITOR
    [UpscalerSupportedBuildTarget(BuildTarget.Android, graphicsDeviceTypes = new[] { GraphicsDeviceType.Vulkan })]
#endif
    public partial class ANFUpscaler
    {
        public override string upscalerId => UpscalerId;
        public override bool isSupportedOnDevice => GetIsSupportedOnDevice();

        // The SDK output format B10G11R11_UFloatPack32 has no alpha channel.
        // Unity's pipeline runs AlphaUpscaler after ANF to reconstruct alpha.
        public override bool supportsAlphaUpscaling => false;

        // SDK headers expose no reactive/transparency-mask input.
        public override ReactiveMaskSource reactiveMaskSource => ReactiveMaskSource.None;
    }
#elif ANF_CORE_17_6 && ENABLE_UPSCALER_FRAMEWORK
    public partial class ANFUpscaler
    {
        // Core 17.6 has no support-reporting member on AbstractUpscaler/IUpscaler.
        // Keep the same native support check available to the sample and dispatch gate.
        public bool isSupportedOnDevice => GetIsSupportedOnDevice();
    }
#endif

#if ANF_CORE_17_7 || (ANF_CORE_17_6 && ENABLE_UPSCALER_FRAMEWORK)
#if UNITY_EDITOR
    [InitializeOnLoad]
#endif
    // Preserve runtime registration: Unity discovers this type through initialization
    // attributes rather than a static reference from another managed type.
    [Preserve]
    internal static class RegisterANFUpscaler
    {
        [Preserve]
        static RegisterANFUpscaler()
        {
            ANFLogger.LogInfo("Upscaler: RegisterANFUpscaler static ctor — registering ANFUpscaler.");
            ANFUpscalerLifecycle.EnsureSubscribed();
            Register();
        }

        [Preserve]
        [RuntimeInitializeOnLoadMethod(RuntimeInitializeLoadType.SubsystemRegistration)]
        static void InitRuntime()
        {
#if UNITY_ANDROID && !UNITY_EDITOR
            Debug.Log("[ANF] Runtime initialized (Qualcomm.ANF.Runtime, SubsystemRegistration).");
#endif
            ANFUpscalerLifecycle.SubsystemRegistrationReset();
            ANFLogger.LogInfo("Upscaler: RegisterANFUpscaler.InitRuntime (SubsystemRegistration) — registering ANFUpscaler.");
            Register();
            ANFUpscalerLifecycle.EnsureSubscribed();
        }

        // Internal so EditMode tests can exercise the production registration path.
        internal static void Register()
        {
#if ANF_CORE_17_7
            UpscalerRegistry.Register<ANFUpscaler, ANFUpscalerOptions>(
                ANFUpscaler.UpscalerId,
                ANFUpscaler.UpscalerName);
#elif ANF_CORE_17_6 && ENABLE_UPSCALER_FRAMEWORK
            UpscalerRegistry.Register<ANFUpscaler, ANFUpscalerOptions>(ANFUpscaler.UpscalerName);
#endif
        }
    }
#endif
}

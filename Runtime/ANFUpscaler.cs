//=============================================================================
//
// Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries. 
// SPDX-License-Identifier: BSD-3-Clause-Clear
//
//=============================================================================

#if ANF_CORE_17_7 || (ANF_CORE_17_6 && ENABLE_UPSCALER_FRAMEWORK)
using System;
using System.Collections.Generic;
using UnityEngine;
using UnityEngine.Experimental.Rendering;
using UnityEngine.Rendering;
using UnityEngine.Rendering.RenderGraphModule;
using UnityEngine.Rendering.RenderGraphModule.Util;

namespace Qualcomm.ANF.Runtime
{
    /// <summary>
    /// ANF Upscaler integration for Unity 6's Upscaler Framework.
    /// </summary>
    public partial class ANFUpscaler : AbstractUpscaler
    {
        public const string UpscalerName = "ANF Upscaler";

        /// <summary>
        /// Stable upscaler identity serialized into URP Assets. This value must never
        /// change once shipped and must not be localized.
        /// </summary>
        public const string UpscalerId = "qualcomm.anf";

        // AnfFormat enum values that correspond to depth buffer formats.
        // These must match the AnfFormat enum in the native ANF SDK headers.
        private const uint _anfFormatD32Float = 3;   // ANF_FORMAT_D32_FLOAT
        private const uint _anfFormatD24S8Unorm = 4; // ANF_FORMAT_D24S8_UNORM

        // Device support is process-wide and queried only on the main thread.
        // Retry transient failures, but bound SDK work on persistently failing devices.
        private const int MaxConsecutiveSupportProbeFailures = 3;
        private static int s_ConsecutiveSupportProbeFailures;
        private static bool? s_IsSupportedOnDevice;
        private static bool s_HasLoggedUnsupportedReason;
        private static readonly HashSet<string> s_LoggedSupportProbeWarnings = new HashSet<string>();
        private readonly HashSet<string> m_LoggedValidationWarnings = new HashSet<string>();

        public override string name => UpscalerName;
        public override bool isTemporal => true;
        public override bool supportsSharpening => false;
        public override bool hasQualityMode => true;

        private bool GetIsSupportedOnDevice()
        {
            if (s_IsSupportedOnDevice.HasValue)
            {
                return s_IsSupportedOnDevice.Value;
            }

            bool isSupported = CheckFeatureAvailable(out string reason, out bool shouldCacheResult);
            if (shouldCacheResult)
            {
                s_IsSupportedOnDevice = isSupported;
            }

            if (!isSupported)
            {
                if (shouldCacheResult && !s_HasLoggedUnsupportedReason)
                {
                    s_HasLoggedUnsupportedReason = true;
                    ANFLogger.LogWarning($"Upscaler: ANF is not supported on this device: {reason}");
                }
                else if (!shouldCacheResult && s_LoggedSupportProbeWarnings.Add(reason))
                {
                    ANFLogger.LogWarning($"Upscaler: ANF device-support probe will be retried: {reason}");
                }
            }

            return isSupported;
        }

        internal static void ResetDeviceSupportCache()
        {
            s_IsSupportedOnDevice = null;
            s_ConsecutiveSupportProbeFailures = 0;
            s_HasLoggedUnsupportedReason = false;
            s_LoggedSupportProbeWarnings.Clear();
        }

        private static bool CheckFeatureAvailable(out string reason, out bool shouldCacheResult)
        {
            if (!ANFUpscalerLifecycle.IsGraphicsApiSupported(out var graphicsApi))
            {
                bool graphicsDeviceReady = ANFUpscalerLifecycle.IsGraphicsDeviceReady(graphicsApi);
                reason = graphicsDeviceReady
                    ? $"unsupported graphics API {graphicsApi}; ANF requires Vulkan."
                    : $"graphics device is not ready ({graphicsApi}); support will be checked again when it is ready.";
                shouldCacheResult = graphicsDeviceReady;
                return false;
            }

            if (!ANFUpscalerLifecycle.IsAndroidPlayerOrTestBypass)
            {
                reason = $"runtime platform {Application.platform} is not an Android player; ANF requires Android.";
                shouldCacheResult = true;
                return false;
            }

            if (!ANFUpscalerLifecycle.TryProbeNativePlugin(out reason))
            {
                shouldCacheResult = true;
                return false;
            }

            AnfDeviceSupport deviceSupport =
                ANFUpscalerLifecycle.QueryDeviceSupport(out string queryFailureReason);
            if (queryFailureReason != null)
            {
                reason = queryFailureReason;
                shouldCacheResult = true;
                return false;
            }

            if (deviceSupport == AnfDeviceSupport.Supported ||
                deviceSupport == AnfDeviceSupport.NotSupported ||
                deviceSupport == AnfDeviceSupport.NotReady)
            {
                s_ConsecutiveSupportProbeFailures = 0;
            }

            if (deviceSupport == AnfDeviceSupport.NotReady)
            {
                reason = "graphics device is not ready; ANF support will be checked again when it is ready.";
                shouldCacheResult = false;
                return false;
            }

            if (deviceSupport == AnfDeviceSupport.NotSupported)
            {
                reason = "the ANF SDK reports that temporal super resolution is not supported on this Vulkan device.";
                shouldCacheResult = true;
                return false;
            }

            if (deviceSupport != AnfDeviceSupport.Supported)
            {
                s_ConsecutiveSupportProbeFailures++;
                shouldCacheResult = s_ConsecutiveSupportProbeFailures >= MaxConsecutiveSupportProbeFailures;
                reason = shouldCacheResult
                    ? $"the ANF SDK device-support probe kept failing ({s_ConsecutiveSupportProbeFailures} consecutive failures); treating this device as not supported."
                    : $"the ANF SDK device-support probe failed ({deviceSupport}); support will be checked again.";
                return false;
            }

            reason = null;
            shouldCacheResult = true;
            return true;
        }

        /// <summary>
        /// Delegates to Unity's built-in STP jitter pattern. Dispatch converts the
        /// framework-provided <c>UpscalingIO.subpixelJitter</c> value to the
        /// ANF SDK jitter convention at the managed/native boundary; the upscaler
        /// singleton does not cache temporal state.
        /// </summary>
        public override void CalculateJitter(int frameIndex, float upscaleRatio, out Vector2 jitter, out bool allowScaling)
        {
            base.CalculateJitter(frameIndex, upscaleRatio, out jitter, out allowScaling);
#if UNITY_EDITOR || DEBUG
            if (Time.frameCount % 30 == 0 && ANFLogger.IsEnabled(AnfLogLevel.Trace))
            {
                ANFLogger.LogTrace($"CalculateJitter: frameIndex={frameIndex} upscaleRatio={upscaleRatio:F3} jitter=({jitter.x:F6},{jitter.y:F6}) allowScaling={allowScaling}");
            }
#endif
        }

        public override IUpscalerContext CreateContext(UpscalerOptions options, Vector2Int displayResolution)
        {
            if (options != null && !(options is ANFUpscalerOptions))
            {
                throw new ArgumentException($"ANF upscaler requires {nameof(ANFUpscalerOptions)} options when options are provided.", nameof(options));
            }

            // Always return a context, even when the device cannot run ANF. The framework does not
            // cache null temporal contexts and emits a warning on every acquisition. Normal priority
            // selection already checks isSupportedOnDevice; a forced SetUpscaler selection is kept
            // inert by the support gate in RecordRenderGraph instead.
            return new ANFUpscalerContext(displayResolution);
        }

        public override UpscalerResolutionInfo GetResolutionInfo(Vector2Int displayResolution, UpscalerOptions options)
        {
            if (!isSupportedOnDevice)
            {
                return base.GetResolutionInfo(displayResolution, options);
            }

            if (displayResolution.x > 0 && displayResolution.y > 0 &&
                (displayResolution.x & 1) == 0 && (displayResolution.y & 1) == 0)
            {
                return UpscalerResolutionInfo.Fixed(new Vector2Int(displayResolution.x / 2, displayResolution.y / 2));
            }

            return base.GetResolutionInfo(displayResolution, options);
        }

        public override float CalculateMipBias(Vector2Int preUpscaleResolution, Vector2Int postUpscaleResolution)
        {
            // Phase A1 decision: ANF uses AbstractUpscaler's default log2 render/display bias
            // for exact 2x upscaling. Do not apply the DLSS/FSR2 extra -1.0f without visual
            // tuning or SDK-specific evidence.
            return base.CalculateMipBias(preUpscaleResolution, postUpscaleResolution);
        }

        public ANFUpscaler()
        {
            ANFLogger.LogInfo("Upscaler: ANFUpscaler constructor called. Per-camera native initialization is deferred to ANFUpscalerContext first use.");
        }

        /// <summary>
        /// Supplemental direct cleanup entrypoint. Unity's standard upscaler framework stores
        /// instances as IUpscaler/AbstractUpscaler and does not call this automatically, so
        /// deterministic cleanup is owned by <see cref="ANFUpscalerLifecycle"/>.
        /// </summary>
        public void Dispose()
        {
            GC.SuppressFinalize(this);
        }

        internal bool TrySetDispatchParamsForTests(ANFUpscalerContext context, uint sequenceId)
        {
            if (context == null || !context.IsNativeReadyForScheduling)
            {
                return false;
            }
            bool setDispatchParams = TrySetNativeDispatchParams(
                context,
                sequenceId,
                dispatchJitter: Vector2.zero,
                effectiveReset: false,
                depthFormat: _anfFormatD32Float,
                preUpscaleResolution: new Vector2Int(960, 540),
                postUpscaleResolution: new Vector2Int(1920, 1080));

            return setDispatchParams;
        }


        // No finalizer: calling Vulkan teardown functions from a GC finalizer
        // thread is unsafe and can crash the graphics driver. Callers must
        // invoke Dispose() explicitly (the Upscaler Framework calls Dispose on
        // upscaler instances when they are deregistered or the pipeline tears down).

        public override void RecordRenderGraph(RenderGraph renderGraph, ContextContainer frameData)
        {
            if (renderGraph == null)
            {
                ANFLogger.LogWarning("RecordRenderGraph: renderGraph is null. Upscaler will be skipped.");
                return;
            }

            RecordRetiredNativeHandleCleanupPass(renderGraph);

            if (frameData == null)
            {
                ANFLogger.LogWarning("RecordRenderGraph: frameData is null. Upscaler will be skipped.");
                return;
            }

            if (!frameData.Contains<UpscalingIO>())
            {
                ANFLogger.LogWarning("RecordRenderGraph: frameData does NOT contain UpscalingIO. Upscaler will be skipped.");
                return;
            }

            // The ANF SDK's SR API has no reactive/transparency-mask resource.
            // Core 17.7's reactiveMask input is intentionally ignored; Core 17.6 has no such input.
            var io = frameData.Get<UpscalingIO>();

            // ── FrameState boundary log (throttled every 30 frames) ───────────
            // Provides hard evidence of what the upscaler sees at the RG boundary:
            // screen dimensions, orientation, pre/post upscale resolutions, and
            // whether the cameraColor handle is valid.
#if UNITY_EDITOR || DEBUG
            if (Time.frameCount % 30 == 0 && ANFLogger.IsEnabled(AnfLogLevel.Trace))
            {
                string colorDesc = "invalid";
                if (io.cameraColor.IsValid())
                {
                    try
                    {
                        var cd = renderGraph.GetTextureDesc(io.cameraColor);
                        colorDesc = $"fmt={cd.colorFormat} size={cd.width}x{cd.height}";
                    }
                    catch (System.Exception ex)
                    {
                        colorDesc = $"GetTextureDesc threw: {ex.GetType().Name}";
                    }
                }
                ANFLogger.LogTrace(
                    $"FrameState: frame={Time.frameCount} " +
                    $"Screen={Screen.width}x{Screen.height} orient={Screen.orientation} " +
                    $"preUpscale={io.preUpscaleResolution} postUpscale={io.postUpscaleResolution} " +
                    $"cameraColor.IsValid={io.cameraColor.IsValid()} [{colorDesc}]");
            }
#endif

            if (!(io.context is ANFUpscalerContext anfContext))
            {
                ANFLogger.LogWarning("Upscaler: UpscalingIO.context is missing or not an ANFUpscalerContext; bypassing.");
                return;
            }

            // A user can force-select ANF through URP even when the priority list would reject it.
            // Keep that context inert when the native capability probe rejects the device.
            if (!isSupportedOnDevice)
            {
                return;
            }

            if (anfContext.IsTerminallyInert)
            {
                LogNativeInitializationFailureOnce(anfContext);
                return;
            }

            // ── ANF-internal readiness check ─────────────────────────────────
            // ANF decides here whether it can upscale this frame.  Each check
            // below is an ANF-internal degradation: the upscaler reports WHY it
            // cannot produce output, then returns before native init/output allocation.
            // This separation prevents ANF from silently recording pipeline-level
            // fallback events and ensures the decision layer (ANF) is distinct
            // from the execution layer (bypass blit).
            if (!ValidateUnsupportedPath(io.numActiveViews, io.dynamicResolution, io.preUpscaleResolution, io.postUpscaleResolution, out string unsupportedReason, out string warningCategory))
            {
                LogValidationWarningOnce($"path:{warningCategory}", $"Upscaler: unsupported ANF dispatch path ({unsupportedReason}); bypassing.");
                return;
            }

            // Validate input texture formats before scheduling the pass.
            // A format mismatch is an ANF-internal constraint: the SDK requires
            // specific input formats that the current pipeline configuration does
            // not satisfy.
            if (!ValidateFormats(renderGraph, io, out uint depthFormat))
            {
                // ValidateFormats already logs the specific format mismatch.
                return;
            }

            // Native initialization is mandatory-lazy: only initialize once ANF is actually
            // active and render prerequisites have reached RecordRenderGraph. A terminal failure
            // leaves this context inert; only a not-ready graphics device may be retried.
            if (!anfContext.EnsureNativeInitialized("RecordRenderGraph"))
            {
                LogNativeInitializationFailureOnce(anfContext);
                return;
            }

            var outputRes = io.postUpscaleResolution;

            // ── SDK output texture (B10G11R11_UFloatPack32) ──────────────────
            // The native SDK declares its output resource as ANF_FORMAT_B10G11R11_UFLOAT
            // (see AnfBackendAdapter.cpp).  The SDK rejects R16G16B16A16_FLOAT for the
            // output resource on-device ("Invalid format 6 provided for input resource
            // with label (3)" → DispatchTechnique fails with INVALID_PARAMETER).  The
            // working Unreal SR path also creates the output as PF_FloatR11G11B10 by
            // default.  We MUST create the SDK output texture in the matching format so
            // the SDK's VkImage format check passes and it writes valid data.
            var sdkOutputDesc = new TextureDesc(outputRes.x, outputRes.y)
            {
                colorFormat = GraphicsFormat.B10G11R11_UFloatPack32,
                enableRandomWrite = true,
                clearBuffer = false,
                name = "ANF_SDKOutput",
                dimension = TextureDimension.Tex2D,
                slices = 1,
                depthBufferBits = DepthBits.None,
                msaaSamples = MSAASamples.None,
                useMipMap = false,
                autoGenerateMips = false,
                filterMode = FilterMode.Bilinear,
                wrapMode = TextureWrapMode.Clamp,
                anisoLevel = 1,
            };
            TextureHandle sdkOutput = renderGraph.CreateTexture(sdkOutputDesc);

            uint seq = ANFUpscalerContext.AllocateSequenceId();

            // ── resetHistory logic ────────────────────────────────────────────
            // Pass io.resetHistory directly to the SDK as a level-triggered reset
            // signal.  URP sets io.resetHistory=true for one or more frames after
            // a camera cut or new history allocation (see UniversalRenderPipeline.cs
            // resetHistoryFrames counter), so the SDK receives reset=1 on every
            // frame where URP requests a history flush — including the very first
            // frame after activation.  No rising-edge tracking is needed.
            bool effectiveReset = io.resetHistory;
            if (effectiveReset)
            {
                Debug.Log("ANF: Reset");
            }
            var dispatchJitter = GetDispatchJitter(io.subpixelJitter);

            // Diagnostic log — throttled to every 30 frames to avoid logcat spam.
            // Includes SDK output and converted output descriptor format/dimensions so
            // the Tester can confirm the format pipeline on device via logcat.
            // Shows the jitter values that are passed through to the SDK.
#if UNITY_EDITOR || DEBUG
            var inputColorDesc = renderGraph.GetTextureDesc(io.cameraColor);
            if (Time.frameCount % 30 == 0 && ANFLogger.IsEnabled(AnfLogLevel.Trace))
            {
                ANFLogger.LogTrace(
                    $"RecordRenderGraph: seq={seq} " +
                    $"jitter=({io.subpixelJitter.x:F6},{io.subpixelJitter.y:F6}) " +
                    $"sdkJitter=({dispatchJitter.x:F6},{dispatchJitter.y:F6}) " +
                    $"io.resetHistory={io.resetHistory} effectiveReset={effectiveReset} " +
                    $"depthFormat={depthFormat} " +
                    $"preRes={io.preUpscaleResolution} postRes={io.postUpscaleResolution} " +
                    $"inputFmt={inputColorDesc.colorFormat} " +
                    $"inputSize={inputColorDesc.width}x{inputColorDesc.height} " +
                    $"sdkOutputFmt={sdkOutputDesc.colorFormat} " +
                    $"sdkOutputSize={sdkOutputDesc.width}x{sdkOutputDesc.height}");
            }
#endif

            // Pass Unity framework-provided jitter through unchanged to the native SDK.
            if (!TrySetNativeDispatchParams(
                    anfContext,
                    seq,
                    dispatchJitter,
                    effectiveReset,
                    depthFormat,
                    io.preUpscaleResolution,
                    io.postUpscaleResolution))
            {
                return;
            }

            try
            {
                using (var builder = renderGraph.AddUnsafePass<PassData>("ANF Upscale Pass", out var passData))
                {
                    passData.inputColor = io.cameraColor;
                    passData.depth = io.cameraDepth;
                    passData.motionVectors = io.motionVectorColor;
                    passData.outputColor = sdkOutput;
                    passData.sequenceId = seq;
                    passData.renderEventFunc = ANFUpscalerLifecycle.RenderEventFunc;

                    builder.UseTexture(passData.inputColor, AccessFlags.Read);
                    builder.UseTexture(passData.depth, AccessFlags.Read);
                    builder.UseTexture(passData.motionVectors, AccessFlags.Read);
                    builder.UseTexture(passData.outputColor, AccessFlags.Write);

                    builder.AllowPassCulling(false);

                    builder.SetRenderFunc((PassData data, UnsafeGraphContext context) =>
                    {
                        var cmd = CommandBufferHelpers.GetNativeCommandBuffer(context.cmd);

                        // Note: The ANF SDK runs in command-list mode, not immediate-dispatch mode
                        // (AnfTechniqueCreateInfo.flags never sets ANF_TECHNIQUE_CREATE_FLAG_DISPATCH_IMMEDIATE;
                        // see HasSupportedTechniqueCreateInputs in AnfUnityNativeBridge.cpp, which requires
                        // techniqueFlags == 0). AnfDispatchTechnique records its compute work (plus its own
                        // internal pre/post barriers) directly into the same Unity-owned VkCommandBuffer that
                        // IssuePluginCustomBlit hands to the native callback — it does not submit its own
                        // command buffer or require explicit semaphore wait/signal handoff with Unity.
                        // We still MUST ensure outputDesc.clearBuffer = false so Unity does not clear/overwrite
                        // the SDK's output before or after the native write.

                        // Bind each texture as the active render target before passing it as
                        // the dest argument to IssuePluginCustomBlit.  Unity resolves the
                        // dest UnityRenderBuffer pointer only when the texture is currently
                        // bound; without this binding, AccessRenderBufferTexture in the
                        // native bridge receives a null/stale pointer and resolves the wrong
                        // VkImage, causing black output.

                        // Command 0: SetInputColor — bind inputColor so Unity resolves its
                        // UnityRenderBuffer pointer, then pass it as both source and dest so
                        // the native bridge stores it as m_inputColorHandle for the Upscale
                        // command.  commandParam=sequenceId.
                        cmd.SetRenderTarget(data.inputColor);
                        cmd.IssuePluginCustomBlit(data.renderEventFunc, 0, data.inputColor, data.inputColor, data.sequenceId, 0);

                        // Command 1: SetDepthMv — bind motionVectors so Unity resolves its
                        // UnityRenderBuffer pointer, then pass depth as source and motion
                        // vectors as dest.  command=1 (SetDepthMv), commandParam=sequenceId,
                        //
                        cmd.SetRenderTarget(data.motionVectors);
                        cmd.IssuePluginCustomBlit(data.renderEventFunc, 1, data.depth, data.motionVectors, data.sequenceId, 0);

                        // Command 2: Upscale — bind outputColor so Unity resolves its
                        // UnityRenderBuffer pointer, then pass SDK output as dest.  The SDK
                        // writes its upscaled result into sdkOutput which matches the native
                        // ANF_FORMAT_B10G11R11_UFLOAT declaration in AnfBackendAdapter.cpp.
                        // command=2 (Upscale), commandParam=sequenceId.
                        cmd.SetRenderTarget(data.outputColor);
                        cmd.IssuePluginCustomBlit(data.renderEventFunc, 2, data.inputColor, data.outputColor, data.sequenceId, 0);
                    });
                }
            }
            catch (System.Exception ex)
            {
                ANFLogger.LogWarning($"Upscaler: failed to record ANF passes for seq={seq}; aborting prepared native dispatch. {ex.GetType().Name}: {ex.Message}");
                ANFUpscalerLifecycle.NativeApi.AbortDispatch(anfContext.NativeHandle, seq);
                return;
            }

            io.cameraColor = sdkOutput;
        }

        private static bool TrySetNativeDispatchParams(
            ANFUpscalerContext context,
            uint sequenceId,
            Vector2 dispatchJitter,
            bool effectiveReset,
            uint depthFormat,
            Vector2Int preUpscaleResolution,
            Vector2Int postUpscaleResolution)
        {
            if (!context.IsNativeReadyForScheduling)
            {
                ANFLogger.LogWarning($"Upscaler: context lifecycle gate blocks SetDispatchParams/scheduling for seq={sequenceId}.");
                return false;
            }

            int setParamsResult = ANFUpscalerLifecycle.NativeApi.SetDispatchParams(
                context.NativeHandle,
                sequenceId,
                dispatchJitter.x,
                dispatchJitter.y,
                effectiveReset ? 1 : 0,
                depthFormat,
                preUpscaleResolution.x,
                preUpscaleResolution.y,
                postUpscaleResolution.x,
                postUpscaleResolution.y);

            if (setParamsResult != AnfNativeApi.DispatchSuccess)
            {
                ANFLogger.LogWarning($"Upscaler: native dispatch params rejected seq={sequenceId} rc={setParamsResult}; bypassing.");
                return false;
            }

            return true;
        }

        /// <summary>
        /// Maps a Unity <see cref="DepthBits"/> value to the corresponding ANF depth
        /// format constant.  Extracted from <see cref="ValidateFormats"/> so that the
        /// mapping can be exercised by Editor (EditMode) unit tests without requiring a
        /// live <see cref="RenderGraph"/> or native DLL.
        /// </summary>
        /// <param name="bits">The depth-buffer bit depth reported by the texture descriptor.</param>
        /// <param name="format">
        ///   On success, set to <c>_anfFormatD32Float</c> (3) for 32-bit depth or
        ///   <c>_anfFormatD24S8Unorm</c> (4) for 24-bit depth.
        ///   On failure, set to <c>0</c>.
        /// </param>
        /// <returns>
        ///   <c>true</c> when <paramref name="bits"/> is <see cref="DepthBits.Depth32"/> or
        ///   <see cref="DepthBits.Depth24"/>; <c>false</c> for any other value.
        /// </returns>
        internal static bool TryGetAnfDepthFormat(DepthBits bits, out uint format)
        {
            if (bits == DepthBits.Depth32)
            {
                format = _anfFormatD32Float;
                return true;
            }

            if (bits == DepthBits.Depth24)
            {
                format = _anfFormatD24S8Unorm;
                return true;
            }

            format = 0;
            return false;
        }

        internal static Vector2 GetDispatchJitter(Vector2 subpixelJitter)
        {
            // Core 17.6 and 17.7 supply pipeline-space jitter in UpscalingIO.subpixelJitter.
            // On-device validation shows the ANF SDK expects the X axis in the
            // opposite convention while preserving Y. Keep that Unity-to-SDK
            // conversion explicit and testable at the managed/native dispatch boundary.
            return new Vector2(-subpixelJitter.x, subpixelJitter.y);
        }

        internal static bool ValidateUnsupportedPath(int numActiveViews, DynamicResolutionType? dynamicResolution, Vector2Int preUpscaleResolution, Vector2Int postUpscaleResolution, out string reason, out string warningCategory)
        {
            if (numActiveViews != 1)
            {
                reason = $"XR/multi-view is not supported (numActiveViews={numActiveViews})";
                warningCategory = "multi-view";
                return false;
            }

            if (dynamicResolution.HasValue)
            {
                reason = $"dynamic resolution is not supported (type={dynamicResolution.Value})";
                warningCategory = "dynamic-resolution";
                return false;
            }

            if (preUpscaleResolution.x <= 0 || preUpscaleResolution.y <= 0 ||
                postUpscaleResolution.x <= 0 || postUpscaleResolution.y <= 0)
            {
                reason = $"invalid nonpositive dimensions pre={preUpscaleResolution} post={postUpscaleResolution}";
                warningCategory = "nonpositive-dimensions";
                return false;
            }

            if ((postUpscaleResolution.x & 1) != 0 || (postUpscaleResolution.y & 1) != 0)
            {
                reason = $"odd post-upscale dimensions post={postUpscaleResolution}";
                warningCategory = "odd-post-dimensions";
                return false;
            }

            if (postUpscaleResolution.x != preUpscaleResolution.x * 2 ||
                postUpscaleResolution.y != preUpscaleResolution.y * 2)
            {
                reason = $"non-exact-2x dimensions pre={preUpscaleResolution} post={postUpscaleResolution}";
                warningCategory = "non-exact-2x";
                return false;
            }

            reason = null;
            warningCategory = null;
            return true;
        }

        internal bool IsInputColorFormatSupported(GraphicsFormat colorFormat)
        {
            if (colorFormat == GraphicsFormat.B10G11R11_UFloatPack32)
            {
                return true;
            }

            LogValidationWarningOnce(
                $"input-color:{colorFormat}",
                $"Invalid input color format {colorFormat}. Expected B10G11R11_UFloat.");
            return false;
        }

        private void LogValidationWarningOnce(string key, string message)
        {
            if (m_LoggedValidationWarnings.Add(key))
            {
                ANFLogger.LogWarning(message);
            }
        }

        private void LogNativeInitializationFailureOnce(ANFUpscalerContext context)
        {
            string category = context.NativeInitializationFailureCategory ?? "unavailable";
            string reason = context.NativeInitializationFailureMessage ?? "ANF SDK handle/render event is not initialised";
            LogValidationWarningOnce($"native-init:{category}", $"Upscaler: {reason}; bypassing.");
        }

        private void RecordRetiredNativeHandleCleanupPass(RenderGraph renderGraph)
        {
            if (!ANFUpscalerLifecycle.HasRetiredNativeHandles)
            {
                return;
            }

            // Unity Core 17.6 and 17.7 both call DestroyNativeContext from
            // PluginUpscalerContext.Cleanup and then immediately clear m_NativeContext. A cleanup
            // callback without a CommandBuffer therefore cannot be the final owner of a handle.
            // Use a non-cullable unsafe pass to drain the separate retirement queue through the
            // executing RenderGraph command buffer, even if ANF is otherwise bypassed this frame.
            using (var builder = renderGraph.AddUnsafePass<RetiredNativeCleanupPassData>(
                       "ANF Retired Native Handle Cleanup",
                       out _))
            {
                builder.AllowPassCulling(false);
                builder.SetRenderFunc((RetiredNativeCleanupPassData data, UnsafeGraphContext context) =>
                {
                    var cmd = CommandBufferHelpers.GetNativeCommandBuffer(context.cmd);
                    ANFUpscalerLifecycle.ScheduleRetiredNativeHandleCleanup(cmd);
                });
            }
        }

        private bool ValidateFormats(RenderGraph renderGraph, UpscalingIO io, out uint depthFormat)
        {
            depthFormat = _anfFormatD32Float;

            var colorDesc = renderGraph.GetTextureDesc(io.cameraColor);
            if (!IsInputColorFormatSupported(colorDesc.colorFormat))
            {
                return false;
            }

            var depthDesc = renderGraph.GetTextureDesc(io.cameraDepth);
            if (!TryGetAnfDepthFormat(depthDesc.depthBufferBits, out depthFormat))
            {
                LogValidationWarningOnce(
                    $"depth:{depthDesc.depthBufferBits}",
                    $"Invalid depth format. Expected 32-bit or 24-bit depth; got {depthDesc.depthBufferBits}. Falling back to bypass blit.");
                return false;
            }

            var mvDesc = renderGraph.GetTextureDesc(io.motionVectorColor);
            if (mvDesc.colorFormat != GraphicsFormat.R16G16_SFloat)
            {
                LogValidationWarningOnce(
                    $"motion-vectors:{mvDesc.colorFormat}",
                    $"Invalid motion vector format {mvDesc.colorFormat}. Expected R16G16_SFloat.");
                return false;
            }

            // Log format validation success (throttled) so we can confirm formats are correct.
#if UNITY_EDITOR || DEBUG
            if (Time.frameCount % 60 == 0 && ANFLogger.IsEnabled(AnfLogLevel.Trace))
            {
                ANFLogger.LogTrace(
                    $"ValidateFormats OK: " +
                    $"color={colorDesc.colorFormat} " +
                    $"depth={depthDesc.depthBufferBits}(anfFmt={depthFormat}) " +
                    $"mv={mvDesc.colorFormat}");
            }
#endif

            return true;
        }

        private sealed class RetiredNativeCleanupPassData
        {
        }

        private class PassData
        {
            public TextureHandle inputColor;
            public TextureHandle depth;
            public TextureHandle motionVectors;
            public TextureHandle outputColor;
            public uint sequenceId;
            public IntPtr renderEventFunc;
        }
    }

    internal sealed class ANFUpscalerNativeContextRef
    {
        internal IntPtr Handle;
    }

    internal sealed class ANFUpscalerContext : PluginUpscalerContext<ANFUpscalerNativeContextRef, ANFUpscalerOptions>, IUpscalerContext
    {
        private static long s_NextSequenceId;

        private bool _cleanupRequested;
        private bool _nativeInitializationFailed;
        private string _nativeInitializationFailureCategory;
        private string _nativeInitializationFailureMessage;

        internal IntPtr NativeHandle => m_NativeContext?.Handle ?? IntPtr.Zero;
        internal bool IsNativeReadyForScheduling => !_cleanupRequested && NativeHandle != IntPtr.Zero;
        internal bool IsTerminallyInert => _nativeInitializationFailed;
        internal string NativeInitializationFailureCategory => _nativeInitializationFailureCategory;
        internal string NativeInitializationFailureMessage => _nativeInitializationFailureMessage;

        public ANFUpscalerContext(Vector2Int displayResolution)
            : base(displayResolution)
        {
            m_NativeContext = new ANFUpscalerNativeContextRef();
            ANFLogger.LogInfo($"Upscaler context: created for displayResolution={displayResolution}; native initialization deferred.");
        }

        internal static uint AllocateSequenceId()
        {
            // Native pending-dispatch lookup is currently keyed by sequence id only.
            // Allocate process-wide monotonic ids so multiple camera contexts cannot
            // overwrite each other's sequence 0/1/... entries before Phase A4 native
            // registry hardening.
            return unchecked((uint)System.Threading.Interlocked.Increment(ref s_NextSequenceId));
        }

        public new bool IsValidForOptions(UpscalerOptions options)
        {
            return (options == null || options is ANFUpscalerOptions) && !_cleanupRequested;
        }

        bool IUpscalerContext.IsValidForOptions(UpscalerOptions options)
        {
            return IsValidForOptions(options);
        }

        protected override bool ValidateOptions(ANFUpscalerOptions options)
        {
            return !_cleanupRequested;
        }

        internal bool EnsureNativeInitialized(string reason)
        {
            if (_nativeInitializationFailed)
            {
                return false;
            }

            if (_cleanupRequested)
            {
                ANFLogger.LogWarning($"Upscaler context: cleanup was already requested; lazy init skipped for {reason}.");
                return false;
            }

            _nativeInitializationFailureCategory = null;
            _nativeInitializationFailureMessage = null;
            m_NativeContext ??= new ANFUpscalerNativeContextRef();

            if (m_NativeContext.Handle != IntPtr.Zero)
            {
                if (TryEnsureRenderEventFunc(reason, out string renderEventFailure))
                {
                    return true;
                }

                MarkNativeInitializationFailure("render-event-function", renderEventFailure, terminal: true);
                RetireFailedNativeHandle();
                return false;
            }

            ANFUpscalerLifecycle.AssertMainThread($"Context.EnsureNativeInitialized:{reason}");

            if (!ANFUpscalerLifecycle.IsGraphicsApiSupported(out var graphicsApi))
            {
                bool graphicsDeviceReady = ANFUpscalerLifecycle.IsGraphicsDeviceReady(graphicsApi);
                string failureCategory = graphicsDeviceReady ? "unsupported-graphics-api" : "graphics-device-not-ready";
                string failureMessage = graphicsDeviceReady
                    ? $"unsupported graphics API {graphicsApi}; ANF requires Vulkan"
                    : $"graphics device is not ready ({graphicsApi}); ANF initialization will be retried";
                MarkNativeInitializationFailure(failureCategory, failureMessage, terminal: graphicsDeviceReady);
                return false;
            }

            ANFLogger.LogInfo($"Upscaler context: lazy native init attempt ({reason}).");
            int initResult;
            IntPtr handle;
            try
            {
                initResult = ANFUpscalerLifecycle.NativeApi.Initialise(out handle);
            }
            catch (Exception exception)
            {
                MarkNativeInitializationFailure(
                    "initialise",
                    $"AnfInitialise threw {exception.GetType().Name}: {exception.Message}",
                    terminal: true);
                return false;
            }

            if (initResult != 0 || handle == IntPtr.Zero)
            {
                MarkNativeInitializationFailure(
                    "initialise",
                    $"AnfInitialise returned {initResult} (handle={handle})",
                    terminal: true);
                return false;
            }

            m_NativeContext.Handle = handle;
            int enabledResult;
            try
            {
                enabledResult = ANFUpscalerLifecycle.NativeApi.SetEnabled(m_NativeContext.Handle, 1);
            }
            catch (Exception exception)
            {
                MarkNativeInitializationFailure(
                    "set-enabled",
                    $"AnfSetEnabled threw {exception.GetType().Name}: {exception.Message}",
                    terminal: true);
                RetireFailedNativeHandle();
                return false;
            }

            if (enabledResult != 0)
            {
                MarkNativeInitializationFailure(
                    "set-enabled",
                    $"AnfSetEnabled returned {enabledResult}",
                    terminal: true);
                RetireFailedNativeHandle();
                return false;
            }

            if (!TryEnsureRenderEventFunc(reason, out string initializedRenderEventFailure))
            {
                MarkNativeInitializationFailure("render-event-function", initializedRenderEventFailure, terminal: true);
                RetireFailedNativeHandle();
                return false;
            }

            ANFLogger.LogInfo($"Upscaler context: lazy init succeeded (handle={m_NativeContext.Handle}).");
            return true;
        }

        private void MarkNativeInitializationFailure(string category, string message, bool terminal)
        {
            _nativeInitializationFailureCategory = category;
            _nativeInitializationFailureMessage = message;
            _nativeInitializationFailed = terminal;
        }

        private static bool TryEnsureRenderEventFunc(string reason, out string failureMessage)
        {
            try
            {
                if (ANFUpscalerLifecycle.EnsureRenderEventFunc(reason) != IntPtr.Zero)
                {
                    failureMessage = null;
                    return true;
                }

                failureMessage = "native render-event function is unavailable";
            }
            catch (Exception exception)
            {
                failureMessage = $"native render-event function lookup threw {exception.GetType().Name}: {exception.Message}";
            }

            return false;
        }

        private void RetireFailedNativeHandle()
        {
            ShutdownNative(
                ANFUpscalerLifecycle.ShutdownReason.ContextCleanup,
                terminal: true,
                fromCleanupCallback: false,
                cmd: null,
                nativeContext: m_NativeContext,
                markContextCleanup: false,
                suppressMissingCommandBufferWarning: true);
        }

        protected override void DestroyNativeContext(CommandBuffer cmd, ANFUpscalerNativeContextRef nativeContext)
        {
            ShutdownNative(ANFUpscalerLifecycle.ShutdownReason.ContextCleanup, terminal: true, fromCleanupCallback: true, cmd: cmd, nativeContext);
        }

        internal bool ShutdownNative(ANFUpscalerLifecycle.ShutdownReason reason, bool terminal, bool fromCleanupCallback = false)
        {
            return ShutdownNative(reason, terminal, fromCleanupCallback, null, m_NativeContext);
        }

        internal bool ShutdownNative(ANFUpscalerLifecycle.ShutdownReason reason, bool terminal, bool fromCleanupCallback, CommandBuffer cmd)
        {
            return ShutdownNative(reason, terminal, fromCleanupCallback, cmd, m_NativeContext);
        }

        private bool ShutdownNative(
            ANFUpscalerLifecycle.ShutdownReason reason,
            bool terminal,
            bool fromCleanupCallback,
            CommandBuffer cmd,
            ANFUpscalerNativeContextRef nativeContext,
            bool markContextCleanup = true,
            bool suppressMissingCommandBufferWarning = false)
        {
            ANFUpscalerLifecycle.AssertMainThread($"Context.ShutdownNative:{reason}");

            IntPtr liveHandle = nativeContext?.Handle ?? IntPtr.Zero;
            bool hadHandle = liveHandle != IntPtr.Zero;
            bool cleanupEventFuncAvailable;
            bool currentHandleScheduled = ANFUpscalerLifecycle.TryScheduleCleanupEvents(
                cmd, liveHandle, out cleanupEventFuncAvailable);

            if (_cleanupRequested && !hadHandle)
            {
                return false;
            }

            if (!hadHandle)
            {
                if (terminal && markContextCleanup)
                {
                    _cleanupRequested = true;
                }
                ANFLogger.LogInfo($"Upscaler context: shutdown no-op reason={reason} terminal={terminal}; no handle present.");
                return false;
            }

            var handle = liveHandle;
            if (!currentHandleScheduled)
            {
                if (cmd == null)
                {
                    string ownership = terminal ? "queued for deferred cleanup" : "still owned by this context";
                    string message = $"Upscaler context: Cleanup/Shutdown called without CommandBuffer; native handle {ownership} handle={handle}.";
                    if (suppressMissingCommandBufferWarning || ANFUpscalerLifecycle.ShouldDowngradeNullCommandBufferShutdown(reason))
                    {
                        ANFLogger.LogInfo(message);
                    }
                    else
                    {
                        ANFLogger.LogWarning(message);
                    }
                }
                else if (!cleanupEventFuncAvailable)
                {
                    string ownership = terminal ? "queued for deferred cleanup" : "remains owned by this context";
                    ANFLogger.LogWarning($"Upscaler context: cleanup event function unavailable; native handle {ownership} handle={handle}.");
                }

                if (terminal)
                {
                    ANFUpscalerLifecycle.RetireNativeHandle(handle);
                    if (nativeContext != null)
                    {
                        nativeContext.Handle = IntPtr.Zero;
                    }
                    if (markContextCleanup)
                    {
                        _cleanupRequested = true;
                    }
                }

                return false;
            }

            if (nativeContext != null)
            {
                nativeContext.Handle = IntPtr.Zero;
            }

            if (markContextCleanup)
            {
                _cleanupRequested = terminal || _cleanupRequested;
            }
            ANFLogger.LogInfo($"Upscaler context: native destroy requested reason={reason} terminal={terminal} cleanupCallback={fromCleanupCallback} handle={handle}.");
            return true;
        }
    }

}
#endif

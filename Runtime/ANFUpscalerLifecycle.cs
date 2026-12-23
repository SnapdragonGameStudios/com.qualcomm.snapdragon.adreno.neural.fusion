//=============================================================================
//
// Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries. 
// SPDX-License-Identifier: BSD-3-Clause-Clear
//
//=============================================================================

#if ANF_CORE_17_7 || (ANF_CORE_17_6 && ENABLE_UPSCALER_FRAMEWORK)
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Threading;
using UnityEngine;
using UnityEngine.Rendering;

#if UNITY_EDITOR
using UnityEditor;
#endif

namespace Qualcomm.ANF.Runtime
{
    internal enum AnfDeviceSupport : int
    {
        NotReady = -1,
        NotSupported = 0,
        Supported = 1,
        ProbeFailed = 2,
    }

    internal interface IAnfNativeApi
    {
        AnfDeviceSupport QueryDeviceSupport();
        int Initialise(out IntPtr handle);
        int SetEnabled(IntPtr handle, int enabled);
        int SetDispatchParams(IntPtr handle, uint sequenceId, float jitterX, float jitterY, int reset, uint depthFormat, int inputWidth, int inputHeight, int outputWidth, int outputHeight);
        void AbortDispatch(IntPtr handle, uint sequenceId);
        IntPtr GetRenderEventFunc();
        IntPtr GetCleanupEventFunc();
    }

    internal sealed class AnfNativeApi : IAnfNativeApi
    {
        private const string LibraryName = "anf_unity";

        [DllImport(LibraryName, EntryPoint = "AnfQueryDeviceSupport")]
        private static extern int AnfQueryDeviceSupportNative();

        [DllImport(LibraryName, EntryPoint = "AnfInitialise")]
        private static extern int AnfInitialise(out IntPtr handle);


        [DllImport(LibraryName, EntryPoint = "AnfSetEnabled")]
        private static extern int AnfSetEnabled(IntPtr handle, int enabled);

        internal const int DispatchSuccess = 0;
        internal const int DispatchEntryPointMissing = int.MinValue;

        [StructLayout(LayoutKind.Sequential)]
        private struct AnfDispatchParams
        {
            public uint sequenceId;
            public float jitterX;
            public float jitterY;
            public int reset;
            public uint depthFormat;
            public uint inputWidth;
            public uint inputHeight;
            public uint outputWidth;
            public uint outputHeight;
            public uint techniqueId;
            public uint clientApi;
            public uint maxInFlight;
            public uint techniqueFlags;
        }

        [DllImport(LibraryName, EntryPoint = "AnfSetDispatchParams")]
        private static extern int AnfSetDispatchParamsNative(IntPtr handle, ref AnfDispatchParams dispatchParams);

        [DllImport(LibraryName, EntryPoint = "AnfAbortDispatch")]
        private static extern void AnfAbortDispatch(IntPtr handle, uint sequenceId);

        [DllImport(LibraryName, EntryPoint = "AnfGetRenderEventFunc")]
        private static extern IntPtr AnfGetRenderEventFunc();

        [DllImport(LibraryName, EntryPoint = "AnfGetCleanupEventFunc")]
        private static extern IntPtr AnfGetCleanupEventFunc();

        public AnfDeviceSupport QueryDeviceSupport()
        {
            return (AnfDeviceSupport)AnfQueryDeviceSupportNative();
        }

        public int Initialise(out IntPtr handle) => AnfInitialise(out handle);

        public int SetEnabled(IntPtr handle, int enabled) => AnfSetEnabled(handle, enabled);

        public int SetDispatchParams(IntPtr handle, uint sequenceId, float jitterX, float jitterY, int reset, uint depthFormat, int inputWidth, int inputHeight, int outputWidth, int outputHeight)
        {
            try
            {
                var p = new AnfDispatchParams
                {
                    sequenceId = sequenceId,
                    jitterX = jitterX,
                    jitterY = jitterY,
                    reset = reset,
                    depthFormat = depthFormat,
                    inputWidth = (uint)inputWidth,
                    inputHeight = (uint)inputHeight,
                    outputWidth = (uint)outputWidth,
                    outputHeight = (uint)outputHeight,
                    techniqueId = 0,
                    clientApi = 0,
                    // Unity rotates through three graphics command buffers on the target device.
                    // Give ANF a matching number of internal in-flight slots so a later frame
                    // cannot reuse technique resources while an earlier dispatch is still queued.
                    maxInFlight = 3,
                    techniqueFlags = 0,
                };
                return AnfSetDispatchParamsNative(handle, ref p);
            }
            catch (EntryPointNotFoundException)
            {
                ANFLogger.LogWarning("Upscaler: native AnfSetDispatchParams is unavailable; bypassing ANF.");
                return DispatchEntryPointMissing;
            }
        }

        public void AbortDispatch(IntPtr handle, uint sequenceId)
        {
            try { AnfAbortDispatch(handle, sequenceId); }
            catch (EntryPointNotFoundException) { }
        }

        public IntPtr GetRenderEventFunc() => AnfGetRenderEventFunc();

        public IntPtr GetCleanupEventFunc()
        {
            try { return AnfGetCleanupEventFunc(); }
            catch (EntryPointNotFoundException) { return IntPtr.Zero; }
        }
    }

    internal static class ANFUpscalerLifecycle
    {
        internal enum ShutdownReason
        {
            SubsystemRegistration,
            RenderPipelineDisposed,
            RenderPipelineReconcile,
            ExitingPlayMode,
            ExitingEditMode,
            BeforeAssemblyReload,
            ApplicationQuitting,
            DirectDispose,
            ContextCleanup,
            NonTerminalReinit,
            TestReset,
        }

        private static readonly object s_Gate = new object();
        private static readonly List<IntPtr> s_RetiredNativeHandles = new List<IntPtr>();
        private static IAnfNativeApi s_NativeApi = new AnfNativeApi();
        private static IntPtr s_RenderEventFunc = IntPtr.Zero;
        private static int s_MainThreadId;
        private static bool s_Subscribed;
        private static bool s_BypassGraphicsApiCheckForTests;
        private static int s_LastReportedRetiredNativeHandleCount;
#if UNITY_EDITOR || DEBUG
        private static GraphicsDeviceType? s_GraphicsDeviceTypeOverrideForTests;
#endif
        private static int s_SubscriptionSetupCount;

        internal static Action<CommandBuffer, IntPtr, int, IntPtr> CleanupEventSchedulerForTests;
#if UNITY_EDITOR || DEBUG
        internal static int RetiredNativeHandleCountForTests => s_RetiredNativeHandles.Count;
        internal static bool IsNativeHandleRetiredForTests(IntPtr handle) => s_RetiredNativeHandles.Contains(handle);
#endif

        internal static bool HasRetiredNativeHandles => s_RetiredNativeHandles.Count > 0;
        internal static IAnfNativeApi NativeApi => s_NativeApi;
        internal static IntPtr RenderEventFunc => s_RenderEventFunc;
        internal static bool BypassGraphicsApiCheckForTests => s_BypassGraphicsApiCheckForTests;
        internal static int SubscriptionSetupCount { get { lock (s_Gate) { return s_SubscriptionSetupCount; } } }

        internal static bool IsGraphicsApiSupported(out GraphicsDeviceType graphicsApi)
        {
#if UNITY_EDITOR || DEBUG
            graphicsApi = s_GraphicsDeviceTypeOverrideForTests ?? SystemInfo.graphicsDeviceType;
#else
            graphicsApi = SystemInfo.graphicsDeviceType;
#endif
            return s_BypassGraphicsApiCheckForTests || graphicsApi == GraphicsDeviceType.Vulkan;
        }

        internal static bool IsGraphicsDeviceReady(GraphicsDeviceType graphicsApi)
        {
            return graphicsApi != GraphicsDeviceType.Null &&
                   !string.Equals(graphicsApi.ToString(), "Unknown", StringComparison.Ordinal);
        }

        internal static bool IsAndroidPlayerOrTestBypass
        {
            get
            {
#if UNITY_EDITOR || DEBUG
                if (s_BypassGraphicsApiCheckForTests)
                {
                    return true;
                }
#endif
                return Application.platform == RuntimePlatform.Android;
            }
        }
        internal static int CurrentGeneration => 0;
        internal static long NextOrder => 0;
        internal static int TrackedInstanceCount => 0;
        internal static int TrackedContextCount => 0;
        internal static int ExpectedShutdownBypassEligibleCount => 0;

        internal static bool CanInstanceSchedule(ANFUpscaler instance) => true;
        internal static bool CanContextSchedule(ANFUpscalerContext context) => true;

        internal static void RegisterInstance(ANFUpscaler instance)
        {
            EnsureMainThreadCaptured();
            EnsureSubscribed();
        }

        internal static void UnregisterInstance(ANFUpscaler instance)
        {
            ZeroRenderEventFuncIfNoLiveHandles("UnregisterInstance");
        }

        internal static void RegisterContext(ANFUpscalerContext context, out int generation, out long order)
        {
            generation = 0;
            order = 0;
            EnsureMainThreadCaptured();
            EnsureSubscribed();
        }

        internal static void UnregisterContext(ANFUpscalerContext context)
        {
            ZeroRenderEventFuncIfNoLiveHandles("UnregisterContext");
        }

        internal static void EnsureSubscribed()
        {
            EnsureMainThreadCaptured();
            if (s_Subscribed)
            {
                return;
            }

            RenderPipelineManager.activeRenderPipelineDisposed -= OnActiveRenderPipelineDisposed;
            RenderPipelineManager.activeRenderPipelineDisposed += OnActiveRenderPipelineDisposed;
#if UNITY_EDITOR
            EditorApplication.playModeStateChanged -= OnPlayModeStateChanged;
            EditorApplication.playModeStateChanged += OnPlayModeStateChanged;
            AssemblyReloadEvents.beforeAssemblyReload -= OnBeforeAssemblyReload;
            AssemblyReloadEvents.beforeAssemblyReload += OnBeforeAssemblyReload;
#endif
            Application.quitting -= OnApplicationQuitting;
            Application.quitting += OnApplicationQuitting;
            lock (s_Gate)
            {
                s_SubscriptionSetupCount++;
                s_Subscribed = true;
            }
            ANFLogger.LogInfo("Upscaler lifecycle: subscribed lifecycle hooks.");
        }

        internal static void SubsystemRegistrationReset()
        {
            EnsureMainThreadCaptured();
            ANFUpscaler.ResetDeviceSupportCache();
            WarnIfRetiredNativeHandlesRemain(
                "SubsystemRegistrationReset",
                "no command buffer is available; retaining ownership in the lifecycle retirement queue");
            lock (s_Gate)
            {
                s_RenderEventFunc = IntPtr.Zero;
                s_Subscribed = false;
                s_SubscriptionSetupCount = 0;
            }
            ANFLogger.LogInfo("Upscaler lifecycle: SubsystemRegistration reset completed; pending retired handles remain owned until a cleanup event is scheduled.");
        }

        internal static IntPtr EnsureRenderEventFunc(string reason)
        {
            AssertMainThread($"EnsureRenderEventFunc:{reason}");
            if (s_RenderEventFunc != IntPtr.Zero)
            {
                return s_RenderEventFunc;
            }

            s_RenderEventFunc = s_NativeApi.GetRenderEventFunc();
            ANFLogger.LogInfo($"Upscaler lifecycle: render-event function fetched/refetched for {reason}: {s_RenderEventFunc}.");
            return s_RenderEventFunc;
        }

        internal static void RetireNativeHandle(IntPtr handle)
        {
            AssertMainThread("RetireNativeHandle");
            if (handle == IntPtr.Zero || s_RetiredNativeHandles.Contains(handle))
            {
                return;
            }

            // PluginUpscalerContext.Cleanup clears its managed context immediately after
            // DestroyNativeContext returns, so keep unscheduled handles outside that field.
            s_RetiredNativeHandles.Add(handle);
        }

        internal static bool TryScheduleCleanupEvents(
            CommandBuffer cmd,
            IntPtr currentHandle,
            out bool cleanupEventFuncAvailable)
        {
            AssertMainThread("TryScheduleCleanupEvents");
            cleanupEventFuncAvailable = false;
            if (cmd == null)
            {
                return false;
            }

            bool hasRetiredHandles = s_RetiredNativeHandles.Count > 0;
            if (currentHandle == IntPtr.Zero && !hasRetiredHandles)
            {
                return false;
            }

            IntPtr cleanupEventFunc;
            try
            {
                cleanupEventFunc = s_NativeApi.GetCleanupEventFunc();
            }
            catch (Exception exception)
            {
                if (currentHandle == IntPtr.Zero && hasRetiredHandles)
                {
                    WarnIfRetiredNativeHandlesRemain(
                        "RenderGraph cleanup pass",
                        $"native cleanup event lookup failed ({exception.GetType().Name}); retaining ownership in the lifecycle retirement queue");
                }
                return false;
            }

            if (cleanupEventFunc == IntPtr.Zero)
            {
                if (currentHandle == IntPtr.Zero && hasRetiredHandles)
                {
                    WarnIfRetiredNativeHandlesRemain(
                        "RenderGraph cleanup pass",
                        "the native cleanup event function is unavailable; retaining ownership in the lifecycle retirement queue");
                }
                return false;
            }

            cleanupEventFuncAvailable = true;
            bool currentHandleIsRetired = currentHandle != IntPtr.Zero && s_RetiredNativeHandles.Contains(currentHandle);
            ScheduleRetiredNativeHandles(cmd, cleanupEventFunc);

            if (currentHandle == IntPtr.Zero)
            {
                return false;
            }

            if (!currentHandleIsRetired)
            {
                ScheduleCleanupEvent(cmd, cleanupEventFunc, currentHandle);
            }
            return true;
        }

        internal static int ScheduleRetiredNativeHandleCleanup(CommandBuffer cmd)
        {
            AssertMainThread("ScheduleRetiredNativeHandleCleanup");
            if (cmd == null || s_RetiredNativeHandles.Count == 0)
            {
                return 0;
            }

            IntPtr cleanupEventFunc;
            try
            {
                cleanupEventFunc = s_NativeApi.GetCleanupEventFunc();
            }
            catch (Exception exception)
            {
                WarnIfRetiredNativeHandlesRemain(
                    "RenderGraph cleanup pass",
                    $"native cleanup event lookup failed ({exception.GetType().Name}); retaining ownership in the lifecycle retirement queue");
                return 0;
            }

            if (cleanupEventFunc == IntPtr.Zero)
            {
                WarnIfRetiredNativeHandlesRemain(
                    "RenderGraph cleanup pass",
                    "the native cleanup event function is unavailable; retaining ownership in the lifecycle retirement queue");
                return 0;
            }

            return ScheduleRetiredNativeHandles(cmd, cleanupEventFunc);
        }

        private static int ScheduleRetiredNativeHandles(CommandBuffer cmd, IntPtr cleanupEventFunc)
        {
            int scheduledCount = 0;
            while (s_RetiredNativeHandles.Count > 0)
            {
                IntPtr retiredHandle = s_RetiredNativeHandles[0];
                ScheduleCleanupEvent(cmd, cleanupEventFunc, retiredHandle);
                s_RetiredNativeHandles.RemoveAt(0);
                scheduledCount++;
            }

            if (s_RetiredNativeHandles.Count == 0)
            {
                s_LastReportedRetiredNativeHandleCount = 0;
            }
            return scheduledCount;
        }

        private static void ScheduleCleanupEvent(CommandBuffer cmd, IntPtr cleanupEventFunc, IntPtr handle)
        {
            var scheduler = CleanupEventSchedulerForTests;
            if (scheduler != null)
            {
                scheduler(cmd, cleanupEventFunc, 0, handle);
            }
            else
            {
                cmd.IssuePluginEventAndData(cleanupEventFunc, 0, handle);
            }
        }

        internal static AnfDeviceSupport QueryDeviceSupport(out string failureReason)
        {
            try
            {
                failureReason = null;
                return s_NativeApi.QueryDeviceSupport();
            }
            catch (EntryPointNotFoundException exception)
            {
                failureReason = $"native device-support query is unavailable ({exception.GetType().Name}).";
                return AnfDeviceSupport.NotSupported;
            }
            catch (DllNotFoundException exception)
            {
                failureReason = $"native plugin library is unavailable ({exception.GetType().Name}).";
                return AnfDeviceSupport.NotSupported;
            }
        }

        internal static bool TryProbeNativePlugin(out string failureReason)
        {
            try
            {
                IntPtr renderEventFunc = s_RenderEventFunc;
                if (renderEventFunc == IntPtr.Zero)
                {
                    renderEventFunc = s_NativeApi.GetRenderEventFunc();
                    if (renderEventFunc != IntPtr.Zero)
                    {
                        s_RenderEventFunc = renderEventFunc;
                    }
                }

                if (renderEventFunc == IntPtr.Zero)
                {
                    failureReason = "native render-event entry point returned a null function pointer.";
                    return false;
                }

                if (s_NativeApi.GetCleanupEventFunc() == IntPtr.Zero)
                {
                    failureReason = "native cleanup-event entry point returned a null function pointer.";
                    return false;
                }

                failureReason = null;
                return true;
            }
            catch (Exception exception)
            {
                failureReason = $"native plugin entry-point probe failed ({exception.GetType().Name}: {exception.Message}).";
                return false;
            }
        }

        internal static void ShutdownAll(ShutdownReason reason, bool terminal, int? generationGuard = null, long? createdBeforeOrEqual = null, bool prune = true)
        {
            if (terminal)
            {
                ZeroRenderEventFuncIfNoLiveHandles($"terminal {reason}");
            }
        }

        internal static void ShutdownAllContexts(ShutdownReason reason, bool terminal, int? generationGuard = null, long? createdBeforeOrEqual = null, bool prune = true)
        {
            if (terminal)
            {
                ZeroRenderEventFuncIfNoLiveHandles($"terminal-contexts {reason}");
            }
        }

        internal static void ShutdownContextsOwnedBy(ANFUpscaler owner, ShutdownReason reason, bool terminal)
        {
            if (terminal)
            {
                ZeroRenderEventFuncIfNoLiveHandles($"terminal-owned-contexts {reason}");
            }
        }

        internal static void AssertMainThread(string operation)
        {
            EnsureMainThreadCaptured();
            if (Thread.CurrentThread.ManagedThreadId == s_MainThreadId)
            {
                return;
            }

            string message = $"ANF lifecycle native operation '{operation}' attempted off Unity main thread (current={Thread.CurrentThread.ManagedThreadId}, main={s_MainThreadId}).";
            Debug.Assert(false, message);
            throw new InvalidOperationException(message);
        }

        private static void EnsureMainThreadCaptured()
        {
            Interlocked.CompareExchange(ref s_MainThreadId, Thread.CurrentThread.ManagedThreadId, 0);
        }

        // Lifecycle callbacks do not provide a CommandBuffer, so their only safe option is to
        // preserve the queue and report its size. If Unity unloads this managed domain before a
        // later RenderGraph frame, the warning is the explicit report that those handles could
        // not be drained; never clear them silently here.
        private static void WarnIfRetiredNativeHandlesRemain(string reason, string ownershipNote)
        {
            int count = s_RetiredNativeHandles.Count;
            if (count == 0)
            {
                s_LastReportedRetiredNativeHandleCount = 0;
                return;
            }

            if (s_LastReportedRetiredNativeHandleCount == count)
            {
                return;
            }

            ANFLogger.LogWarning(
                $"Upscaler lifecycle: {reason} could not schedule destruction for {count} retired native ANF handle(s); {ownershipNote}.");
            s_LastReportedRetiredNativeHandleCount = count;
        }

        private static void OnActiveRenderPipelineDisposed()
        {
            ZeroRenderEventFuncIfNoLiveHandles("RenderPipelineDisposed");
        }

        internal static bool TryGetActiveExpectedTerminalShutdown(out long token, out ShutdownReason reason)
        {
            token = 0;
            reason = default;
            return false;
        }

        internal static bool IsExpectedShutdownTokenActive(long token) => false;

        internal static bool IsExpectedLifecycleShutdownReason(ShutdownReason reason)
        {
            return reason == ShutdownReason.ExitingPlayMode ||
                   reason == ShutdownReason.ExitingEditMode ||
                   reason == ShutdownReason.BeforeAssemblyReload ||
                   reason == ShutdownReason.ApplicationQuitting ||
                   reason == ShutdownReason.SubsystemRegistration;
        }

        internal static bool ShouldDowngradeNullCommandBufferShutdown(ShutdownReason reason)
        {
            return IsExpectedLifecycleShutdownReason(reason);
        }

        internal static bool CanCreateExpectedShutdownBypass(ANFUpscaler instance, long token, out ShutdownReason reason)
        {
            reason = default;
            return false;
        }

        private static long BeginExpectedTerminalShutdown(ShutdownReason reason)
        {
            return 0;
        }

        private static void ClearExpectedTerminalShutdown()
        {
        }

        internal static void ShutdownPipelineGeneration(int generation, long cutoff)
        {
            ZeroRenderEventFuncIfNoLiveHandles("ShutdownPipelineGeneration");
        }

#if UNITY_EDITOR
        private static void OnPlayModeStateChanged(PlayModeStateChange change)
        {
            if (change == PlayModeStateChange.ExitingPlayMode || change == PlayModeStateChange.ExitingEditMode)
            {
                ZeroRenderEventFuncIfNoLiveHandles($"PlayMode:{change}");
            }
        }

        private static void OnBeforeAssemblyReload()
        {
            ZeroRenderEventFuncIfNoLiveHandles("BeforeAssemblyReload");
        }
#endif

        private static void OnApplicationQuitting()
        {
            ZeroRenderEventFuncIfNoLiveHandles("ApplicationQuitting");
        }

        private static void ZeroRenderEventFuncIfNoLiveHandles(string reason)
        {
            WarnIfRetiredNativeHandlesRemain(
                reason,
                "the lifecycle callback has no command buffer; retaining ownership in the lifecycle retirement queue while this managed domain remains loaded");
            lock (s_Gate)
            {
                if (s_RenderEventFunc != IntPtr.Zero)
                {
                    ANFLogger.LogInfo($"Upscaler lifecycle: zeroing render-event function after {reason}; no live handles remain.");
                }

                s_RenderEventFunc = IntPtr.Zero;
            }
        }

#if UNITY_EDITOR || DEBUG
        internal static long BeginExpectedTerminalShutdownForTests(ShutdownReason reason)
        {
            return BeginExpectedTerminalShutdown(reason);
        }

        internal static void ClearExpectedTerminalShutdownForTests()
        {
            ClearExpectedTerminalShutdown();
        }

#if UNITY_EDITOR
        internal static void NotifyPlayModeStateChangedForTests(PlayModeStateChange change)
        {
            OnPlayModeStateChanged(change);
        }
#endif

        // Test-only API replacement may discard handles owned by an earlier fixture.
        internal static void SetNativeApiForTests(IAnfNativeApi nativeApi)
        {
            ANFUpscaler.ResetDeviceSupportCache();
            s_NativeApi = nativeApi ?? new AnfNativeApi();
            s_RetiredNativeHandles.Clear();
            s_LastReportedRetiredNativeHandleCount = 0;
            s_RenderEventFunc = IntPtr.Zero;
            s_BypassGraphicsApiCheckForTests = false;
            s_GraphicsDeviceTypeOverrideForTests = null;
        }

        internal static void SetGraphicsDeviceTypeForTests(GraphicsDeviceType graphicsApi)
        {
            s_GraphicsDeviceTypeOverrideForTests = graphicsApi;
        }

        // Test-only reset; production code must not clear the retirement queue here.
        internal static void ResetForTests(IAnfNativeApi nativeApi = null, bool bypassGraphicsApiCheck = false)
        {
            ANFUpscaler.ResetDeviceSupportCache();
            Interlocked.Exchange(ref s_MainThreadId, Thread.CurrentThread.ManagedThreadId);
            lock (s_Gate)
            {
                s_RenderEventFunc = IntPtr.Zero;
                s_Subscribed = false;
                s_SubscriptionSetupCount = 0;
            }
            s_RetiredNativeHandles.Clear();
            s_LastReportedRetiredNativeHandleCount = 0;

            CleanupEventSchedulerForTests = null;
            s_NativeApi = nativeApi ?? new AnfNativeApi();
            s_BypassGraphicsApiCheckForTests = bypassGraphicsApiCheck;
            s_GraphicsDeviceTypeOverrideForTests = null;
        }

        internal static void AdvanceGenerationForTests()
        {
        }
#endif
    }
}
#endif

//============================================================================
//
// Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries. 
// SPDX-License-Identifier: BSD-3-Clause-Clear
//
//============================================================================

#pragma once

#include "IUnityInterface.h"

#include <cstddef>
#include <cstdint>

// ---------------------------------------------------------------------------
// Calling convention / export macros
// ---------------------------------------------------------------------------
#if defined(_WIN32) || defined(_WIN64)
#define ANF_EXPORT __declspec(dllexport)
#define ANF_CALL __cdecl
#else
#define ANF_EXPORT __attribute__((visibility("default")))
#define ANF_CALL
#endif

// ---------------------------------------------------------------------------
// Opaque handle type
// ---------------------------------------------------------------------------

/// Opaque pointer to the native ANF context.
/// Matches the C# AnfNativeHandle struct (single IntPtr field).
using AnfContextHandle = struct AnfContext_*;

// ---------------------------------------------------------------------------
// C API — exported from the native plugin
// ---------------------------------------------------------------------------

#ifdef __cplusplus
extern "C"
{
#endif

    /// Result values returned by AnfQueryDeviceSupport.
    enum AnfDeviceSupportResult : int
    {
        ANF_DEVICE_SUPPORT_NOT_READY = -1,
        ANF_DEVICE_SUPPORT_NOT_SUPPORTED = 0,
        ANF_DEVICE_SUPPORT_SUPPORTED = 1,
        ANF_DEVICE_SUPPORT_PROBE_FAILED = 2,
    };

    /// Query whether ANF's temporal super-resolution technique can run on
    /// Unity's current Vulkan device. Returns NOT_READY until Unity exposes a
    /// valid graphics device. Known non-Vulkan renderers return NOT_SUPPORTED.
    /// Probes on every call; transient SDK errors return PROBE_FAILED.
    ANF_EXPORT int ANF_CALL AnfQueryDeviceSupport();

    /// Initialise the ANF native context using Unity's Vulkan device.
    /// Calls into the ANF SDK to create an instance and SR technique.
    ///
    /// @param outHandle  Output: opaque context handle.
    /// @return ANF_NATIVE_SUCCESS on success; non-zero on failure.
    ANF_EXPORT int ANF_CALL AnfInitialise(AnfContextHandle* outHandle);

    /// Legacy direct-destruction API disabled in cleanup-only lifecycle mode.
    /// Native destruction must be scheduled via AnfGetCleanupEventFunc callback path.
    /// @param handle  Context handle returned by AnfInitialise.
    /// @param reason  Managed lifecycle reason.
    /// @param terminal Non-zero when the managed context is terminally unregistered.
    /// @return ANF_NATIVE_LEGACY_SHUTDOWN_DISABLED for non-null handles,
    ///         ANF_NATIVE_INVALID_HANDLE_OR_PARAMS for null handles.
    ANF_EXPORT int ANF_CALL AnfQueueShutdown(AnfContextHandle handle, int reason, int terminal);

    /// Enable or disable Super Resolution.
    /// @param handle   Context handle.
    /// @param enabled  1 to enable, 0 to disable.
    /// @return ANF_NATIVE_SUCCESS on success; non-zero on failure.
    ANF_EXPORT int ANF_CALL AnfSetEnabled(AnfContextHandle handle, int enabled);

    /// Native return codes shared by the bridge and backend adapter.
    /// Specific validation failures have dedicated values; ANF_NATIVE_GENERIC_ERROR is
    /// a generic backend/SDK failure where logs carry the detailed cause.
    /// Managed missing-entry-point fallback uses its own sentinel and must not
    /// collide with these native ABI values.
    enum AnfNativeResult : int
    {
        ANF_NATIVE_SUCCESS = 0,
        ANF_NATIVE_GENERIC_ERROR = -1,
        ANF_NATIVE_INVALID_DIMENSIONS = -2,
        ANF_NATIVE_INVALID_HANDLE_OR_PARAMS = -3,
        ANF_NATIVE_TECHNIQUE_NOT_PREPARED = -5,
        ANF_NATIVE_UNSUPPORTED_CREATE_INPUTS = -6,
        ANF_NATIVE_LEGACY_SHUTDOWN_DISABLED = -8,
        ANF_NATIVE_INTERNAL_ERROR = -100,
    };

    /// Dispatch-specific aliases for the native result codes returned by
    /// AnfSetDispatchParams.
    enum AnfDispatchResult : int
    {
        ANF_DISPATCH_SUCCESS = ANF_NATIVE_SUCCESS,
        ANF_DISPATCH_INVALID_DIMENSIONS = ANF_NATIVE_INVALID_DIMENSIONS,
        ANF_DISPATCH_INVALID_HANDLE_OR_PARAMS = ANF_NATIVE_INVALID_HANDLE_OR_PARAMS,
        ANF_DISPATCH_UNSUPPORTED_CREATE_INPUTS = ANF_NATIVE_UNSUPPORTED_CREATE_INPUTS,
    };

    /// Maximum accepted dispatch dimension. 16384 matches the D3D/Vulkan minimum
    /// maximum 2D image dimension for modern feature levels and also rejects
    /// negative managed ints after conversion to uint32_t at the native boundary.
    enum
    {
        ANF_DISPATCH_MAX_DIMENSION = 16384U
    };

    /// Dispatch parameters carrying dynamic input/output dimensions.
    /// The SDK capability currently enforced by the Unity integration is 2x SR:
    /// outputWidth == inputWidth * 2 and outputHeight == inputHeight * 2.
    struct AnfDispatchParams
    {
        uint32_t sequenceId;
        float jitterX;
        float jitterY;
        int32_t reset;
        uint32_t depthFormat;
        uint32_t inputWidth;
        uint32_t inputHeight;
        uint32_t outputWidth;
        uint32_t outputHeight;
        uint32_t techniqueId;
        uint32_t clientApi;
        uint32_t maxInFlight;
        uint32_t techniqueFlags;
    };

    /// Prepare native technique and register dispatch parameters for the next upscaling pass.
    /// Returns ANF_DISPATCH_SUCCESS on success, ANF_DISPATCH_INVALID_HANDLE_OR_PARAMS
    /// for null arguments, ANF_DISPATCH_INVALID_DIMENSIONS for unsupported dimensions,
    /// ANF_DISPATCH_UNSUPPORTED_CREATE_INPUTS for unsupported technique-create inputs,
    /// or another non-zero code propagated from backend preparation.
    ANF_EXPORT int ANF_CALL AnfSetDispatchParams(AnfContextHandle handle,
                                                 const AnfDispatchParams* params);

    /// Abort/unregister a prepared sequence when managed code fails before render callbacks own
    /// cleanup.
    ANF_EXPORT void ANF_CALL AnfAbortDispatch(AnfContextHandle handle, uint32_t sequenceId);

    /// Return the function pointer to the native rendering callback.
    /// Pass this to CommandBuffer.IssuePluginCustomBlit ONLY.
    /// The callback expects data to be UnityRenderingExtCustomBlitParams*.
    /// commandParam carries the dispatch sequenceId.
    using AnfRenderEventFunc = void(UNITY_INTERFACE_API*)(int eventId, void* data);
    ANF_EXPORT AnfRenderEventFunc ANF_CALL AnfGetRenderEventFunc();

    /// Return the function pointer to the native cleanup event callback.
    /// DestroyNativeContext(CommandBuffer) contract: issue one cleanup event with
    /// data=AnfContextHandle so native destruction runs on the command-buffer callback path.
    ANF_EXPORT AnfRenderEventFunc ANF_CALL AnfGetCleanupEventFunc();

    /// Test/diagnostic helper: number of pending prepared dispatches for a context.
    /// Returns 0 for null or destroyed handles.
    ANF_EXPORT uint32_t ANF_CALL AnfGetPendingDispatchCount(AnfContextHandle handle);

    /// Set the native logger verbosity level.
    /// Maps directly to anf::SetLogVerbosity(static_cast<anf::LogLevel>(level)).
    /// Valid values: 0=Verbose, 1=Debug, 2=Info (default), 3=Warn, 4=Error.
    /// Out-of-range values are clamped to [Verbose, Error].
    ANF_EXPORT void ANF_CALL AnfSetLogVerbosity(int level);

    /// Register a Unity-side log callback so native log messages are routed
    /// through Unity's Debug.Log instead of Android logcat / stderr.
    ///
    /// The callback signature is: void callback(int level, const char* message)
    /// where level maps to anf::LogLevel (0=Verbose … 4=Error).
    ///
    /// Pass nullptr to unregister and revert to the platform fallback.
    /// Thread-safe; the callback pointer is stored atomically.
    ///
    /// @param callback  Function pointer matching the LogCallback signature,
    ///                  or nullptr to unregister.
    using AnfLogCallback = void (*)(int level, const char* message);
    ANF_EXPORT void ANF_CALL AnfSetUnityLogCallback(AnfLogCallback callback);

#ifdef __cplusplus
}  // extern "C"
#endif

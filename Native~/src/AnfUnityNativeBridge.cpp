//=============================================================================
//
// Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries. 
// SPDX-License-Identifier: BSD-3-Clause-Clear
//
//=============================================================================


#include "AnfUnityNativeBridge.h"

#include "AnfBackendAdapter.h"
#include "AnfLog.h"
#include "IUnityGraphics.h"
#include "IUnityGraphicsVulkan.h"
#include "IUnityInterface.h"
#include "IUnityRenderingExtensions.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <set>
#include <vector>
#include <vulkan/vulkan.h>

static constexpr const char* kTag = "AnfBridge";

// Maximum number of pending sequence IDs tracked across all contexts before
// stale entries are purged.  This bounds growth when Upscale render commands
// are dropped (e.g. the command buffer is discarded mid-frame). Context cleanup
// callback destruction removes every sequence ID for the context before deleting
// it so stale registry entries cannot outlive their context pointer.
static constexpr size_t kMaxPendingSequenceIds = 64;

// ---------------------------------------------------------------------------
// Internal context struct
// The opaque AnfContextHandle pointer points to one of these.
// ---------------------------------------------------------------------------

struct AnfContext_
{
    anf::AnfBackendAdapter m_backend;

    // Thread-safe storage for per-frame dispatch parameters.
    struct DispatchParams
    {
        float m_jitterX = 0.0F;
        float m_jitterY = 0.0F;
        bool m_reset = false;
        void* m_depthHandle = nullptr;
        void* m_mvHandle = nullptr;
        void* m_inputColorHandle = nullptr;  // UnityRenderBuffer for input color (command=0)
        uint32_t m_depthFormat = 3U;         // Default: ANF_FORMAT_D32_FLOAT
        uint32_t m_inputWidth = 0U;
        uint32_t m_inputHeight = 0U;
        uint32_t m_outputWidth = 0U;
        uint32_t m_outputHeight = 0U;
        bool m_managedFallbackReady = false;
    };

    std::mutex m_dispatchMutex;
    std::map<uint32_t, DispatchParams> m_pendingDispatches;
    uint32_t m_lastFailureSequence = 0U;
    const char* m_lastFailureReason = "none";
    uint64_t m_contextId = 0U;
};

// ---------------------------------------------------------------------------
// Unity Plugin Lifecycle
// ---------------------------------------------------------------------------

namespace
{

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables)
IUnityInterfaces* gUnityInterfaces = nullptr;
IUnityGraphics* gUnityGraphics = nullptr;
IUnityGraphicsVulkan* gGraphicsVulkan = nullptr;

// ---------------------------------------------------------------------------
// Per-sequence-ID context registry
//
// Storing one pointer per sequence ID means that a second camera calling
// AnfSetDispatchParams no longer corrupts the in-flight render callback
// for the first camera.
// ---------------------------------------------------------------------------

std::mutex gContextMapMutex;
struct SequenceContextEntry
{
    AnfContext_* m_context = nullptr;
    uint64_t m_contextId = 0U;
};
std::map<uint32_t, SequenceContextEntry> gContextBySequenceId;
std::mutex gDestroyedHandlesMutex;
std::set<AnfContextHandle> gDestroyedHandleValues;
std::atomic<uint64_t> gNextContextId{1U};
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

/// Register a context for a given sequence ID.
/// If the map has grown beyond kMaxPendingSequenceIds (indicating that Upscale
/// render commands have been silently dropped), the oldest entry (lowest
/// sequence ID) is evicted to prevent unbounded growth while preserving all
/// other in-flight registrations.
void RegisterContextForSequence(uint32_t sequenceId, AnfContext_* ctx)
{
    const std::lock_guard<std::mutex> lock(gContextMapMutex);
    if (gContextBySequenceId.size() >= kMaxPendingSequenceIds)
    {
        auto oldest = gContextBySequenceId.begin();
        ANF_LOG_WARN(kTag,
                     "RegisterContextForSequence: pending sequence map reached %zu entries; "
                     "evicting oldest entry (sequence %u) to prevent unbounded growth.",
                     gContextBySequenceId.size(), oldest->first);
        gContextBySequenceId.erase(oldest);
    }
    gContextBySequenceId[sequenceId] = SequenceContextEntry{ctx, ctx->m_contextId};
}

/// Look up and retain the context for a render callback.
///
/// Callback lookup occurs under the shared routing-map lock so sequence/context
/// mappings remain consistent during teardown and callback dispatch.
AnfContext_* AcquireContextForSequence(uint32_t sequenceId)
{
    const std::lock_guard<std::mutex> lock(gContextMapMutex);

    auto sequenceIter = gContextBySequenceId.find(sequenceId);
    if (sequenceIter == gContextBySequenceId.end() || sequenceIter->second.m_context == nullptr)
    {
        return nullptr;
    }

    AnfContext_* const sequenceContext = sequenceIter->second.m_context;
    if (sequenceContext->m_contextId != sequenceIter->second.m_contextId)
    {
        return nullptr;
    }

    return sequenceContext;
}

/// Remove the sequence ID from the global registry.
void UnregisterSequence(uint32_t sequenceId)
{
    const std::lock_guard<std::mutex> lock(gContextMapMutex);
    gContextBySequenceId.erase(sequenceId);
}

/// Remove all sequence IDs that point to the given context.
/// Called from cleanup-callback destruction before deleting the context to
/// prevent stale registry entries from retaining dangling context pointers.
void UnregisterAllSequencesForContext(AnfContext_* ctx)
{
    const std::lock_guard<std::mutex> lock(gContextMapMutex);
    for (auto iter = gContextBySequenceId.begin(); iter != gContextBySequenceId.end();)
    {
        if (iter->second.m_context == ctx && iter->second.m_contextId == ctx->m_contextId)
        {
            iter = gContextBySequenceId.erase(iter);
        }
        else
        {
            ++iter;
        }
    }
}

int DestroyContextInternal(AnfContext_* ctx, int reason, int terminal)
{
    (void)reason;
    (void)terminal;
    if (ctx == nullptr)
    {
        return -3;
    }

    const auto handleValue = static_cast<AnfContextHandle>(ctx);
    {
        const std::lock_guard<std::mutex> lock(gDestroyedHandlesMutex);
        if (gDestroyedHandleValues.find(handleValue) != gDestroyedHandleValues.end())
        {
            return 0;
        }
        gDestroyedHandleValues.insert(handleValue);
    }

    {
        const std::lock_guard<std::mutex> lock(ctx->m_dispatchMutex);
        ctx->m_pendingDispatches.clear();
    }
    UnregisterAllSequencesForContext(ctx);

    const uint64_t contextId = ctx->m_contextId;
    ANF_LOG_INFO(kTag, "AnfDestroyContext: destroying context=%p id=%llu reason=%d terminal=%d.",
                 ctx, static_cast<unsigned long long>(contextId), reason, terminal);
    std::unique_ptr<AnfContext_> contextOwner(ctx);
    contextOwner->m_backend.Shutdown();
    return 0;
}

bool IsDestroyedHandle(AnfContextHandle handle)
{
    const std::lock_guard<std::mutex> lock(gDestroyedHandlesMutex);
    return gDestroyedHandleValues.find(handle) != gDestroyedHandleValues.end();
}

}  // namespace

extern "C"
{
    void UNITY_INTERFACE_EXPORT UNITY_INTERFACE_API
    UnityPluginLoad(IUnityInterfaces* unityInterfaces)
    {
        gUnityInterfaces = unityInterfaces;
        gUnityGraphics = unityInterfaces != nullptr ? unityInterfaces->Get<IUnityGraphics>() : nullptr;
        // Only acquire the Vulkan interface when the renderer is actually Vulkan.
        // Calling Get<IUnityGraphicsVulkan>() on a non-Vulkan renderer (e.g. the
        // null renderer used in headless/batchmode) returns a non-null pointer but
        // calling Instance() on it crashes because there is no Vulkan device.
        if (gUnityGraphics != nullptr && gUnityGraphics->GetRenderer != nullptr &&
            gUnityGraphics->GetRenderer() == kUnityGfxRendererVulkan)
        {
            gGraphicsVulkan = unityInterfaces->Get<IUnityGraphicsVulkan>();
        }
        else
        {
            gGraphicsVulkan = nullptr;
        }
    }

    void UNITY_INTERFACE_EXPORT UNITY_INTERFACE_API UnityPluginUnload()
    {
        gUnityInterfaces = nullptr;
        gUnityGraphics = nullptr;
        gGraphicsVulkan = nullptr;
    }
}

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// Render command definitions (anf namespace — test-visible)
//
// AnfCustomCommand and AnfCommandNameString are defined here in the anf
// namespace with external linkage.  AnfNativeBridgeTests.cpp redeclares
// them (without touching the public header) so that native unit tests can
// call AnfCommandNameString() directly and assert enum integer values.
// ---------------------------------------------------------------------------

namespace anf
{

/// Custom commands passed via IssuePluginCustomBlit's command argument (2nd arg).
/// Ordering: 0 = SetInputColor, 1 = SetDepthMv, 2 = Upscale.
/// Must match the managed C# IssuePluginCustomBlit call order in ANFUpscaler.cs.
enum class AnfCustomCommand : uint8_t
{
    SetInputColor = 0,
    SetDepthMv = 1,
    Upscale = 2,
};

/// Return a human-readable name for a raw command value.
/// Used in the throttled INFO log and in the unrecognised-command error path.
/// Returns "Unknown" for values outside [0, 2].
const char* AnfCommandNameString(uint32_t command)  // NOLINT(misc-use-internal-linkage)
{
    switch (command)
    {
        case 0:
            return "SetInputColor";
        case 1:
            return "SetDepthMv";
        case 2:
            return "Upscale";
        default:
            return "Unknown";
    }
}

}  // namespace anf

namespace
{

inline AnfContext_* ToContext(AnfContextHandle handle)
{
    return static_cast<AnfContext_*>(handle);
}

bool HasValidDispatchDimensions(const AnfDispatchParams& params)
{
    if (params.inputWidth == 0U || params.inputHeight == 0U || params.outputWidth == 0U ||
        params.outputHeight == 0U)
    {
        return false;
    }

    if (params.inputWidth > ANF_DISPATCH_MAX_DIMENSION ||
        params.inputHeight > ANF_DISPATCH_MAX_DIMENSION ||
        params.outputWidth > ANF_DISPATCH_MAX_DIMENSION ||
        params.outputHeight > ANF_DISPATCH_MAX_DIMENSION)
    {
        return false;
    }

    if (params.outputWidth % 2U != 0U || params.outputHeight % 2U != 0U)
    {
        return false;
    }

    return params.inputWidth == params.outputWidth / 2U &&
           params.inputHeight == params.outputHeight / 2U;
}

bool HasSupportedTechniqueCreateInputs(const AnfDispatchParams& params)
{
    return params.techniqueId == ANF_TECHNIQUE_ID_SR_TEMPORAL &&
           params.clientApi == ANF_CLIENT_API_VULKAN && params.maxInFlight == 3U &&
           params.techniqueFlags == 0U;
}

int ValidateDispatchParams(AnfContextHandle handle, const AnfDispatchParams* params)
{
    if (handle == nullptr || params == nullptr)
    {
        return ANF_DISPATCH_INVALID_HANDLE_OR_PARAMS;
    }

    if (!HasValidDispatchDimensions(*params))
    {
        return ANF_DISPATCH_INVALID_DIMENSIONS;
    }

    if (!HasSupportedTechniqueCreateInputs(*params))
    {
        ANF_LOG_ERROR(kTag,
                      "AnfSetDispatchParams: unsupported technique create inputs techniqueId=%u "
                      "clientApi=%u maxInFlight=%u flags=%u.",
                      params->techniqueId, params->clientApi, params->maxInFlight,
                      params->techniqueFlags);
        return ANF_DISPATCH_UNSUPPORTED_CREATE_INPUTS;
    }

    return ANF_DISPATCH_SUCCESS;
}

inline void* UnityTextureIdToHandle(UnityTextureID textureId)
{
    // NOLINTNEXTLINE(performance-no-int-to-ptr)
    return reinterpret_cast<void*>(static_cast<uintptr_t>(textureId));
}

/// Struct holding resolved Vulkan image handles for an upscale dispatch.
struct ResolvedVulkanImages
{
    UnityVulkanImage m_vkIn{};
    UnityVulkanImage m_vkOut{};
    UnityVulkanImage m_vkDepth{};
    UnityVulkanImage m_vkMv{};
};

/// Resolve all four Vulkan image handles needed for an upscale dispatch.
/// Returns true if all four handles were resolved successfully.
bool ResolveVulkanResources(IUnityGraphicsVulkan* graphicsVulkan,
                            const UnityRenderingExtCustomBlitParams* params,
                            const AnfContext_::DispatchParams& dispatch,
                            [[maybe_unused]] uint32_t sequenceId, ResolvedVulkanImages& out)
{
    bool resolved = true;

    // The bridge must declare Unity-side resource contracts that match ANF
    // inference usage: all inputs are shader-read in compute, and output is
    // shader-written in compute. The adapter forwards matching Vulkan layouts
    // to the SDK via AnfResourceDesc::layout.

    // Input color: read by ANF compute inference.
    resolved &= graphicsVulkan->AccessRenderBufferTexture(
        static_cast<UnityRenderBuffer>(dispatch.m_inputColorHandle), UnityVulkanWholeImage,
        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        VK_ACCESS_SHADER_READ_BIT, kUnityVulkanResourceAccess_PipelineBarrier, &out.m_vkIn);
    ANF_LOG_DEBUG(
        kTag, "AnfRenderCallback: InputColor via RenderBuffer handle=%p resolved=%s vkIn.image=%p",
        dispatch.m_inputColorHandle, resolved ? "OK" : "FAIL", out.m_vkIn.image);

    // Output color: written by ANF compute inference. RenderGraph already declares
    // this resource as a write target, so only observe its resolved image here;
    // requesting another Unity pipeline barrier adds no useful visibility work.
    resolved &= graphicsVulkan->AccessRenderBufferTexture(
        params->destination, UnityVulkanWholeImage, VK_IMAGE_LAYOUT_GENERAL,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
        kUnityVulkanResourceAccess_ObserveOnly, &out.m_vkOut);
    ANF_LOG_DEBUG(kTag,
                  "AnfRenderCallback: Output via RenderBuffer dest=%p resolved=%s vkOut.image=%p",
                  params->destination, resolved ? "OK" : "FAIL", out.m_vkOut.image);

    // Depth: read by ANF compute inference.
    resolved &= graphicsVulkan->AccessTextureByID(
        static_cast<UnityTextureID>(reinterpret_cast<uintptr_t>(
            dispatch.m_depthHandle)),  // NOLINT(performance-no-int-to-ptr)
        UnityVulkanWholeImage, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
        kUnityVulkanResourceAccess_PipelineBarrier, &out.m_vkDepth);

    // Motion vectors: read by ANF compute inference.
    // Stored as UnityRenderBuffer (from IssuePluginCustomBlit destination in the SetDepthMv
    // variant).
    // Use PipelineBarrier because the SetDepthMv IssuePluginCustomBlit call
    // temporarily bound it as a render target (transitioning it to COLOR_ATTACHMENT_OPTIMAL).
    // We must force Unity to transition it to SHADER_READ_ONLY_OPTIMAL.
    resolved &= graphicsVulkan->AccessRenderBufferTexture(
        static_cast<UnityRenderBuffer>(dispatch.m_mvHandle), UnityVulkanWholeImage,
        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        VK_ACCESS_SHADER_READ_BIT, kUnityVulkanResourceAccess_PipelineBarrier, &out.m_vkMv);

    return resolved;
}

bool ValidateExtent(const char* name, const UnityVulkanImage& image, uint32_t expectedW,
                    uint32_t expectedH)
{
    if (image.extent.width != expectedW || image.extent.height != expectedH)
    {
        ANF_LOG_ERROR(kTag,
                      "AnfRenderCallback: %s extent mismatch expected %ux%u actual %ux%u — "
                      "preserving managed fallback and bypassing ANF dispatch.",
                      name, expectedW, expectedH, image.extent.width, image.extent.height);
        return false;
    }
    return true;
}

void RecordLastFailure(AnfContext_* ctx, uint32_t sequenceId, const char* reason)
{
    if (ctx != nullptr)
    {
        ctx->m_lastFailureSequence = sequenceId;
        ctx->m_lastFailureReason = reason;
    }
    ANF_LOG_WARN(kTag, "AnfRenderCallback: last failure seq=%u reason=%s.", sequenceId, reason);
}

void WriteFallbackOutput(VkCommandBuffer commandBuffer, VkImage outputImage)
{
    if (commandBuffer == VK_NULL_HANDLE || outputImage == VK_NULL_HANDLE)
    {
        ANF_LOG_ERROR(kTag,
                      "AnfRenderCallback: cannot write last-resort black fallback because command "
                      "buffer or output image is null; preserving managed fallback if present.");
        return;
    }

    VkClearColorValue clearColor{};
    clearColor.float32[0] = 0.0F;
    clearColor.float32[1] = 0.0F;
    clearColor.float32[2] = 0.0F;
    clearColor.float32[3] = 1.0F;

    VkImageSubresourceRange range{};
    range.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    range.baseMipLevel = 0;
    range.levelCount = 1;
    range.baseArrayLayer = 0;
    range.layerCount = 1;

    vkCmdClearColorImage(commandBuffer, outputImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                         &clearColor, 1, &range);
    ANF_LOG_WARN(kTag,
                 "AnfRenderCallback: wrote last-resort black fallback output (no managed fallback "
                 "was available).");
}

void PreserveManagedFallbackOrLastResortClear(const AnfContext_::DispatchParams& dispatch,
                                              VkCommandBuffer commandBuffer, VkImage outputImage)
{
    if (dispatch.m_managedFallbackReady)
    {
        ANF_LOG_WARN(
            kTag,
            "AnfRenderCallback: preserving preinitialized managed bilinear fallback output; "
            "native black fallback is not used.");
        return;
    }

    WriteFallbackOutput(commandBuffer, outputImage);
}

void UNITY_INTERFACE_API AnfRenderCallback(int eventId, void* data)
{
    (void)eventId;

    if (gGraphicsVulkan == nullptr)
    {
        ANF_LOG_WARN(kTag,
                     "AnfRenderCallback: no Vulkan graphics context; preserving managed fallback "
                     "if present.");
        return;
    }

    // CommandBuffer.IssuePluginCustomBlit passes UnityRenderingExtCustomBlitParams.
    auto* params = static_cast<UnityRenderingExtCustomBlitParams*>(data);
    if (params == nullptr)
    {
        ANF_LOG_WARN(
            kTag,
            "AnfRenderCallback: null custom blit params; preserving managed fallback if present.");
        return;
    }

    // command (2nd arg to IssuePluginCustomBlit) carries the custom command enum.
    // commandParam (5th arg) carries the sequence ID for multi-camera safety.
    const auto customCommand = static_cast<anf::AnfCustomCommand>(params->command);
    const uint32_t sequenceId = params->commandParam;

    ANF_LOG_DEBUG(kTag,
                  "AnfRenderCallback: command=%u sequenceId=%u "
                  "source=0x%llx destination=%p",
                  static_cast<unsigned>(params->command), sequenceId,
                  static_cast<unsigned long long>(params->source), params->destination);

    // Throttled INFO log: emits command, sequence, source, and destination for the
    // first 5 frames and then every 300
    // frames so logcat always contains at least one INFO-level boundary record.
    {
        static std::atomic<uint32_t> sInfoLogCount{0};
        const uint32_t logCount = sInfoLogCount.fetch_add(1, std::memory_order_relaxed);
        if (logCount < 5 || logCount % 300 == 0)
        {
            ANF_LOG_INFO(kTag,
                         "AnfRenderCallback[INFO]: command=%u(%s) "
                         "commandParam=%u(0x%08X) "
                         "source=0x%llx destination=%p",
                         static_cast<unsigned>(params->command),
                         anf::AnfCommandNameString(params->command), sequenceId, sequenceId,
                         static_cast<unsigned long long>(params->source), params->destination);
        }
    }

    AnfContext_* const currentContext = AcquireContextForSequence(sequenceId);
    if (currentContext == nullptr)
    {
        ANF_LOG_WARN(kTag, "AnfRenderCallback: no context found for sequence %u.", sequenceId);
        return;
    }
    const std::lock_guard<std::mutex> lock(currentContext->m_dispatchMutex);
    auto dispatchIter = currentContext->m_pendingDispatches.find(sequenceId);
    if (dispatchIter == currentContext->m_pendingDispatches.end())
    {
        ANF_LOG_WARN(kTag, "AnfRenderCallback: no prepared dispatch found for sequence %u.",
                     sequenceId);
        RecordLastFailure(currentContext, sequenceId, "missing-prepared-dispatch");
        UnregisterSequence(sequenceId);
        return;
    }
    auto& dispatch = dispatchIter->second;

    if (customCommand == anf::AnfCustomCommand::SetDepthMv)
    {
        // source = depth (UnityTextureID), destination = motion vectors (UnityRenderBuffer).
        // Note: Unity resolves the blit destination as a buffer pointer, not a numeric ID.
        dispatch.m_depthHandle = UnityTextureIdToHandle(params->source);
        dispatch.m_mvHandle = params->destination;  // UnityRenderBuffer stored as void*
        return;
    }

    if (customCommand == anf::AnfCustomCommand::SetInputColor)
    {
        // destination = input color (UnityRenderBuffer) — resolved by Unity because the
        // C# side binds inputColor as the active render target before issuing this blit.
        // Storing it here lets the Upscale command use AccessRenderBufferTexture instead
        // of AccessTextureByID, which was resolving a small integer UnityTextureID that
        // did not correspond to the actual camera color VkImage.
        dispatch.m_inputColorHandle = params->destination;
        ANF_LOG_DEBUG(kTag, "AnfRenderCallback: SetInputColor seq=%u inputColorHandle=%p",
                      sequenceId, dispatch.m_inputColorHandle);
        return;
    }

    if (customCommand != anf::AnfCustomCommand::Upscale)
    {
        ANF_LOG_ERROR(kTag,
                      "AnfRenderCallback: unrecognised custom command %u for sequence %u — "
                      "expected SetInputColor (0), SetDepthMv (1), or Upscale (2).",
                      static_cast<unsigned>(params->command), sequenceId);
        RecordLastFailure(currentContext, sequenceId, "unrecognised-command");
        currentContext->m_pendingDispatches.erase(sequenceId);
        UnregisterSequence(sequenceId);
        return;
    }

    if (dispatch.m_depthHandle == nullptr || dispatch.m_mvHandle == nullptr)
    {
        ANF_LOG_ERROR(kTag, "AnfRenderCallback: Missing depth/MV for sequence %u.", sequenceId);
        RecordLastFailure(currentContext, sequenceId, "missing-depth-motion-vectors");
        currentContext->m_pendingDispatches.erase(sequenceId);
        UnregisterSequence(sequenceId);
        return;
    }

    // CommandRecordingState(..., kUnityVulkanGraphicsQueueAccess_DontCare) gives
    // ANF the active Unity command buffer for this callback. ANF records its
    // Vulkan work into that caller-owned command buffer (no SDK queue submission
    // and no explicit semaphore handoff required here).
    //
    // Resolve Unity texture IDs to Vulkan VkImage handles. RenderGraph resource
    // dependencies plus Unity Vulkan access barriers establish ordering and
    // visibility for subsequent consumers.
    ResolvedVulkanImages images{};
    if (!ResolveVulkanResources(gGraphicsVulkan, params, dispatch, sequenceId, images))
    {
        ANF_LOG_ERROR(kTag,
                      "AnfRenderCallback: Resource resolution failed for seq %u — "
                      "vkIn.image=%p vkOut.image=%p vkDepth.image=%p vkMv.image=%p",
                      sequenceId, images.m_vkIn.image, images.m_vkOut.image, images.m_vkDepth.image,
                      images.m_vkMv.image);
        RecordLastFailure(currentContext, sequenceId, "resource-resolution-failed");
        currentContext->m_pendingDispatches.erase(sequenceId);
        UnregisterSequence(sequenceId);
        return;
    }

    UnityVulkanRecordingState recordingState{};
    if (!gGraphicsVulkan->CommandRecordingState(&recordingState,
                                                kUnityVulkanGraphicsQueueAccess_DontCare))
    {
        ANF_LOG_ERROR(
            kTag,
            "AnfRenderCallback: Failed to get Unity Vulkan command recording state for seq %u.",
            sequenceId);
        RecordLastFailure(currentContext, sequenceId, "missing-command-buffer");
        currentContext->m_pendingDispatches.erase(sequenceId);
        UnregisterSequence(sequenceId);
        return;
    }

    if (!ValidateExtent("InputColor", images.m_vkIn, dispatch.m_inputWidth,
                        dispatch.m_inputHeight) ||
        !ValidateExtent("Depth", images.m_vkDepth, dispatch.m_inputWidth, dispatch.m_inputHeight) ||
        !ValidateExtent("MotionVectors", images.m_vkMv, dispatch.m_inputWidth,
                        dispatch.m_inputHeight) ||
        !ValidateExtent("OutputColor", images.m_vkOut, dispatch.m_outputWidth,
                        dispatch.m_outputHeight))
    {
        RecordLastFailure(currentContext, sequenceId, "extent-mismatch");
        PreserveManagedFallbackOrLastResortClear(dispatch, recordingState.commandBuffer,
                                                 images.m_vkOut.image);
        currentContext->m_pendingDispatches.erase(sequenceId);
        UnregisterSequence(sequenceId);
        return;
    }

    const int dispatchResult =
        currentContext->m_backend.Dispatch(images.m_vkIn.image, images.m_vkOut.image,
                                           images.m_vkDepth.image, images.m_vkMv.image,
                                           dispatch.m_jitterX, dispatch.m_jitterY, dispatch.m_reset,
                                           recordingState.commandBuffer, dispatch.m_depthFormat,
                                           dispatch.m_inputWidth, dispatch.m_inputHeight,
                                           dispatch.m_outputWidth, dispatch.m_outputHeight);
    if (dispatchResult != 0)
    {
        ANF_LOG_ERROR(kTag,
                      "AnfRenderCallback: Dispatch failed for seq %u with code %d; preserving "
                      "managed fallback or using last resort.",
                      sequenceId, dispatchResult);
        RecordLastFailure(currentContext, sequenceId, "sdk-dispatch-failed");
        PreserveManagedFallbackOrLastResortClear(dispatch, recordingState.commandBuffer,
                                                 images.m_vkOut.image);
    }

    currentContext->m_pendingDispatches.erase(sequenceId);
    UnregisterSequence(sequenceId);
}

}  // namespace

// ---------------------------------------------------------------------------
// C API implementation
// ---------------------------------------------------------------------------

extern "C"
{
    ANF_EXPORT int ANF_CALL AnfQueryDeviceSupport()
    {
        if (gUnityGraphics == nullptr || gUnityGraphics->GetRenderer == nullptr)
        {
            return ANF_DEVICE_SUPPORT_NOT_READY;
        }
        const UnityGfxRenderer renderer = gUnityGraphics->GetRenderer();
        if (renderer == kUnityGfxRendererNull)
        {
            return ANF_DEVICE_SUPPORT_NOT_READY;
        }
        if (renderer != kUnityGfxRendererVulkan)
        {
            return ANF_DEVICE_SUPPORT_NOT_SUPPORTED;
        }

        if (gGraphicsVulkan == nullptr && gUnityInterfaces != nullptr)
        {
            gGraphicsVulkan = gUnityInterfaces->Get<IUnityGraphicsVulkan>();
        }
        if (gGraphicsVulkan == nullptr || gGraphicsVulkan->Instance == nullptr)
        {
            return ANF_DEVICE_SUPPORT_NOT_READY;
        }

        const UnityVulkanInstance unityInstance = gGraphicsVulkan->Instance();
        if (unityInstance.instance == nullptr || unityInstance.physicalDevice == nullptr ||
            unityInstance.device == nullptr)
        {
            return ANF_DEVICE_SUPPORT_NOT_READY;
        }

        anf::VulkanContext vkCtx{};
        vkCtx.m_vkInstance = unityInstance.instance;
        vkCtx.m_vkPhysicalDevice = unityInstance.physicalDevice;
        vkCtx.m_vkDevice = unityInstance.device;
        vkCtx.m_vkGetInstanceProcAddr = unityInstance.getInstanceProcAddr;
        return anf::AnfBackendAdapter::QueryDeviceSupport(vkCtx);
    }

    ANF_EXPORT int ANF_CALL AnfInitialise(AnfContextHandle* outHandle)
    {
        if (outHandle == nullptr)
        {
            ANF_LOG_ERROR(kTag, "AnfInitialise: null outHandle argument.");
            return ANF_NATIVE_GENERIC_ERROR;
        }

        *outHandle = nullptr;

        auto* ctx = new (std::nothrow) AnfContext_();
        if (ctx == nullptr)
        {
            ANF_LOG_ERROR(kTag, "AnfInitialise: allocation failed.");
            return ANF_NATIVE_INTERNAL_ERROR;
        }

        ctx->m_contextId = gNextContextId.fetch_add(1U, std::memory_order_relaxed);
        {
            const std::lock_guard<std::mutex> lock(gDestroyedHandlesMutex);
            gDestroyedHandleValues.erase(static_cast<AnfContextHandle>(ctx));
        }

        anf::VulkanContext vkCtx{};
        if (gGraphicsVulkan != nullptr)
        {
            const UnityVulkanInstance unityInstance = gGraphicsVulkan->Instance();
            vkCtx.m_vkInstance = unityInstance.instance;
            vkCtx.m_vkPhysicalDevice = unityInstance.physicalDevice;
            vkCtx.m_vkDevice = unityInstance.device;
            vkCtx.m_vkGetInstanceProcAddr = unityInstance.getInstanceProcAddr;
        }

        const int result = ctx->m_backend.Initialise(vkCtx);
        if (result != 0)
        {
            ANF_LOG_ERROR(kTag, "AnfInitialise: backend init failed with code %d.", result);
            delete ctx;  // NOLINT(cppcoreguidelines-owning-memory)
            return result;
        }

        *outHandle = ctx;
        ANF_LOG_INFO(kTag, "Vulkan context created at %p.", static_cast<void*>(ctx));
        return ANF_NATIVE_SUCCESS;
    }
    ANF_EXPORT int ANF_CALL AnfQueueShutdown(AnfContextHandle handle, int reason, int terminal)
    {
        (void)reason;
        (void)terminal;
        if (handle == nullptr)
        {
            ANF_LOG_WARN(kTag,
                         "AnfQueueShutdown called with null handle - legacy direct shutdown path "
                         "is disabled.");
            return ANF_NATIVE_INVALID_HANDLE_OR_PARAMS;
        }

        ANF_LOG_ERROR(kTag,
                      "AnfQueueShutdown called for handle=%p but legacy direct shutdown path is "
                      "disabled; use AnfGetCleanupEventFunc callback path.",
                      handle);
        return ANF_NATIVE_LEGACY_SHUTDOWN_DISABLED;
    }

    ANF_EXPORT int ANF_CALL AnfSetEnabled(AnfContextHandle handle, int enabled)
    {
        if (handle == nullptr || IsDestroyedHandle(handle))
        {
            ANF_LOG_ERROR(kTag, "AnfSetEnabled: null or destroyed handle.");
            return ANF_NATIVE_INVALID_HANDLE_OR_PARAMS;
        }
        return ToContext(handle)->m_backend.SetEnabled(enabled != 0);
    }

    ANF_EXPORT int ANF_CALL AnfSetDispatchParams(AnfContextHandle handle,
                                                 const AnfDispatchParams* inParams)
    {
        if (IsDestroyedHandle(handle))
        {
            return -7;
        }

        const int validationResult = ValidateDispatchParams(handle, inParams);
        if (validationResult != ANF_DISPATCH_SUCCESS)
        {
            return validationResult;
        }

        AnfContext_* ctx = ToContext(handle);
        const int prepareResult =
            ctx->m_backend.PrepareTechnique(inParams->inputWidth, inParams->inputHeight,
                                            inParams->outputWidth, inParams->outputHeight,
                                            inParams->techniqueId, inParams->clientApi,
                                            inParams->maxInFlight, inParams->techniqueFlags);
        if (prepareResult != 0)
        {
            ANF_LOG_ERROR(
                kTag,
                "AnfSetDispatchParams: PrepareTechnique failed for seq %u %ux%u->%ux%u rc=%d.",
                inParams->sequenceId, inParams->inputWidth, inParams->inputHeight,
                inParams->outputWidth, inParams->outputHeight, prepareResult);
            return prepareResult;
        }
        {
            const std::lock_guard<std::mutex> lock(ctx->m_dispatchMutex);
            AnfContext_::DispatchParams params{};
            params.m_jitterX = inParams->jitterX;
            params.m_jitterY = inParams->jitterY;
            params.m_reset = (inParams->reset != 0);
            params.m_depthFormat = inParams->depthFormat;
            params.m_inputWidth = inParams->inputWidth;
            params.m_inputHeight = inParams->inputHeight;
            params.m_outputWidth = inParams->outputWidth;
            params.m_outputHeight = inParams->outputHeight;
            params.m_managedFallbackReady = true;
            ctx->m_pendingDispatches[inParams->sequenceId] = params;
            // Register before releasing the dispatch lock so callback routing observes
            // the pending-dispatch entry and context mapping atomically.
            RegisterContextForSequence(inParams->sequenceId, ctx);
        }
        return ANF_DISPATCH_SUCCESS;
    }

    ANF_EXPORT void ANF_CALL AnfAbortDispatch(AnfContextHandle handle, uint32_t sequenceId)
    {
        if (handle != nullptr && !IsDestroyedHandle(handle))
        {
            AnfContext_* ctx = ToContext(handle);
            const std::lock_guard<std::mutex> lock(ctx->m_dispatchMutex);
            ctx->m_pendingDispatches.erase(sequenceId);
        }
        UnregisterSequence(sequenceId);
        ANF_LOG_INFO(kTag, "AnfAbortDispatch: aborted/unregistered sequence %u.", sequenceId);
    }

    ANF_EXPORT AnfRenderEventFunc ANF_CALL AnfGetRenderEventFunc()
    {
        return AnfRenderCallback;
    }

    void UNITY_INTERFACE_API AnfCleanupCallback(int eventId, void* data)
    {
        if (data == nullptr)
        {
            ANF_LOG_WARN(kTag, "AnfCleanupCallback: null context handle for eventId=%d.", eventId);
            return;
        }

        (void)DestroyContextInternal(ToContext(static_cast<AnfContextHandle>(data)), eventId, 1);
    }

    ANF_EXPORT AnfRenderEventFunc ANF_CALL AnfGetCleanupEventFunc()
    {
        return AnfCleanupCallback;
    }

    ANF_EXPORT uint32_t ANF_CALL AnfGetPendingDispatchCount(AnfContextHandle handle)
    {
        if (handle == nullptr || IsDestroyedHandle(handle))
        {
            return 0U;
        }

        auto* ctx = ToContext(handle);
        const std::lock_guard<std::mutex> lock(ctx->m_dispatchMutex);
        return static_cast<uint32_t>(ctx->m_pendingDispatches.size());
    }

    ANF_EXPORT void ANF_CALL AnfSetLogVerbosity(int level)
    {
        // Clamp to the valid LogLevel range [Verbose=0, Error=4].
        constexpr int kMinLevel = static_cast<int>(anf::LogLevel::Verbose);
        constexpr int kMaxLevel = static_cast<int>(anf::LogLevel::Error);
        if (level < kMinLevel)
        {
            level = kMinLevel;
        }
        else if (level > kMaxLevel)
        {
            level = kMaxLevel;
        }
        anf::SetLogVerbosity(static_cast<anf::LogLevel>(level));
        ANF_LOG_INFO(kTag, "Log verbosity set to level %d.", level);
    }

    ANF_EXPORT void ANF_CALL AnfSetUnityLogCallback(AnfLogCallback callback)
    {
        anf::SetUnityLogCallback(callback);
    }

}  // extern "C"

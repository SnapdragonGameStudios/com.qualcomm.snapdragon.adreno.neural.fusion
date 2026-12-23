//=============================================================================
//
// Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries. 
// SPDX-License-Identifier: BSD-3-Clause-Clear
//
//=============================================================================

#pragma once

#include <cstdint>
#include <anf.h>

namespace anf
{

/// Vulkan context required for real SDK initialisation.
struct VulkanContext
{
    VkInstance m_vkInstance = nullptr;
    VkPhysicalDevice m_vkPhysicalDevice = nullptr;
    VkDevice m_vkDevice = nullptr;
    PFN_vkGetInstanceProcAddr m_vkGetInstanceProcAddr = nullptr;
};

/// Thin wrapper over the ANF SDK Super Resolution API.
/// Owns the SDK context lifetime.
class AnfBackendAdapter
{
   public:
    AnfBackendAdapter() = default;
    ~AnfBackendAdapter();

    // Non-copyable, movable.
    AnfBackendAdapter(const AnfBackendAdapter&) = delete;
    AnfBackendAdapter& operator=(const AnfBackendAdapter&) = delete;
    AnfBackendAdapter(AnfBackendAdapter&&) noexcept;
    AnfBackendAdapter& operator=(AnfBackendAdapter&&) noexcept;

    /// Probe ANF temporal super-resolution support on the supplied Vulkan device.
    /// Probes on every call; invalid/incomplete Vulkan contexts return
    /// ANF_DEVICE_SUPPORT_NOT_READY, and transient errors return PROBE_FAILED.
    static int QueryDeviceSupport(const VulkanContext& vkCtx);

    /// Initialise the ANF SDK context with a real Vulkan device (Android only).
    /// Calls GetAnfFunctions and AnfCreateInstance; technique creation is deferred to PrepareTechnique.
    /// @return ANF_NATIVE_SUCCESS on success; non-zero on failure.
    int Initialise(const VulkanContext& vkCtx);

    /// Shut down and release the SDK context.
    void Shutdown();

    /// Enable or disable Super Resolution.
    /// @return ANF_NATIVE_SUCCESS on success; non-zero on failure.
    int SetEnabled(bool enabled);

    /// @return true if the backend has been successfully initialised.
    [[nodiscard]] bool IsInitialised() const { return m_instance != nullptr; }

    /// Prepare/recreate the Super Resolution technique for explicit dynamic dimensions
    /// and explicit technique-create inputs. Creation is transactional: a replacement
    /// is created before active state is mutated.
    /// @return ANF_NATIVE_SUCCESS on success; non-zero on failure.
    int PrepareTechnique(uint32_t inputWidth, uint32_t inputHeight,
                         uint32_t outputWidth, uint32_t outputHeight,
                         uint32_t techniqueId, uint32_t clientApi,
                         uint32_t maxInFlight, uint64_t techniqueFlags);

    /// Dispatch the already-prepared Super Resolution technique.
    /// @return ANF_NATIVE_SUCCESS on success; non-zero on failure.
    int Dispatch(VkImage inputColor, VkImage outputColor, VkImage depth, VkImage motionVectors,
                 float jitterX, float jitterY, bool reset, VkCommandBuffer commandBufferVk,
                 uint32_t depthFormat, uint32_t inputWidth, uint32_t inputHeight,
                 uint32_t outputWidth, uint32_t outputHeight);

   private:
    AnfInstance m_instance = nullptr;
    VulkanContext m_vkCtx{};
    AnfTechnique m_technique = nullptr;
    uint32_t m_inputWidth = 0;
    uint32_t m_inputHeight = 0;
    uint32_t m_outputWidth = 0;
    uint32_t m_outputHeight = 0;
    bool m_resetHistoryOnNextDispatch = false;

    /// Cached AnfFunctions table populated once during Initialise.
    AnfFunctions* m_cachedFunctions = nullptr;

    /// Handle returned by dlopen("libanf.so") on Android.
    /// Null on all other platforms and when the SDK was not loaded dynamically.
    /// Closed via dlclose() in Shutdown().
    void* m_sdkHandle = nullptr;

    bool m_enabled = false;
    int64_t m_frameCount = 0;
};

}  // namespace anf

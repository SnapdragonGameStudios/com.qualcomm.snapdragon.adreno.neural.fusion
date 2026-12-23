//=============================================================================
//
// Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries. 
// SPDX-License-Identifier: BSD-3-Clause-Clear
//
//=============================================================================


#include "AnfBackendAdapter.h"

#include "AnfLog.h"
#include "AnfUnityNativeBridge.h"

#include <array>
#include <cstdio>
#include <new>

// ANF_SDK_AVAILABLE is defined when the ANF SDK can be called:
//   - On Android: the real libanf.so is loaded at runtime via dlopen/dlsym.
//   - On Windows testing builds: the symbol may be provided to enable the
//     bilinear-only Vulkan fallback path used by test coverage.
//   - In test builds with ANF_ENABLE_SDK_STUB: a stub GetAnfFunctions is
//     linked in, allowing the SDK code paths to be exercised without a real
//     Vulkan device.
//
// When ANF_ENABLE_SDK_STUB is set we also override ANF_ENTRY to empty so
// that GetAnfFunctions is treated as a plain function (not __declspec(dllimport))
// and the linker resolves it against the stub definition in AnfSdkStub.cpp.
//
// On Android the SDK is loaded dynamically at runtime (dlopen/dlsym) so that
// the build succeeds even when libanf.so is not present in the NDK sysroot or
// the extern/anf-sdk/lib directory.  The linker never sees GetAnfFunctions as
// an undefined symbol; instead, Initialise() resolves it at runtime and returns
// -1 with a clear diagnostic if libanf.so cannot be found on the device.
// Ensure the preprocessor symbol is properly defined so it reaches #ifdef checks
#if defined(ANDROID) || defined(ANF_ENABLE_SDK_STUB)
#define ANF_SDK_AVAILABLE 1  // NOLINT(cppcoreguidelines-macro-usage)
// Override dllimport before including the SDK header in stub builds.
#if defined(ANF_ENABLE_SDK_STUB) && !defined(ANF_ENTRY)
#define ANF_ENTRY
#endif
#endif

// On Android we use dlopen/dlsym to load GetAnfFunctions at runtime.
// Override ANF_ENTRY to empty before including anf.h so that the declaration
// of GetAnfFunctions is treated as a plain function pointer type (not an
// imported symbol), allowing us to cast the dlsym result to the correct type.
#if defined(ANDROID) && !defined(ANF_ENABLE_SDK_STUB)
#ifndef ANF_ENTRY
// ANF_ENTRY is a vendor SDK macro that expands to __declspec(dllimport) on
// Windows.  On Android we must override it to empty so that GetAnfFunctions
// is declared as a plain function (not an imported symbol), enabling the
// dlsym-based runtime resolution below.  A constexpr cannot replace a
// declaration-specifier macro, so the macro form is required here.
#define ANF_ENTRY  // NOLINT(cppcoreguidelines-macro-usage)
#endif
#include <dlfcn.h>
#endif

#include <anf.h>
#if defined(VULKAN_STUB_H)
typedef uint32_t VkQueueFlags;
typedef uint32_t VkExternalMemoryHandleTypeFlags;
#endif
#include <anf_types_vk.h>

#if defined(ANDROID) && !defined(ANF_ENABLE_SDK_STUB)
// Function pointer type for GetAnfFunctions, resolved at runtime via dlsym.
using PfnGetAnfFunctions = void (*)(AnfFunctions*);

/// Load libanf.so and resolve GetAnfFunctions via dlopen/dlsym.
///
/// Returns a valid function pointer on success, or nullptr if libanf.so
/// cannot be found or GetAnfFunctions cannot be resolved.  The caller is
/// responsible for calling dlclose() on the returned handle when done.
///
/// @param[out] outHandle  Set to the dlopen handle on success (must be
///                        dlclose()'d by the caller), or nullptr on failure.
/// @return                Resolved PfnGetAnfFunctions, or nullptr on failure.
static PfnGetAnfFunctions LoadGetAnfFunctions(void** outHandle)
{
    if (outHandle == nullptr)
    {
        return nullptr;
    }
    *outHandle = nullptr;

    // RTLD_LAZY: resolve symbols on first use (standard Android pattern).
    // RTLD_GLOBAL: export symbols so that libanf.so's own dependencies can
    //              resolve against the process symbol table.
    void* handle = dlopen("libanf.so", RTLD_LAZY | RTLD_GLOBAL);
    if (handle == nullptr)
    {
        return nullptr;
    }

    // dlsym() returns void*, but the C++ standard provides no portable way to
    // convert a data pointer to a function pointer without reinterpret_cast.
    // POSIX explicitly documents this pattern (dlsym man page, "Notes" section).
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    PfnGetAnfFunctions pfn = reinterpret_cast<PfnGetAnfFunctions>(dlsym(handle, "GetAnfFunctions"));
    if (pfn == nullptr)
    {
        dlclose(handle);
        return nullptr;
    }

    *outHandle = handle;
    return pfn;
}
#endif  // defined(ANDROID) && !defined(ANF_ENABLE_SDK_STUB)

static constexpr const char* kAnfBackendTag = "AnfBackend";

// Stable diagnostic marker prefix embedded directly in log message text.
// Each CI-parseable SDK lifecycle message is emitted as:
//   ANF_LOG_INFO(kAnfBackendTag, "[ANF SDK] <Keyword>: <detail>")
// so that the raw logcat/stderr output contains the contiguous substring
// "[ANF SDK] <Keyword>: <detail>" inside the "msg" JSON field and can be
// reliably grepped by CI scripts and logcat filters.
static constexpr const char* kAnfSdkMarker = "[ANF SDK]";

namespace
{

/// Populate an SDK function table using the same runtime loader as Initialise.
/// The caller owns the returned SDK handle: close it after the table is no longer
/// used, except a Supported device probe keeps its reference for the process lifetime
/// so Initialise can reuse the loaded SDK.
bool LoadAnfFunctionTable(AnfFunctions* outFunctions, void** outSdkHandle)
{
    if (outFunctions == nullptr || outSdkHandle == nullptr)
    {
        return false;
    }

    *outFunctions = AnfFunctions{};
    *outSdkHandle = nullptr;
#if defined(ANDROID) && !defined(ANF_ENABLE_SDK_STUB)
    void* sdkHandle = nullptr;
    PfnGetAnfFunctions pfnGetAnfFunctions = LoadGetAnfFunctions(&sdkHandle);
    if (pfnGetAnfFunctions == nullptr)
    {
        return false;
    }
    pfnGetAnfFunctions(outFunctions);
    *outSdkHandle = sdkHandle;
#else
    GetAnfFunctions(outFunctions);
#endif
    return true;
}

void CloseAnfSdkHandle(void* sdkHandle)
{
#if defined(ANDROID) && !defined(ANF_ENABLE_SDK_STUB)
    if (sdkHandle != nullptr)
    {
        dlclose(sdkHandle);
    }
#else
    (void)sdkHandle;
#endif
}

bool HasRequiredAnfFunctions(const AnfFunctions& functions)
{
    return functions.CreateInstance != nullptr && functions.DestroyInstance != nullptr &&
           functions.SetInstanceClientAPIAdapterInfo != nullptr &&
           functions.IsTechniqueSupported != nullptr && functions.CreateTechnique != nullptr &&
           functions.DestroyTechnique != nullptr && functions.DispatchTechnique != nullptr;
}

int CompleteDeviceSupportProbe(int result, const char* reason, void* sdkHandle)
{
    // Keep the successful probe's library reference alive for the process lifetime.
    // Initialise's later dlopen then reuses libanf.so instead of loading it again.
    // Managed code caches definite answers to avoid repeat probes.
    if (result != ANF_DEVICE_SUPPORT_SUPPORTED)
    {
        CloseAnfSdkHandle(sdkHandle);
    }
    if (result == ANF_DEVICE_SUPPORT_SUPPORTED)
    {
        ANF_LOG_INFO(kAnfBackendTag,
                     "%s Device support probe: Supported (SR Temporal/Vulkan).",
                     kAnfSdkMarker);
    }
    else
    {
        ANF_LOG_WARN(kAnfBackendTag, "%s Device support probe: %s (%s).",
                     kAnfSdkMarker,
                     result == ANF_DEVICE_SUPPORT_PROBE_FAILED ? "ProbeFailed" : "NotSupported",
                     reason != nullptr ? reason : "ANF SDK capability query failed");
    }
    return result;
}

/// SDK log message callback — routes ANF SDK internal log messages through
/// the native AnfLog system so they appear in Android logcat.
///
/// The SDK only exposes ANF_LOG_LEVEL_ERROR and ANF_LOG_LEVEL_WARNING.
/// Both are mapped to our Warn level so they are visible at the default
/// verbosity threshold (Info).  When verbose logging is enabled the caller
/// can lower the threshold to Verbose to see all SDK messages.
void AnfSdkLogCallback(AnfLogLevel sdkLevel, const char* pMessage)
{
    if (pMessage == nullptr)
    {
        return;
    }

    // Map SDK log level to our internal LogLevel.
    // ANF_LOG_LEVEL_ERROR (1) → Error; ANF_LOG_LEVEL_WARNING (2) → Warn.
    // Any other value (including ANF_LOG_LEVEL_NONE=0, which the SDK
    // promises never to pass) falls through to Warn.
    anf::LogLevel level = anf::LogLevel::Warn;
    if (sdkLevel == ANF_LOG_LEVEL_ERROR)
    {
        level = anf::LogLevel::Error;
    }

    anf::Log(level, "[ANF SDK]", __FILE__, __LINE__, "%s", pMessage);
}

/// Queries the ANF SDK implementation version and logs it for diagnostics.
///
/// This is informational only: a missing entry point or a non-success result
/// logs a single WARN line and returns.  It never affects Initialise().
void LogAnfSdkVersion(PfnAnfQueryAnfVersion pfnQueryVersion)
{
    if (pfnQueryVersion == nullptr)
    {
        ANF_LOG_WARN(kAnfBackendTag,
                     "%s Version: UNAVAILABLE (QueryAnfVersion entry point not provided by SDK).",
                     kAnfSdkMarker);
        return;
    }

    AnfVersion version{};
    const AnfResult queryResult = pfnQueryVersion(&version);
    if (queryResult != ANF_RESULT_SUCCESS)
    {
        ANF_LOG_WARN(kAnfBackendTag, "%s Version: UNAVAILABLE (AnfQueryAnfVersion rc=%u).",
                     kAnfSdkMarker, static_cast<unsigned>(queryResult));
        return;
    }

    ANF_LOG_INFO(kAnfBackendTag, "%s Version: %u.%u.%u", kAnfSdkMarker, version.major,
                 version.minor, version.build);
}

}  // namespace

namespace anf
{

// ---------------------------------------------------------------------------
// Destructor / move
// ---------------------------------------------------------------------------

AnfBackendAdapter::~AnfBackendAdapter()
{
    Shutdown();
}

AnfBackendAdapter::AnfBackendAdapter(AnfBackendAdapter&& other) noexcept
    : m_instance(other.m_instance),
      m_vkCtx(other.m_vkCtx),
      m_technique(other.m_technique),
      m_inputWidth(other.m_inputWidth),
      m_inputHeight(other.m_inputHeight),
      m_outputWidth(other.m_outputWidth),
      m_outputHeight(other.m_outputHeight),
      m_resetHistoryOnNextDispatch(other.m_resetHistoryOnNextDispatch),
      m_cachedFunctions(other.m_cachedFunctions),
      m_sdkHandle(other.m_sdkHandle),
      m_enabled(other.m_enabled),
      m_frameCount(other.m_frameCount)
{
    other.m_instance = nullptr;
    other.m_technique = nullptr;
    other.m_inputWidth = other.m_inputHeight = other.m_outputWidth = other.m_outputHeight = 0;
    other.m_resetHistoryOnNextDispatch = false;
    other.m_cachedFunctions = nullptr;
    other.m_sdkHandle = nullptr;
}

AnfBackendAdapter& AnfBackendAdapter::operator=(AnfBackendAdapter&& other) noexcept
{
    if (this != &other)
    {
        Shutdown();
        m_vkCtx = other.m_vkCtx;
        m_instance = other.m_instance;
        m_technique = other.m_technique;
        m_inputWidth = other.m_inputWidth;
        m_inputHeight = other.m_inputHeight;
        m_outputWidth = other.m_outputWidth;
        m_outputHeight = other.m_outputHeight;
        m_resetHistoryOnNextDispatch = other.m_resetHistoryOnNextDispatch;
        m_cachedFunctions = other.m_cachedFunctions;
        m_sdkHandle = other.m_sdkHandle;
        m_enabled = other.m_enabled;
        m_frameCount = other.m_frameCount;

        other.m_instance = nullptr;
        other.m_technique = nullptr;
        other.m_inputWidth = other.m_inputHeight = other.m_outputWidth = other.m_outputHeight = 0;
        other.m_resetHistoryOnNextDispatch = false;
        other.m_cachedFunctions = nullptr;
        other.m_sdkHandle = nullptr;
    }
    return *this;
}

int AnfBackendAdapter::QueryDeviceSupport(const VulkanContext& vkCtx)
{
    if (vkCtx.m_vkInstance == nullptr || vkCtx.m_vkPhysicalDevice == nullptr ||
        vkCtx.m_vkDevice == nullptr)
    {
        return ANF_DEVICE_SUPPORT_NOT_READY;
    }

    AnfFunctions fnTable{};
    void* sdkHandle = nullptr;
    if (!LoadAnfFunctionTable(&fnTable, &sdkHandle))
    {
#if defined(ANDROID) && !defined(ANF_ENABLE_SDK_STUB)
        const char* loadError = dlerror();
        return CompleteDeviceSupportProbe(
            ANF_DEVICE_SUPPORT_NOT_SUPPORTED,
            loadError != nullptr ? loadError : "libanf.so or GetAnfFunctions is unavailable",
            sdkHandle);
#else
        return CompleteDeviceSupportProbe(ANF_DEVICE_SUPPORT_NOT_SUPPORTED,
                                          "GetAnfFunctions could not be loaded", sdkHandle);
#endif
    }

    if (!HasRequiredAnfFunctions(fnTable))
    {
        return CompleteDeviceSupportProbe(
            ANF_DEVICE_SUPPORT_NOT_SUPPORTED,
            "ANF SDK function table is incomplete (required entry point missing)", sdkHandle);
    }

    AnfInstanceCreateInfo instanceCI{};
    instanceCI.header.type = ANF_STYPE_INSTANCE_CREATE_INFO;
    instanceCI.header.pNext = nullptr;
    instanceCI.logMessageCallback = nullptr;
    instanceCI.logLevel = ANF_LOG_LEVEL_NONE;
    instanceCI.flags = 0;
    instanceCI.clientApi = ANF_CLIENT_API_VULKAN;

    AnfInstance instance{};
    const AnfResult createResult = fnTable.CreateInstance(&instanceCI, &instance);
    if (createResult != ANF_RESULT_SUCCESS || instance == nullptr)
    {
        if (instance != nullptr)
        {
            fnTable.DestroyInstance(instance);
        }
        return CompleteDeviceSupportProbe(
            ANF_DEVICE_SUPPORT_PROBE_FAILED,
            createResult == ANF_RESULT_SUCCESS
                ? "AnfCreateInstance returned a null instance"
                : "AnfCreateInstance failed during capability probe",
            sdkHandle);
    }

    AnfAdapterInfoVulkan adapterInfo{};
    adapterInfo.header.type = ANF_STYPE_ADAPTER_INFO_VULKAN;
    adapterInfo.header.pNext = nullptr;
    adapterInfo.instance = static_cast<VkInstance>(vkCtx.m_vkInstance);
    adapterInfo.physicalDevice = static_cast<VkPhysicalDevice>(vkCtx.m_vkPhysicalDevice);
    adapterInfo.device = static_cast<VkDevice>(vkCtx.m_vkDevice);

    const AnfResult supportResult = fnTable.IsTechniqueSupported(
        instance, ANF_TECHNIQUE_ID_SR_TEMPORAL, &adapterInfo.header);
    const AnfResult destroyResult = fnTable.DestroyInstance(instance);

    if (destroyResult != ANF_RESULT_SUCCESS)
    {
        ANF_LOG_WARN(kAnfBackendTag,
                     "%s Device support probe: temporary AnfInstance destruction failed (%d).",
                     kAnfSdkMarker, static_cast<int>(destroyResult));
    }
    if (supportResult == ANF_RESULT_SUCCESS)
    {
        return CompleteDeviceSupportProbe(ANF_DEVICE_SUPPORT_SUPPORTED, nullptr, sdkHandle);
    }
    if (supportResult == ANF_RESULT_NOT_SUPPORTED)
    {
        return CompleteDeviceSupportProbe(
            ANF_DEVICE_SUPPORT_NOT_SUPPORTED,
            "ANF_RESULT_NOT_SUPPORTED for the SR Temporal technique", sdkHandle);
    }
    std::array<char, 128> failureReason{};
    std::snprintf(failureReason.data(), failureReason.size(),
                  "AnfIsTechniqueSupported failed during capability probe (%d)",
                  static_cast<int>(supportResult));
    return CompleteDeviceSupportProbe(
        ANF_DEVICE_SUPPORT_PROBE_FAILED, failureReason.data(), sdkHandle);
}

// ---------------------------------------------------------------------------
// Lifecycle — SDK path (Vulkan context provided)
// ---------------------------------------------------------------------------

int AnfBackendAdapter::Initialise([[maybe_unused]] const VulkanContext& vkCtx)
{
    if (m_instance != nullptr)
    {
        ANF_LOG_WARN(kAnfBackendTag,
                     "Initialise called on already-initialised adapter — ignoring.");
        return ANF_NATIVE_SUCCESS;
    }

    // 1. Load function pointers from the shared library (or stub) and validate
    //    them before heap-allocating the cache.
    //
    //    Strategy: populate a stack-local AnfFunctions first (no allocation,
    //    no null-pointer risk), validate all required entry points, then
    //    heap-allocate the cache by copy.  This ordering keeps the
    //    new(nothrow) null check immediately adjacent to the first use of the
    //    heap pointer, which allows the MSVC /analyze data-flow engine to
    //    confirm the dereference is safe without triggering C28182.
    //
    //    On Android (without ANF_ENABLE_SDK_STUB) GetAnfFunctions is loaded
    //    at runtime via dlopen/dlsym so that the build succeeds even when
    //    libanf.so is absent from the link-time sysroot.  If libanf.so is
    //    not installed on the device, Initialise() returns -1 with a clear
    //    diagnostic rather than crashing with an unresolved symbol.
    AnfFunctions fnTable{};
    void* sdkHandle = nullptr;
    if (!LoadAnfFunctionTable(&fnTable, &sdkHandle))
    {
#if defined(ANDROID) && !defined(ANF_ENABLE_SDK_STUB)
        const char* loadError = dlerror();
        ANF_LOG_ERROR(kAnfBackendTag,
                      "dlopen(\"libanf.so\") failed — SDK not installed on device. "
                      "dlerror: %s",
                      loadError != nullptr ? loadError : "(null)");
        ANF_LOG_ERROR(kAnfBackendTag, "%s Init: FAILED (libanf.so not found — dlopen error, rc=-1)",
                      kAnfSdkMarker);
#else
        ANF_LOG_ERROR(kAnfBackendTag, "GetAnfFunctions could not be loaded.");
#endif
        return ANF_NATIVE_GENERIC_ERROR;
    }

    // Guard against a partially-populated function table (e.g. an older SDK
    // that does not export all entry points, including the capability query).
    // Failing early here is safer than dereferencing a null function pointer.
    if (!HasRequiredAnfFunctions(fnTable))
    {
        ANF_LOG_ERROR(kAnfBackendTag,
                      "GetAnfFunctions returned a null entry point — "
                      "SDK library may be missing or incompatible.");
        // Emit contiguous marker: "[ANF SDK] Init: FAILED" appears verbatim in
        // the "msg" field of the raw logcat/stderr output so CI can grep for it.
        ANF_LOG_ERROR(kAnfBackendTag,
                      "%s Init: FAILED (libanf.so load error — null entry point, rc=-1)",
                      kAnfSdkMarker);
        CloseAnfSdkHandle(sdkHandle);
        return ANF_NATIVE_GENERIC_ERROR;
    }

    // libanf.so loaded and all required entry points resolved successfully.
    // Emit contiguous marker in the "msg" field.
    ANF_LOG_INFO(kAnfBackendTag, "%s Init: libanf.so loaded OK", kAnfSdkMarker);

    // 2. Create the ANF instance using the validated stack-local function table.
    AnfInstanceCreateInfo instanceCI{};
    instanceCI.header.type = ANF_STYPE_INSTANCE_CREATE_INFO;
    instanceCI.header.pNext = nullptr;
    // Route SDK internal log messages through our AnfLog system so they
    // appear in Android logcat.  ANF_LOG_LEVEL_WARNING enables both ERROR
    // and WARNING messages from the SDK (the most verbose level the SDK
    // supports).
    instanceCI.logMessageCallback = AnfSdkLogCallback;
    instanceCI.logLevel = ANF_LOG_LEVEL_WARNING;
    instanceCI.flags = 0;
    instanceCI.clientApi = ANF_CLIENT_API_VULKAN;

    AnfInstance instance{};
    AnfResult result = fnTable.CreateInstance(&instanceCI, &instance);
    if (result != ANF_RESULT_SUCCESS)
    {
        ANF_LOG_ERROR(kAnfBackendTag, "AnfCreateInstance failed: %u",
                      static_cast<unsigned>(result));
        ANF_LOG_ERROR(kAnfBackendTag, "%s Init: FAILED (CreateInstance error %u, rc=-1)",
                      kAnfSdkMarker, static_cast<unsigned>(result));
        if (instance != nullptr)
        {
            fnTable.DestroyInstance(instance);
        }
        CloseAnfSdkHandle(sdkHandle);
        return ANF_NATIVE_GENERIC_ERROR;
    }

    AnfAdapterInfoVulkan adapterInfo{};
    adapterInfo.header.type = ANF_STYPE_ADAPTER_INFO_VULKAN;
    adapterInfo.header.pNext = nullptr;
    adapterInfo.instance = static_cast<VkInstance>(vkCtx.m_vkInstance);
    adapterInfo.physicalDevice = static_cast<VkPhysicalDevice>(vkCtx.m_vkPhysicalDevice);
    adapterInfo.device = static_cast<VkDevice>(vkCtx.m_vkDevice);

    result = fnTable.SetInstanceClientAPIAdapterInfo(instance, &adapterInfo.header);
    if (result != ANF_RESULT_SUCCESS)
    {
        ANF_LOG_ERROR(kAnfBackendTag, "AnfSetInstanceClientAPIAdapterInfo failed: %u",
                      static_cast<unsigned>(result));
        ANF_LOG_ERROR(kAnfBackendTag,
                      "%s Init: FAILED (SetInstanceClientAPIAdapterInfo error %u, rc=-1)",
                      kAnfSdkMarker, static_cast<unsigned>(result));
        fnTable.DestroyInstance(instance);
        CloseAnfSdkHandle(sdkHandle);
        return -1;
    }

    // 3. Cache the validated SDK function table. The SR technique is created lazily
    //    on the first dispatch with validated dynamic dimensions and recreated
    //    transactionally when dimensions change.

    // 4. All SDK calls succeeded.  Heap-allocate the function-pointer cache by
    //    copying the validated stack-local table.  The null check for the
    //    heap pointer is immediately adjacent to its first use (storing it in
    //    m_cachedFunctions), so the MSVC /analyze engine can confirm the
    //    dereference is safe (no C28182).
    auto* cachedFunctions = new (std::nothrow) AnfFunctions(fnTable);
    if (cachedFunctions == nullptr)
    {
        ANF_LOG_ERROR(kAnfBackendTag, "Initialise: failed to allocate SDK state cache.");
        fnTable.DestroyInstance(instance);
        CloseAnfSdkHandle(sdkHandle);
        return ANF_NATIVE_INTERNAL_ERROR;
    }

    m_vkCtx = vkCtx;
    m_instance = instance;
    m_technique = nullptr;
    m_cachedFunctions = cachedFunctions;
#if defined(ANDROID) && !defined(ANF_ENABLE_SDK_STUB)
    m_sdkHandle = sdkHandle;  // Ownership transferred; closed in Shutdown().
#endif
    m_enabled = false;
    m_frameCount = 0;
    m_inputWidth = m_inputHeight = m_outputWidth = m_outputHeight = 0;
    m_resetHistoryOnNextDispatch = false;

    // Query the SDK implementation version via the validated cached table.
    // Best-effort diagnostics only: a failure here is logged but never fails
    // Initialise().
    LogAnfSdkVersion(cachedFunctions->QueryAnfVersion);

    // Emit stable CI-parseable markers: init success and backend configuration.
    // The full marker string is embedded in the "msg" field so that raw
    // logcat/stderr output contains the contiguous substring for CI grepping.
    ANF_LOG_INFO(kAnfBackendTag, "%s Init: SUCCESS", kAnfSdkMarker);
    ANF_LOG_INFO(kAnfBackendTag, "%s Backend: Vulkan SR ready for dynamic 2x command-list-dispatch",
                 kAnfSdkMarker);
    ANF_LOG_INFO(kAnfBackendTag, "Backend initialised (real SDK).");
    return ANF_NATIVE_SUCCESS;
}

// ---------------------------------------------------------------------------
// Lifecycle — shutdown
// ---------------------------------------------------------------------------

void AnfBackendAdapter::Shutdown()
{
    if (m_instance == nullptr)
    {
        return;
    }

    AnfFunctions* cachedFn = m_cachedFunctions;

    // Guard against a partially-populated function table (C6011).
    // If the SDK entry points are missing we cannot clean up properly, but
    // we still reset our own state so the adapter is not left in a
    // half-initialised condition.
    if (cachedFn == nullptr || cachedFn->DestroyTechnique == nullptr ||
        cachedFn->DestroyInstance == nullptr)
    {
        ANF_LOG_ERROR(kAnfBackendTag,
                      "Cached AnfFunctions has null entry points during Shutdown — "
                      "SDK resources may leak.");
    }
    else
    {
        if (m_technique != nullptr)
        {
            cachedFn->DestroyTechnique(m_instance, m_technique);
        }
        cachedFn->DestroyInstance(m_instance);
    }

    delete cachedFn;  // NOLINT(cppcoreguidelines-owning-memory)
    m_cachedFunctions = nullptr;

#if defined(ANDROID) && !defined(ANF_ENABLE_SDK_STUB)
    // Close the dlopen handle for libanf.so now that all SDK objects have
    // been destroyed.  This must happen after DestroyInstance/DestroyTechnique
    // because those calls still execute code inside libanf.so.
    if (m_sdkHandle != nullptr)
    {
        dlclose(m_sdkHandle);
        m_sdkHandle = nullptr;
    }
#endif

    ANF_LOG_INFO(kAnfBackendTag, "Backend shut down.");
    m_instance = nullptr;
    m_technique = nullptr;
    m_enabled = false;
    m_frameCount = 0;
    m_inputWidth = m_inputHeight = m_outputWidth = m_outputHeight = 0;
    m_resetHistoryOnNextDispatch = false;
}

// ---------------------------------------------------------------------------
// Control
// ---------------------------------------------------------------------------

int AnfBackendAdapter::SetEnabled(bool enabled)
{
    if (m_instance == nullptr)
    {
        ANF_LOG_ERROR(kAnfBackendTag, "SetEnabled called on uninitialised adapter.");
        return ANF_NATIVE_INVALID_HANDLE_OR_PARAMS;
    }

    // The ANF SDK does not have a dedicated enable/disable call.
    // Enabling/disabling SR is achieved by choosing whether to call
    // AnfDispatchTechnique (enabled) or bypassing it (disabled) each frame.
    m_enabled = enabled;
    ANF_LOG_INFO(kAnfBackendTag, "Super Resolution %s.", enabled ? "enabled" : "disabled");
    return ANF_NATIVE_SUCCESS;
}

int AnfBackendAdapter::PrepareTechnique(
    [[maybe_unused]] uint32_t inputWidth, [[maybe_unused]] uint32_t inputHeight,
    [[maybe_unused]] uint32_t outputWidth, [[maybe_unused]] uint32_t outputHeight,
    [[maybe_unused]] uint32_t techniqueId, [[maybe_unused]] uint32_t clientApi,
    [[maybe_unused]] uint32_t maxInFlight, [[maybe_unused]] uint64_t techniqueFlags)
{
    if (m_instance == nullptr)
    {
        return ANF_NATIVE_INVALID_HANDLE_OR_PARAMS;
    }

    AnfFunctions* cachedFn = m_cachedFunctions;

    // Guard against a partially-populated function table (C6011).
    if (cachedFn == nullptr || cachedFn->DispatchTechnique == nullptr ||
        cachedFn->CreateTechnique == nullptr || cachedFn->DestroyTechnique == nullptr)
    {
        ANF_LOG_ERROR(kAnfBackendTag,
                      "Cached AnfFunctions has null DispatchTechnique — "
                      "SDK library may be missing or incompatible.");
        return ANF_NATIVE_GENERIC_ERROR;
    }

    if (inputWidth == 0 || inputHeight == 0 || outputWidth == 0 || outputHeight == 0 ||
        outputWidth != inputWidth * 2U || outputHeight != inputHeight * 2U)
    {
        ANF_LOG_ERROR(kAnfBackendTag,
                      "PrepareTechnique rejected unsupported dimensions %ux%u->%ux%u; SDK path "
                      "requires 2x SR.",
                      inputWidth, inputHeight, outputWidth, outputHeight);
        return ANF_NATIVE_INVALID_DIMENSIONS;
    }

    if (techniqueId != ANF_TECHNIQUE_ID_SR_TEMPORAL || clientApi != ANF_CLIENT_API_VULKAN ||
        maxInFlight != 3U || techniqueFlags != 0U)
    {
        ANF_LOG_ERROR(kAnfBackendTag,
                      "PrepareTechnique rejected unsupported create inputs techniqueId=%u "
                      "clientApi=%u maxInFlight=%u flags=%llu.",
                      techniqueId, clientApi, maxInFlight,
                      static_cast<unsigned long long>(techniqueFlags));
        return ANF_NATIVE_UNSUPPORTED_CREATE_INPUTS;
    }

    const bool hasActiveTechnique = (m_technique != nullptr);
    const bool dimensionsChanged =
        hasActiveTechnique && (m_inputWidth != inputWidth || m_inputHeight != inputHeight ||
                               m_outputWidth != outputWidth || m_outputHeight != outputHeight);

    if (!hasActiveTechnique || dimensionsChanged)
    {
        AnfSRCreateInfo srCI{};
        srCI.header.type = ANF_STYPE_SR_CREATE_INFO;
        srCI.header.pNext = nullptr;
        srCI.inputSize = {inputWidth, inputHeight};
        srCI.outputSize = {outputWidth, outputHeight};

        AnfTechniqueVulkanCreateInfo vkCI{};
        vkCI.header.type = ANF_STYPE_TECHNIQUE_VULKAN_CREATE_INFO;
        vkCI.header.pNext = nullptr;

        AnfTechniqueCreateInfo techniqueCI{};
        techniqueCI.header.type = ANF_STYPE_TECHNIQUE_CREATE_INFO;
        techniqueCI.header.pNext = nullptr;
        techniqueCI.techniqueId = static_cast<AnfTechniqueId>(techniqueId);
        techniqueCI.flags = static_cast<AnfTechniqueCreateFlags>(techniqueFlags);
        techniqueCI.maxInFlight = maxInFlight;
        techniqueCI.pClientApiCreateInfo = &vkCI.header;
        techniqueCI.pTechniqueGroupCreateInfo = &srCI.header;

        AnfTechnique newTechnique{};
        const AnfResult createResult =
            cachedFn->CreateTechnique(m_instance, &techniqueCI, &newTechnique);
        if (createResult != ANF_RESULT_SUCCESS)
        {
            ANF_LOG_ERROR(kAnfBackendTag, "AnfCreateTechnique failed for %ux%u->%ux%u: %u",
                          inputWidth, inputHeight, outputWidth, outputHeight,
                          static_cast<unsigned>(createResult));
            return ANF_NATIVE_GENERIC_ERROR;
        }
        AnfTechnique oldTechnique = m_technique;
        m_technique = newTechnique;
        m_inputWidth = inputWidth;
        m_inputHeight = inputHeight;
        m_outputWidth = outputWidth;
        m_outputHeight = outputHeight;
        if (dimensionsChanged)
        {
            m_resetHistoryOnNextDispatch = true;
            ANF_LOG_INFO(kAnfBackendTag,
                         "PrepareTechnique: dimensions changed; temporal history reset will be "
                         "forced on the next dispatch.");
        }
        if (oldTechnique != nullptr)
        {
            cachedFn->DestroyTechnique(m_instance, oldTechnique);
        }
        ANF_LOG_INFO(kAnfBackendTag,
                     "%s Backend: Vulkan SR %ux%u->%ux%u command-list-dispatch maxInFlight=%u",
                     kAnfSdkMarker, inputWidth, inputHeight, outputWidth, outputHeight,
                     maxInFlight);
    }

    return ANF_NATIVE_SUCCESS;
}

int AnfBackendAdapter::Dispatch(
    [[maybe_unused]] VkImage inputColor, [[maybe_unused]] VkImage outputColor,
    [[maybe_unused]] VkImage depth, [[maybe_unused]] VkImage motionVectors,
    [[maybe_unused]] float jitterX, [[maybe_unused]] float jitterY, [[maybe_unused]] bool reset,
    [[maybe_unused]] VkCommandBuffer commandBufferVk, [[maybe_unused]] uint32_t depthFormat,
    [[maybe_unused]] uint32_t inputWidth, [[maybe_unused]] uint32_t inputHeight,
    [[maybe_unused]] uint32_t outputWidth, [[maybe_unused]] uint32_t outputHeight)
{
    if (m_instance == nullptr)
    {
        return ANF_NATIVE_INVALID_HANDLE_OR_PARAMS;
    }

    if (!m_enabled)
    {
        return ANF_NATIVE_SUCCESS;  // Success, but do nothing
    }

    if (m_technique == nullptr || m_inputWidth != inputWidth || m_inputHeight != inputHeight ||
        m_outputWidth != outputWidth || m_outputHeight != outputHeight)
    {
        ANF_LOG_ERROR(kAnfBackendTag,
                      "Dispatch rejected unprepared dimensions %ux%u->%ux%u; active technique is "
                      "%ux%u->%ux%u.",
                      inputWidth, inputHeight, outputWidth, outputHeight, m_inputWidth,
                      m_inputHeight, m_outputWidth, m_outputHeight);
        return ANF_NATIVE_TECHNIQUE_NOT_PREPARED;
    }

    AnfFunctions* cachedFn = m_cachedFunctions;
    if (cachedFn == nullptr || cachedFn->DispatchTechnique == nullptr)
    {
        ANF_LOG_ERROR(kAnfBackendTag,
                      "Cached AnfFunctions has null DispatchTechnique — SDK library may be missing "
                      "or incompatible.");
        return ANF_NATIVE_GENERIC_ERROR;
    }

    // Preserve startup/health markers without paying Android logcat or managed-callback costs
    // every frame. Periodic markers remain frequent enough for long-running device validation.
    const int64_t dispatchFrame = m_frameCount + 1;
    const bool shouldLogInference = dispatchFrame <= 3 || dispatchFrame % 300 == 0;

    // ANF SDK v0.18 requires 4 resources in a specific order:
    // 0: Depth, 1: Motion Vectors, 2: Input Color, 3: Output Color
    std::array<AnfResourceParamDesc, 4> resources{};

    auto fillResource = [](AnfResourceParamDesc& res, AnfResourceLabel label, AnfResourceType type,
                           AnfFormat format, VkImage handle, uint32_t width, uint32_t height,
                           VkImageLayout layout)
    {
        res.header.type = ANF_STYPE_RESOURCE_PARAM_DESC;
        res.header.pNext = nullptr;
        res.resourceLabel = label;
        res.resourceDesc.header.type = ANF_STYPE_RESOURCE_DESC;
        res.resourceDesc.header.pNext = nullptr;
        res.resourceDesc.type = type;
        res.resourceDesc.format = format;
        res.resourceDesc.layout = static_cast<uint32_t>(layout);
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-union-access)
        res.resourceDesc.textureDims.width = width;
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-union-access)
        res.resourceDesc.textureDims.height = height;
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-union-access)
        res.resourceDesc.textureDims.numArrayLayers = 1;
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-union-access)
        res.resourceDesc.textureDims.mipCount = 1;
        // NOLINTNEXTLINE(performance-no-int-to-ptr)
        res.resourceDesc.resource = reinterpret_cast<void*>(handle);
    };

    fillResource(resources[0], ANF_RESOURCE_LABEL_DEPTH, ANF_RESOURCE_TYPE_TEXTURE2D,
                 static_cast<AnfFormat>(depthFormat), depth, inputWidth, inputHeight,
                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    fillResource(resources[1], ANF_RESOURCE_LABEL_MOTION_VECTORS, ANF_RESOURCE_TYPE_TEXTURE2D,
                 ANF_FORMAT_R16G16_FLOAT, motionVectors, inputWidth, inputHeight,
                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    fillResource(resources[2], ANF_RESOURCE_LABEL_INPUT_COLOR, ANF_RESOURCE_TYPE_TEXTURE2D,
                 ANF_FORMAT_B10G11R11_UFLOAT, inputColor, inputWidth, inputHeight,
                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    // The SDK rejects ANF_FORMAT_R16G16B16A16_FLOAT (format 6) for the output
    // color resource (label 3): on-device it returns
    // "Invalid format 6 provided for input resource with label (3)" and
    // DispatchTechnique fails with ANF_RESULT_ERROR_INVALID_PARAMETER (5).
    // The working Unreal SR path creates the output as PF_FloatR11G11B10
    // (-> ANF_FORMAT_B10G11R11_UFLOAT) by default, matching the input color
    // format.  Use the same format here; the C# SDK output texture
    // (ANFUpscaler.cs) is created with the matching B10G11R11_UFloatPack32.
    fillResource(resources[3], ANF_RESOURCE_LABEL_OUTPUT_COLOR, ANF_RESOURCE_TYPE_TEXTURE2D,
                 ANF_FORMAT_B10G11R11_UFLOAT, outputColor, outputWidth, outputHeight,
                 VK_IMAGE_LAYOUT_GENERAL);

    AnfSRDispatch srDispatch{};
    srDispatch.header.type = ANF_STYPE_SR_DISPATCH;
    srDispatch.header.pNext = nullptr;
    srDispatch.jitterOffset = {jitterX, jitterY};

    const bool dispatchReset = reset || m_resetHistoryOnNextDispatch;
    AnfTechniqueDispatchInfo dispatchInfo{};
    dispatchInfo.header.type = ANF_STYPE_TECHNIQUE_DISPATCH_INFO;
    dispatchInfo.header.pNext = nullptr;
    dispatchInfo.commandList = static_cast<AnfClientCommandList>(commandBufferVk);
    dispatchInfo.pResources = resources.data();
    dispatchInfo.numResources = static_cast<uint32_t>(resources.size());
    dispatchInfo.reset = dispatchReset ? ANF_TRUE : ANF_FALSE;
    dispatchInfo.pTechniqueGroupDispatchInfo = &srDispatch.header;

    const AnfResult result = cachedFn->DispatchTechnique(m_technique, &dispatchInfo);
    if (result != ANF_RESULT_SUCCESS)
    {
        ANF_LOG_ERROR(kAnfBackendTag, "DispatchTechnique failed: %u",
                      static_cast<unsigned>(result));
        return ANF_NATIVE_GENERIC_ERROR;
    }

    m_resetHistoryOnNextDispatch = false;
    m_frameCount = dispatchFrame;
    if (shouldLogInference)
    {
        ANF_LOG_INFO(kAnfBackendTag, "%s Inference: START (frame %lld)", kAnfSdkMarker,
                     m_frameCount);
        ANF_LOG_INFO(kAnfBackendTag, "%s Inference: SUCCESS (frame %lld)", kAnfSdkMarker,
                     m_frameCount);
        ANF_LOG_INFO(kAnfBackendTag, "%s Output: %ux%u RGBA buffer produced (frame %lld)",
                     kAnfSdkMarker, outputWidth, outputHeight, m_frameCount);
    }
    return ANF_NATIVE_SUCCESS;
}

}  // namespace anf

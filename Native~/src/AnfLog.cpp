//=============================================================================
//
// Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries. 
// SPDX-License-Identifier: BSD-3-Clause-Clear
//
//=============================================================================


#include "AnfLog.h"

#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>

#ifdef __ANDROID__
#include <android/log.h>
#endif

namespace anf
{

namespace
{

constexpr const char* kNativeLogPrefix = "[ANF-Native]";

// Global verbosity threshold.  Only messages at or above this level are emitted.
// Default: Info — Verbose and Debug messages are suppressed unless explicitly enabled.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables)
std::atomic<int> gLogVerbosityLevel{static_cast<int>(LogLevel::Info)};

// Global callback for Unity logging
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables)
std::atomic<LogCallback> gUnityLogCallback{nullptr};

const char* LevelString(LogLevel level)
{
    switch (level)
    {
        case LogLevel::Verbose:
            return "VERBOSE";
        case LogLevel::Debug:
            return "DEBUG";
        case LogLevel::Info:
            return "INFO";
        case LogLevel::Warn:
            return "WARN";
        case LogLevel::Error:
            return "ERROR";
        default:
            return "UNKNOWN";
    }
}

/// Escape a string for JSON: replace \ with \\ and " with \".
/// Writes at most outSize-1 characters plus a null terminator.
void JsonEscape(const char* inputStr, char* outputStr, size_t outSize)
{
    if (outSize == 0)
    {
        return;
    }

    if (inputStr == nullptr)
    {
        outputStr[0] = '\0';
        return;
    }

    size_t outIdx = 0;
    for (size_t i = 0; inputStr[i] != '\0' && outIdx + 2 < outSize; ++i)
    {
        if (inputStr[i] == '\\' || inputStr[i] == '"')
        {
            outputStr[outIdx++] = '\\';
        }
        outputStr[outIdx++] = inputStr[i];
    }
    outputStr[outIdx] = '\0';
}

const char* ShortFileName(const char* file)
{
    if (file == nullptr)
    {
        return "";
    }

    const char* shortFile = file;
    const char* lastSlash = std::strrchr(file, '/');
    const char* lastBackslash = std::strrchr(file, '\\');
    if ((lastSlash != nullptr) && (lastBackslash != nullptr))
    {
        shortFile = (lastSlash > lastBackslash) ? lastSlash + 1 : lastBackslash + 1;
    }
    else if (lastSlash != nullptr)
    {
        shortFile = lastSlash + 1;
    }
    else if (lastBackslash != nullptr)
    {
        shortFile = lastBackslash + 1;
    }

    return shortFile;
}

/// Map our LogLevel to the Android log priority used by __android_log_print.
#ifdef __ANDROID__
android_LogPriority ToAndroidPriority(const char* levelString)
{
    // Guard against null pointer before any string operations.
    if (levelString == nullptr)
    {
        return ANDROID_LOG_DEFAULT;
    }

    // Switch on the first character to avoid redundant strcmp calls for
    // strings that cannot possibly match (all known level strings start with
    // a unique letter: V, D, I, W, E).
    switch (levelString[0])
    {
        case 'V':  // VERBOSE
            if (std::strcmp(levelString, "VERBOSE") == 0)
            {
                return ANDROID_LOG_VERBOSE;
            }
            break;
        case 'D':  // DEBUG
            if (std::strcmp(levelString, "DEBUG") == 0)
            {
                return ANDROID_LOG_DEBUG;
            }
            break;
        case 'I':  // INFO
            if (std::strcmp(levelString, "INFO") == 0)
            {
                return ANDROID_LOG_INFO;
            }
            break;
        case 'W':  // WARN
            if (std::strcmp(levelString, "WARN") == 0)
            {
                return ANDROID_LOG_WARN;
            }
            break;
        case 'E':  // ERROR
            if (std::strcmp(levelString, "ERROR") == 0)
            {
                return ANDROID_LOG_ERROR;
            }
            break;
        default:
            break;
    }
    return ANDROID_LOG_DEFAULT;
}
#endif  // __ANDROID__

void EmitLogLine(const char* levelString, const char* tag, const char* file, int line,
                 const char* fmt, va_list args)
{
    // Format the user message once, then reuse the escaped representation for output.
    std::array<char, 512> msgBuf{};
    vsnprintf(msgBuf.data(), msgBuf.size(), fmt, args);

    // Primary path: route through the Unity log callback when one is registered.
    // The callback is installed by the managed side (AnfSampleController) and
    // forwards messages to Unity's Debug.Log / Debug.LogWarning / Debug.LogError.
    // When the callback is set, Android logcat emission is skipped to avoid
    // double-emitting the same message.
    auto callback = gUnityLogCallback.load();
    if (callback != nullptr)
    {
        // Map the level string to the native integer expected by the managed callback.
        // Values must match anf::LogLevel: 0=Verbose, 1=Debug, 2=Info, 3=Warn, 4=Error.
        int levelInt = 2;  // Info by default
        if (std::strcmp(levelString, "VERBOSE") == 0)
        {
            levelInt = 0;
        }
        else if (std::strcmp(levelString, "DEBUG") == 0)
        {
            levelInt = 1;
        }
        else if (std::strcmp(levelString, "WARN") == 0)
        {
            levelInt = 3;
        }
        else if (std::strcmp(levelString, "ERROR") == 0)
        {
            levelInt = 4;
        }

        std::array<char, 1024> unityMsgBuf{};
        snprintf(unityMsgBuf.data(), unityMsgBuf.size(),
                 "%s [%s] %s (at %s:%d)",
                 kNativeLogPrefix, tag, msgBuf.data(), ShortFileName(file), line);
        callback(levelInt, unityMsgBuf.data());
        // Unity callback handled the message — skip the Android logcat fallback.
        return;
    }

    // Fallback path: no Unity callback is registered.
    // Emit directly to the platform output so logs are not silently dropped.
#ifdef __ANDROID__
    // On Android emit to logcat via __android_log_print.
    // Format: [ANF-Native] {"level":"...","tag":"...","msg":"...","file":"...","line":N}
    // The Android log tag is kNativeLogPrefix so all ANF native messages are
    // filterable with: adb logcat -s "[ANF-Native]"
    // This path is only reached when no Unity callback is installed (e.g. before
    // AnfSampleController._EmitStartupDiagnostics() runs, or in non-sample builds).
    std::array<char, 128> escapedTag{};
    JsonEscape(tag, escapedTag.data(), escapedTag.size());

    std::array<char, 512> escapedMsg{};
    JsonEscape(msgBuf.data(), escapedMsg.data(), escapedMsg.size());

    std::array<char, 128> escapedFile{};
    JsonEscape(ShortFileName(file), escapedFile.data(), escapedFile.size());

    const android_LogPriority priority = ToAndroidPriority(levelString);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): __android_log_print is the Android logcat API.
    __android_log_print(priority, kNativeLogPrefix,
                        "{\"level\":\"%s\",\"tag\":\"%s\",\"msg\":\"%s\",\"file\":\"%s\",\"line\":%d}",
                        levelString, escapedTag.data(), escapedMsg.data(), escapedFile.data(), line);
#else
    std::array<char, 128> escapedTag{};
    JsonEscape(tag, escapedTag.data(), escapedTag.size());

    std::array<char, 512> escapedMsg{};
    JsonEscape(msgBuf.data(), escapedMsg.data(), escapedMsg.size());

    std::array<char, 128> escapedFile{};
    JsonEscape(ShortFileName(file), escapedFile.data(), escapedFile.size());

    // Emit a single prefixed JSONL line to stderr.
    // Format: [ANF-Native] {"level":"INFO","tag":"ANF","msg":"...","file":"...","line":N}
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): fprintf is the required C stdio API here.
    fprintf(stderr,
            "%s {\"level\":\"%s\",\"tag\":\"%s\",\"msg\":\"%s\",\"file\":\"%s\",\"line\":%d}\n",
            kNativeLogPrefix, levelString, escapedTag.data(), escapedMsg.data(), escapedFile.data(),
            line);
#endif  // __ANDROID__
}

}  // anonymous namespace

void SetLogVerbosity(LogLevel level)
{
    gLogVerbosityLevel.store(static_cast<int>(level));
}

LogLevel GetLogVerbosity()
{
    return static_cast<LogLevel>(gLogVerbosityLevel.load());
}

void SetUnityLogCallback(LogCallback callback)
{
    gUnityLogCallback.store(callback);
}

void Log(LogLevel level, const char* tag, const char* file, int line, const char* fmt, ...)
{
    // Filter: discard messages below the current verbosity threshold.
    if (static_cast<int>(level) < gLogVerbosityLevel.load())
    {
        return;
    }

    va_list args;  // NOLINT(cppcoreguidelines-init-variables)
    // va_list is an array on this ABI; C varargs macros require its decay.
    // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-array-to-pointer-decay)
    va_start(args, fmt);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-array-to-pointer-decay)
    EmitLogLine(LevelString(level), tag, file, line, fmt, args);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-array-to-pointer-decay)
    va_end(args);
}

}  // namespace anf

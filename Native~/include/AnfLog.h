//=============================================================================
//
// Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries. 
// SPDX-License-Identifier: BSD-3-Clause-Clear
//
//=============================================================================

#pragma once

#include <cstdarg>
#include <cstdint>

namespace anf
{

/// Log severity levels, ordered from most-verbose to least-verbose.
/// Only messages at or above the current verbosity threshold are emitted.
enum class LogLevel : std::uint8_t
{
    Verbose = 0,  ///< Fine-grained diagnostic output (most verbose).
    Debug   = 1,  ///< Developer debug information.
    Info    = 2,  ///< General informational messages.
    Warn    = 3,  ///< Recoverable warnings.
    Error   = 4,  ///< Non-recoverable errors (least verbose / always emitted by default).
};

/// Sets the minimum log level that will be emitted.
/// Messages with a level strictly below this threshold are silently discarded.
/// Thread-safe; may be called at any time during the process lifetime.
/// Default threshold: LogLevel::Info (Verbose and Debug messages are suppressed).
void SetLogVerbosity(LogLevel level);

/// Returns the current minimum log level threshold.
/// Thread-safe.
LogLevel GetLogVerbosity();

/// Callback type for routing native logs to Unity's Debug.Log.
using LogCallback = void (*)(int level, const char* message);

/// Registers the callback used to route native log messages to Unity.
///
/// When a non-null callback is set, every log message that passes the current
/// verbosity threshold is forwarded to the callback instead of being written
/// to Android logcat or stderr.  The Android logcat path is used only as a
/// fallback when no callback is registered (e.g. before the managed side
/// installs one, or in non-sample builds).
///
/// Pass nullptr to unregister the callback and revert to the fallback path.
/// Thread-safe; the callback pointer is stored in a std::atomic.
void SetUnityLogCallback(LogCallback callback);

/// Emits a structured log entry.
///
/// If a Unity log callback has been registered via SetUnityLogCallback, the
/// message is forwarded to that callback and no other output is produced.
/// If no callback is registered, the message is written to the platform
/// fallback: Android logcat (via __android_log_print) on Android, or a
/// single prefixed JSONL line to stderr on other platforms.
///
/// The message is discarded when its level is below the current verbosity
/// threshold set by SetLogVerbosity.
///
/// Format when using the stderr/logcat fallback:
///   [ANF-Native] {"level":"INFO","tag":"ANF","msg":"...","file":"...","line":N}
void Log(LogLevel level, const char* tag, const char* file, int line, const char* fmt, ...);

}  // namespace anf

// Convenience macros — always include file/line context.
// Variadic macros are required here because __FILE__ and __LINE__ must be
// captured at the call site; a constexpr variadic template function cannot
// capture these implicitly.
// NOLINTBEGIN(cppcoreguidelines-macro-usage)
#define ANF_LOG_VERBOSE(tag, ...) \
    ::anf::Log(::anf::LogLevel::Verbose, (tag), __FILE__, __LINE__, __VA_ARGS__)
#define ANF_LOG_DEBUG(tag, ...) \
    ::anf::Log(::anf::LogLevel::Debug, (tag), __FILE__, __LINE__, __VA_ARGS__)
#define ANF_LOG_INFO(tag, ...) \
    ::anf::Log(::anf::LogLevel::Info, (tag), __FILE__, __LINE__, __VA_ARGS__)
#define ANF_LOG_WARN(tag, ...) \
    ::anf::Log(::anf::LogLevel::Warn, (tag), __FILE__, __LINE__, __VA_ARGS__)
#define ANF_LOG_ERROR(tag, ...) \
    ::anf::Log(::anf::LogLevel::Error, (tag), __FILE__, __LINE__, __VA_ARGS__)
// NOLINTEND(cppcoreguidelines-macro-usage)

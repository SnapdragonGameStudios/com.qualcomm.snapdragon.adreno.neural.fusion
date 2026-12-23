# Changelog

All notable changes to `com.qualcomm.snapdragon.adreno.neural.fusion` will be documented in this file.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/).
This project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

---

## [1.3.0]

### Added
- Support for Unity 6.7 (6000.7.x, Core/URP 17.7.x) alongside Unity 6.6.
- ANF reports when a device cannot run it, so URP falls back to another upscaler.
- Reference-only C/C++ source and headers for the native plugin under `Native~/`
  (`src/` and `include/`).

### Changed
- The package no longer depends on `com.unity.ugui` or `com.unity.inputsystem`.

### Upgrade notes
- Unity 6.7: add ANF (`qualcomm.anf`) to the URP Asset's upscaler priority list;
  the Unity 6.6 selection does not carry over.

## [1.2.0]
- Updated internal ANF SDK

## [1.1.0]

### Changed
- Updated minimum supported Unity version to 6000.6.2f1.
- Updated internal ANF SDK

## [1.0.0]

### Added

- Initial version of the ANF Upscaler Plugin for Unity

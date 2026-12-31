# Changelog

All notable changes to this project will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.0.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [1.0.0] - 2026-12-31

### Added
- Initial release of MCBE-LEAudio-Fix (`preload-native` Windows x64 mod).
- Raises FMOD DSP buffer size from GameCore's 512 samples to PC-standard 1024 x 4 (configurable).
- Patches `IAudioClient::Initialize` shared-mode `hnsBufferDuration` from `0` to `80 ms` (configurable) with safe fallback.
- Populates `WAVEFORMATEXTENSIBLE::dwChannelMask` from endpoint mix format when FMOD passes `0`.
- Registers FMOD's WASAPI mixer thread with Windows MMCSS (`Pro Audio`, high priority).
- Extends FMOD WASAPI `WaitForMultipleObjects` timeout from `100 ms` to `1000 ms` to stop transient LE Audio jitter from triggering synchronous Main-Thread FMOD resets and frame freezes.
- Filters non-render (capture/microphone) `IMMNotificationClient` events to prevent Bluetooth mic churn from resetting audio playback.
- Adds INI configuration (`mcbe_leaudio_fix.ini`) and diagnostic logging (`mcbe_leaudio_fix.log`).

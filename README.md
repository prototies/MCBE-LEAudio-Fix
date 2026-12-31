# MCBE-LEAudio-Fix

[![中文](https://img.shields.io/badge/中文-informational?style=for-the-badge)](README_zh.md)

> **Note:** Currently only supports the **Windows x64 (GDK)** client.

Fixes audio crackling and synchronized frame stuttering in Minecraft: Bedrock Edition when using **Bluetooth LE Audio (LC3)** headsets on Windows 11.

---

## Root Cause

Minecraft: Bedrock Edition on Windows (GDK) ships a **GameCore** build of `fmod.dll` configured for Xbox consoles rather than desktop Bluetooth audio stacks:

1. **Zero-duration WASAPI Buffer (`hnsBufferDuration = 0`) & 512-sample DSP Block**
   - GameCore `fmod.dll` initializes shared-mode WASAPI with `hnsBufferDuration = 0` (requesting the minimum single engine period) and a `512`-sample DSP block, leaving virtually no headroom for Bluetooth LE Audio ISO packet jitter.
2. **Hardcoded 100 ms Timeout Causing Main-Thread Frame Freezes**
   - FMOD's WASAPI mixer thread waits on buffer events with a hardcoded `100 ms` timeout (`WaitForMultipleObjects`). Any transient Bluetooth LE Audio hiccup triggers `Output::requestreset()`, which synchronously tears down WASAPI, re-enumerates every Windows audio endpoint, and reinitializes the audio device **directly on MCBE's Main Game Thread** inside `FMOD::System::update()`.
3. **Missing MMCSS Thread Registration & Unfiltered Capture Notifications**
   - GameCore `fmod.dll` does not register its mixer thread with Windows MMCSS (`AvSetMmThreadCharacteristicsW("Pro Audio")`), and reacts to unrelated microphone/capture endpoint notifications by scheduling full playback resets.

---

## Mod Implementation

| Parameter / Behavior | Vanilla (GameCore FMOD) | MCBE-LEAudio-Fix (Default) |
| --- | --- | --- |
| FMOD DSP Buffer Size | `512` x `4` | `1024` x `4` |
| WASAPI Shared Buffer Duration | `0 ms` (minimum period) | `80 ms` |
| `WAVEFORMATEXTENSIBLE` Channel Mask | `0` | Matched from endpoint mix format |
| Mixer Thread MMCSS | None | `Pro Audio` (`AVRT_PRIORITY_HIGH`) |
| WASAPI Event Wait Timeout | `100 ms` | `1000 ms` |
| Capture Endpoint Notifications | Triggers playback reset | Ignored |

---

## Version Compatibility

- Compatible with Windows x64 (GDK) versions of Minecraft: Bedrock Edition (`1.21.120+`).
- Legacy pre-GDK UWP versions (`< 1.21.120`) are not supported.

---

## Install

### LIP

```bash
lip install github.com/prototies/MCBE-LEAudio-Fix
```

### Manual (LeviLauncher)

1. Download `MCBE-LEAudio-Fix-client-windows-x64.zip` from [Releases](https://github.com/prototies/MCBE-LEAudio-Fix/releases).
2. Extract the `MCBE-LEAudio-Fix` folder into your instance's `mods/` directory.
3. Launch the game via LeviLauncher.

---

## Configuration

Edit `mods/MCBE-LEAudio-Fix/mcbe_leaudio_fix.ini`:

```ini
[AudioFix]
DspBufferLength=1024
DspNumBuffers=4
WasapiBufferMs=80
FixChannelMask=1
EnableMmcss=1
WaitTimeoutMs=1000
FilterCaptureNotifications=1
EnableLog=1
```

Diagnostic logs are written to `mods/MCBE-LEAudio-Fix/mcbe_leaudio_fix.log` when `EnableLog=1`.

---

## Build from Source

Requires MinGW-w64 `g++` (x86_64) in `PATH`:

```powershell
./scripts/build.ps1 -Package
```

# MCBE-LEAudio-Fix

[![English](https://img.shields.io/badge/English-informational?style=for-the-badge)](README.md)

> **注意：** 目前仅支持 **Windows x64 (GDK)** 客户端。

修复 Windows 11 下使用 **蓝牙 LE Audio (LC3)** 耳机游玩 Minecraft Bedrock Edition 时出现的音频卡顿、爆音及游戏画面同步掉帧卡顿问题。

---

## 问题根因

Windows 端（GDK）Minecraft Bedrock Edition 内置的是面向主机环境的 **GameCore 版 `fmod.dll`**，在桌面端蓝牙 LE Audio 音频栈下存在以下缺陷：

1. **WASAPI 零缓冲时长（`hnsBufferDuration = 0`）与 512 采样 DSP 块**
   - GameCore `fmod.dll` 以 `hnsBufferDuration = 0`（请求系统最小单周期缓冲）和 `512` 采样块初始化共享模式 WASAPI，对蓝牙 LE Audio ISO 传输抖动几乎没有缓冲余量。
2. **硬编码 100 ms 等待超时触发主线程同步重置（音画同步卡顿）**
   - FMOD WASAPI 混音线程调用 `WaitForMultipleObjects` 时硬编码了 `100 ms` 超时。一旦蓝牙链路出现短暂抖动，FMOD 会立即调用 `Output::requestreset()`，在下一帧游戏主线程执行 `FMOD::System::update()` 时**同步销毁 WASAPI、重新枚举所有系统音频端点并重新初始化**，直接卡死游戏渲染主线程。
3. **缺失 MMCSS 线程优先级与未过滤录音端点通知**
   - GameCore `fmod.dll` 未将混音线程注册到 Windows MMCSS（`Pro Audio`），且会在蓝牙麦克风/采集端点状态变化时误触发整个播放链路重置。

---

## 本 Mod 的实现

| 参数 / 行为 | 原版（GameCore FMOD） | MCBE-LEAudio-Fix（默认） |
| --- | --- | --- |
| FMOD DSP 缓冲区 | `512` x `4` | `1024` x `4` |
| WASAPI 共享模式缓冲时长 | `0 ms`（最小周期） | `80 ms` |
| `WAVEFORMATEXTENSIBLE` 声道掩码 | `0` | 自动匹配端点混音格式 |
| 混音线程 MMCSS 调度 | 无 | `Pro Audio`（高优先级） |
| WASAPI 事件等待超时 | `100 ms` | `1000 ms` |
| 采集/麦克风端点变更通知 | 触发音频重置 | 忽略 |

---

## 版本兼容性

- 兼容 Windows x64（GDK）版本的 Minecraft Bedrock Edition（`1.21.120+`）。
- 不支持早于 GDK 迁移的旧版 UWP 客户端（`< 1.21.120`）。

---

## 安装

### LIP 安装

```bash
lip install github.com/prototies/MCBE-LEAudio-Fix
```

### 手动安装（LeviLauncher）

1. 前往 [Releases](https://github.com/prototies/MCBE-LEAudio-Fix/releases) 下载 `MCBE-LEAudio-Fix-client-windows-x64.zip`。
2. 将压缩包内的 `MCBE-LEAudio-Fix` 文件夹解压到游戏实例的 `mods/` 目录中。
3. 使用 LeviLauncher 启动游戏即可生效。

---

## 配置说明

编辑 `mods/MCBE-LEAudio-Fix/mcbe_leaudio_fix.ini`：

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

开启 `EnableLog=1` 时，运行诊断日志会输出到 `mods/MCBE-LEAudio-Fix/mcbe_leaudio_fix.log`。

---

## 从源码构建

需在 `PATH` 中配置 MinGW-w64 `g++`（x86_64）：

```powershell
./scripts/build.ps1 -Package
```

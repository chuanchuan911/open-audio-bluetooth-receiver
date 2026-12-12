# Open Audio Bluetooth Receiver

**English** | [简体中文](./README.zh_CN.md)

[![Build & Release](https://github.com/chuanchuan911/open-audio-bluetooth-receiver/actions/workflows/build.yaml/badge.svg)](https://github.com/chuanchuan911/open-audio-bluetooth-receiver/actions/workflows/build.yaml)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](./LICENSE)
[![Platform](https://img.shields.io/badge/Platform-Windows%2010%202004%2B%20%7C%20Windows%2011-0078D6.svg)](#requirements)

Turn your Windows 10/11 PC into a lightweight, zero-bloat Bluetooth audio speaker (**A2DP Sink**) — stream music, podcasts, and calls from any phone or tablet directly to your PC's speakers or headphones.

> Independently maintained and rewritten from the ground up in pure Win32 + C++/WinRT, inspired by the original 2020 [ysc3839/AudioPlaybackConnector](https://github.com/ysc3839/AudioPlaybackConnector) (MIT License). XAML Islands and fragile out-of-process `DevicePicker` dependencies have been completely removed.

## Features

- **Ultra-Lightweight Single Executable**: ~470 KB portable `.exe`, ~8–15 MB steady-state RAM, 4 threads, `0.0%` idle CPU, zero WinUI / XAML / Electron / network dependencies.
- **Native Windows 11 Dark/Light Device Flyout**: Instant 0 ms left-click popup anchored to the system tray with full keyboard navigation, wheel scrolling, Per-Monitor V2 DPI scaling, and live Bluetooth radio status.
- **Phone-Initiated Incoming Mode (Standby)**: Keeps paired Bluetooth audio devices ready in the background so you can tap your PC from your phone's Bluetooth menu to stream immediately.
- **Middle-Click Quick Toggle & Audio Reset**: Middle-click the tray icon to connect/disconnect your last device; one-click **Reset Audio Connection** cures Windows 11's occasional "connected with no sound" hiccup.
- **Reliable Auto-Reconnect & Auto-Start**: Reconnects automatically on startup, unexpected drop, Bluetooth radio return, or sleep/wake. Uses per-user `HKCU\...\Run` (no admin rights required) while honoring Windows Task Manager startup disable overrides.
- **Built-In Multilingual UI (9 Languages + Instant Live Switching)**: Auto-detects Windows display language and lets you switch languages on the fly in **Settings** without restarting.
- **Hardened & Self-Healing**: Thread-safe connection state machine, Control Flow Guard (`/guard:cf`), Explorer taskbar restart recovery, UI hang watchdog + crash minidump auto-restart, and atomic JSON configuration.

## Supported Languages

All 9 languages are compiled directly into the single executable (zero external language files):

| Code | Language | Code | Language |
|---|---|---|---|
| `en` | English | `de_DE` | Deutsch |
| `zh_CN` | 简体中文 | `fr_FR` | Français |
| `zh_TW` | 繁體中文 | `es_ES` | Español |
| `ja_JP` | 日本語 | `ru_RU` | Русский |
| `ko_KR` | 한국어 | `auto` | Auto (System) |

Want to contribute another language? Copy [`translate/source/messages.pot`](./translate/source/messages.pot), translate all entries into `<locale>.po`, register the Windows `LANGID` in [`translate/gen_rc.py`](./translate/gen_rc.py) and [`I18n.hpp`](./I18n.hpp), and open a PR!

## Requirements

- **Windows 10 version 2004 (Build 19041)** or later, or **Windows 11** (`x64`, `ARM64`, or `x86`)
- A Bluetooth adapter supporting A2DP Sink

## Usage

1. Download the binary for your architecture from [Releases](https://github.com/chuanchuan911/open-audio-bluetooth-receiver/releases):
   - `OpenAudioBluetoothReceiver64.exe` (64-bit x64 — most PCs)
   - `OpenAudioBluetoothReceiverARM64.exe` (Windows on ARM)
   - `OpenAudioBluetoothReceiver32.exe` (32-bit x86)
2. Pair your phone/tablet in **Windows Settings → Bluetooth & devices**.
3. Run the executable — it sits quietly in the system tray:
   - **Left-click**: Open native device popup to connect/disconnect.
   - **Middle-click**: Quick connect/disconnect last device.
   - **Right-click**: Context menu for **Reconnect Last Device**, **Reset Audio Connection**, **Bluetooth Settings**, and **Settings...** (language, autostart, standby, auto-reconnect).

### Configuration & Diagnostics

User preferences and rotated diagnostic logs are stored in `%LOCALAPPDATA%\OpenAudioBluetoothReceiver`:
- `config.json` — Preferences, selected language, and last connected devices.
- `events.log` / `watchdog.log` / `*.dmp` — Rotated local logs and crash/hang minidumps (never sent over the network).

## Building from Source

### Prerequisites
- **Visual Studio 2022** with *Desktop development with C++* (`v143` toolset) and Windows 10/11 SDK
- **Python 3.10+** (automatically installs `translate-toolkit` to compile `.po` → `.ymo`)

### Build Commands (PowerShell)

```powershell
# Default: Release | x64 (outputs to .\dist\OpenAudioBluetoothReceiver64.exe)
.\build.ps1

# Build x86 (Win32) or ARM64
.\build.ps1 -Platform Win32 -NoPublish
.\build.ps1 -Platform ARM64 -NoPublish

# Optional Authenticode signing with a certificate in Cert:\CurrentUser\My
.\build.ps1 -Thumbprint <YOUR_CERT_SHA1>
```

## Acknowledgments & License

Licensed under the **MIT License** — see [LICENSE](./LICENSE).
Based on original work by Richard Yu ([`ysc3839/AudioPlaybackConnector`](https://github.com/ysc3839/AudioPlaybackConnector)).

# Open Audio Bluetooth Receiver

[English](./README.md) | **简体中文**

[![Build & Release](https://github.com/chuanchuan911/open-audio-bluetooth-receiver/actions/workflows/build.yaml/badge.svg)](https://github.com/chuanchuan911/open-audio-bluetooth-receiver/actions/workflows/build.yaml)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](./LICENSE)
[![Platform](https://img.shields.io/badge/Platform-Windows%2010%202004%2B%20%7C%20Windows%2011-0078D6.svg)](#系统要求)

适用于 Windows 10 2004+ 与 Windows 11 的极致轻量级开源蓝牙音频接收器（**A2DP Sink**），把你的电脑变成手机、平板的零冗余蓝牙音箱。

> 本项目基于 2020 年原版 [ysc3839/AudioPlaybackConnector](https://github.com/ysc3839/AudioPlaybackConnector)（MIT 协议）进行全面二次开发与架构重构：彻底移除 XAML Islands 与脆弱的系统跨进程 `DevicePicker`，重写为纯原生 Win32 + C++/WinRT 架构，并新增多语言实时切换、手机主动连入待命、自动重连与崩溃看门狗自愈。

## 核心特性

- **单文件极致轻量**：约 470 KB 绿色单文件，稳态内存仅约 **8–15 MB**、4 条线程、空闲 CPU **`0.0%`**，零 WinUI / XAML / Electron / 网络依赖。
- **Win11 原生深浅色设备浮层**：左键托盘 0 ms 即时弹出，完整支持键盘导航、滚轮滚动、多屏高分屏缩放（Per-Monitor V2 DPI）与实时蓝牙在线状态。
- **手机主动连入（待命模式）**：后台低功耗保持已配对设备监听，直接在手机蓝牙列表点击电脑即可发起播放。
- **中键快切与一键音频重置**：中键点击托盘图标快速连/断上次设备；右键与设置窗提供「重置音频连接」，快速解决 Win11 偶发“已连接但没声音”。
- **稳健重连与开机自启**：支持开机重连、意外断线重连、蓝牙回范围自动重连与休眠唤醒重连；采用当前用户级 `HKCU\...\Run`（免管理员权限），且尊重任务管理器的启动项禁用设置。
- **内置 9 国语言 + 实时免重启切换**：默认自动跟随 Windows 系统语言，也可在「设置」窗口随时下拉切换语言并立即生效。
- **高可用与安全加固**：线程安全连接状态机、控制流防护（`/guard:cf`）、Explorer 重启托盘自动恢复、UI 卡死看门狗与崩溃转储自动重启、原子 JSON 配置写盘。

## 内置支持语言（9 国）

所有语言资源直接编译进单个 `.exe` 中（无需外挂语言包）：

| 代码 | 语言 | 代码 | 语言 |
|---|---|---|---|
| `en` | English | `de_DE` | Deutsch（德语） |
| `zh_CN` | 简体中文 | `fr_FR` | Français（法语） |
| `zh_TW` | 繁體中文 | `es_ES` | Español（西班牙语） |
| `ja_JP` | 日本語（日语） | `ru_RU` | Русский（俄语） |
| `ko_KR` | 한국어（韩语） | `auto` | 自动（跟随系统） |

欢迎贡献更多语言翻译：复制 [`translate/source/messages.pot`](./translate/source/messages.pot) 翻译为 `<locale>.po`，并在 [`translate/gen_rc.py`](./translate/gen_rc.py) 与 [`I18n.hpp`](./I18n.hpp) 注册对应语言即可提交 PR。

## 系统要求

- **Windows 10 2004（Build 19041）** 及以上，或 **Windows 11**（支持 `x64` / `ARM64` / `x86`）
- 支持蓝牙 A2DP Sink 的蓝牙适配器

## 使用方法

1. 从 [Releases](https://github.com/chuanchuan911/open-audio-bluetooth-receiver/releases) 下载对应架构的绿色可执行文件：
   - `OpenAudioBluetoothReceiver64.exe`（64 位 x64，绝大多数电脑）
   - `OpenAudioBluetoothReceiverARM64.exe`（Windows ARM64）
   - `OpenAudioBluetoothReceiver32.exe`（32 位 x86）
2. 在 **Windows 设置 → 蓝牙和其他设备** 中配对手机或平板。
3. 运行程序后常驻系统托盘：
   - **左键**：弹出原生设备列表，点击连接或断开。
   - **中键**：一键连接 / 断开上次设备。
   - **右键**：打开菜单，支持重连上次设备、重置音频连接、打开系统蓝牙设置与本程序「设置…」（切换语言、自启、待命、自动重连）。

### 配置与本地日志

配置和轮转日志保存在 `%LOCALAPPDATA%\OpenAudioBluetoothReceiver`：
- `config.json` — 偏好设置、语言选择与上次连接设备列表（首次运行自动无损兼容迁移旧版配置）。
- `events.log` / `watchdog.log` / `*.dmp` — 本地轮转诊断日志与崩溃转储（绝不联网上传）。

## 从源码构建

### 环境要求
- **Visual Studio 2022**（勾选「使用 C++ 的桌面开发」`v143` 工具集）及 Windows 10/11 SDK
- **Python 3.10+**（自动安装 `translate-toolkit` 编译多语言 `.ymo`）

### 一键构建（PowerShell）

```powershell
# 默认：Release | x64（输出至 .\dist\OpenAudioBluetoothReceiver64.exe）
.\build.ps1

# 构建 x86 (Win32) 或 ARM64
.\build.ps1 -Platform Win32 -NoPublish
.\build.ps1 -Platform ARM64 -NoPublish

# 可选：使用本地证书进行代码签名
.\build.ps1 -Thumbprint <你的证书SHA1指纹>
```

## 致谢与协议

本项目采用 **MIT 协议**开源，详见 [LICENSE](./LICENSE)。
致谢原作者 Richard Yu（[`ysc3839/AudioPlaybackConnector`](https://github.com/ysc3839/AudioPlaybackConnector)）的开源贡献。

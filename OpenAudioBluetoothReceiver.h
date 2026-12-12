#pragma once

#include "resource.h"

using namespace winrt::Windows::Data::Json;
using namespace winrt::Windows::Devices::Bluetooth;
using namespace winrt::Windows::Devices::Enumeration;
using namespace winrt::Windows::Foundation;
using namespace winrt::Windows::Media::Audio;
namespace fs = std::filesystem;

constexpr wchar_t MAIN_WINDOW_CLASS[] = L"OpenAudioBluetoothReceiver";
constexpr wchar_t SINGLE_INSTANCE_MUTEX_NAME[] = L"Local\\OpenAudioBluetoothReceiver_SingleInstance_v1";

constexpr UINT WM_NOTIFYICON = WM_APP + 1;
constexpr UINT WM_CONNECTDEVICE = WM_APP + 2;
constexpr UINT WM_SHOWSETTINGS = WM_APP + 3;
constexpr UINT WM_SHOWPICKER = WM_APP + 4;
constexpr UINT WM_CONNECTIONS_CHANGED = WM_APP + 6;
constexpr UINT WM_DEVICE_EVENT = WM_APP + 7;
#ifdef _DEBUG
constexpr UINT WM_DEBUG_TEST_HANG = WM_APP + 99;
constexpr UINT WM_DEBUG_TEST_CRASH = WM_APP + 100;
#endif

constexpr UINT_PTR TIMER_RECONNECT = 1;
constexpr UINT_PTR TIMER_STANDBY_REARM = 3;
constexpr UINT_PTR TIMER_RESET_AUDIO = 4;
constexpr UINT_PTR TIMER_RECONCILE = 5;
constexpr UINT_PTR TIMER_RADIO_RETURN = 6;
constexpr UINT_PTR TIMER_TRAY_RETRY = 7;
constexpr UINT_PTR TIMER_TRAY_HEALTH = 8;
constexpr UINT_PTR TIMER_WATCHER_RESTART = 9;

constexpr UINT RECONNECT_INTERVAL_MS = 5000;
constexpr UINT DROP_RECONNECT_DELAY_MS = 3000;
constexpr UINT RADIO_RECONNECT_DELAY_MS = 2000;
constexpr ULONGLONG RADIO_RECONNECT_SUPPRESS_MS = 20000;
constexpr ULONGLONG RADIO_RETURN_COOLDOWN_MS = 30000;
constexpr UINT STANDBY_REARM_DELAY_MS = 2000;
constexpr UINT RESET_AUDIO_DELAY_MS = 600;
constexpr UINT RECONCILE_INTERVAL_MS = 10000;
constexpr UINT TRAY_RETRY_INTERVAL_MS = 2000;
constexpr UINT TRAY_HEALTH_INTERVAL_MS = 60000;
constexpr UINT WATCHER_RESTART_DELAY_MS = 5000;
constexpr UINT WATCHER_RESTART_MAX_DELAY_MS = 300000;
constexpr UINT SHUTDOWN_DRAIN_TIMEOUT_MS = 1500;
constexpr ULONGLONG CONNECT_ERROR_TTL_MS = 60000;
constexpr int MAX_RECONNECT_ATTEMPTS = 3;
constexpr int STARTUP_RECONNECT_ATTEMPTS = 2;

constexpr UINT IDM_DEVICES = 101;
constexpr UINT IDM_QUICK_TOGGLE = 102;
constexpr UINT IDM_DISCONNECT_ALL = 108;
constexpr UINT IDM_RESET_AUDIO = 103;
constexpr UINT IDM_BLUETOOTH_SETTINGS = 104;
constexpr UINT IDM_SETTINGS = 105;
constexpr UINT IDM_RESTART = 106;
constexpr UINT IDM_EXIT = 107;

inline HINSTANCE g_hInst = nullptr;
inline HWND g_hWnd = nullptr;
inline wil::unique_hicon g_hIconLight;
inline wil::unique_hicon g_hIconDark;
inline NOTIFYICONDATAW g_nid = {
	.cbSize = sizeof(g_nid),
	.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP,
	.uCallbackMessage = WM_NOTIFYICON,
	.uVersion = NOTIFYICON_VERSION_4
};
inline NOTIFYICONIDENTIFIER g_niid = {
	.cbSize = sizeof(g_niid)
};
inline UINT WM_TASKBAR_CREATED = 0;

inline bool g_reconnect = false;
inline bool g_autoStart = false;
inline bool g_incomingMode = true;
inline bool g_autoReconnectOnDrop = true;
inline std::wstring g_language = L"auto";
inline std::vector<std::wstring> g_savedLastDevices;
inline std::vector<std::wstring> g_pendingDevices;
inline std::vector<std::wstring> g_resetPendingDevices;
inline std::unordered_set<std::wstring> g_userDisconnectedIds;
inline std::unordered_map<uint64_t, ULONGLONG> g_lastRadioReturnTick;
inline std::vector<uint64_t> g_pendingRadioReturnAddrs;
inline int g_reconnectAttempts = 0;
inline int g_maxReconnectAttempts = MAX_RECONNECT_ATTEMPTS;
inline bool g_trayIconRegistered = false;

#include "Util.hpp"
#include "I18n.hpp"
#include "ThemeUtil.hpp"
#include "SettingsUtil.hpp"
#include "AutoStart.hpp"
#include "Direct2DSvg.hpp"
#include "ConnectionManager.hpp"
#include "Watchdog.hpp"
#include "DevicePopup.hpp"
#include "SettingsWindow.hpp"

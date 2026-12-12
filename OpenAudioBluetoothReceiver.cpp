#include "pch.h"
#include "OpenAudioBluetoothReceiver.h"

namespace
{
	enum class DeviceEventKind
	{
		DeviceAdded,
		DeviceRemoved,
		UnexpectedDrop,
		StandbyEnded,
		RadioDisconnected,
		RadioConnected,
		WatcherStopped,
		WatcherHealthy,
	};

	struct DeviceEvent
	{
		DeviceEventKind kind;
		std::wstring deviceId;
		uint64_t btAddress = 0;
	};

	struct ConnectErrorEntry
	{
		std::wstring message;
		ULONGLONG tick = 0;
	};

	// Process-lifetime shared state accessed by both the STA UI thread and WinRT MTA threadpool
	// callbacks. Intentionally heap-allocated and never destroyed at CRT atexit so late OS
	// callbacks during shutdown can never touch a destroyed std::mutex/std::unordered_map
	// (preventing 0xC0000374 heap corruption). All WinRT COM objects inside are explicitly
	// released during shutdown before winrt::uninit_apartment().
	struct SharedRuntimeState
	{
		ConnectionManager connections;

		std::mutex watcherMutex;
		DeviceWatcher deviceWatcher{ nullptr };
		winrt::event_token watcherAddedToken{};
		winrt::event_token watcherUpdatedToken{};
		winrt::event_token watcherRemovedToken{};
		winrt::event_token watcherStoppedToken{};
		std::unordered_map<std::wstring, DeviceInformation> knownDevices;

		std::mutex aepMutex;
		DeviceWatcher aepWatcher{ nullptr };
		winrt::event_token aepAddedToken{};
		winrt::event_token aepUpdatedToken{};
		winrt::event_token aepRemovedToken{};
		winrt::event_token aepEnumCompletedToken{};
		winrt::event_token aepStoppedToken{};
		std::unordered_map<std::wstring, uint64_t> aepIdToAddr;
		std::unordered_map<uint64_t, bool> btRadioConnected;

		std::mutex statusMutex;
		std::unordered_map<std::wstring, ConnectErrorEntry> lastConnectErrors;
		std::unordered_map<uint64_t, ULONGLONG> lastOpenAttemptByAddr;

		std::mutex eventsMutex;
		std::vector<DeviceEvent> deviceEvents;

		std::atomic<HWND> mainHwnd{ nullptr };
		std::atomic<int> activeAsyncOps{ 0 };
	};

	SharedRuntimeState& Runtime()
	{
		static SharedRuntimeState* instance = new SharedRuntimeState();
		return *instance;
	}

	struct AsyncOpGuard
	{
		AsyncOpGuard() noexcept
		{
			Runtime().activeAsyncOps.fetch_add(1, std::memory_order_acq_rel);
		}
		~AsyncOpGuard() noexcept
		{
			Runtime().activeAsyncOps.fetch_sub(1, std::memory_order_acq_rel);
		}
		AsyncOpGuard(const AsyncOpGuard&) = delete;
		AsyncOpGuard& operator=(const AsyncOpGuard&) = delete;
	};

	wil::unique_mutex g_singleInstanceMutex;
	bool g_shutdownCleanedUp = false;
	bool g_restartRequested = false;
	int g_watcherRestartStreak = 0;

	void ScheduleWatcherRestart() noexcept
	{
		if (!g_hWnd || g_shutdownCleanedUp)
			return;
		// Exponential backoff (5s, 15s, 45s, 135s, capped at 300s) so machines without
		// Bluetooth hardware or with Bluetooth service disabled do not churn every 5s.
		UINT delay = WATCHER_RESTART_DELAY_MS;
		for (int i = 0; i < g_watcherRestartStreak && delay < WATCHER_RESTART_MAX_DELAY_MS; ++i)
		{
			delay = (delay > WATCHER_RESTART_MAX_DELAY_MS / 3) ? WATCHER_RESTART_MAX_DELAY_MS : delay * 3;
		}
		if (g_watcherRestartStreak < 10)
			++g_watcherRestartStreak;
		SetTimer(g_hWnd, TIMER_WATCHER_RESTART, delay, nullptr);
	}

	struct StartupOptions
	{
		bool openSettings = false;
		bool restarting = false;
		int restartCount = 0;
#ifdef _DEBUG
		bool testHang = false;
		bool testCrash = false;
#endif
	};

	void PostMainMessage(UINT msg, WPARAM wParam = 0, LPARAM lParam = 0) noexcept
	{
		if (HWND h = Runtime().mainHwnd.load(std::memory_order_acquire))
			PostMessageW(h, msg, wParam, lParam);
	}

	void LogDeviceEvent(const wchar_t* tag, std::wstring_view detail = {}) noexcept
	{
		wchar_t buf[512]{};
		if (detail.empty())
			swprintf_s(buf, L"%s", tag);
		else
			swprintf_s(buf, L"%s: %.*s", tag, static_cast<int>(std::min<size_t>(detail.size(), 256)), detail.data());
		Diag::LogEvent(buf);
	}

	void LogBtAddrEvent(const wchar_t* tag, uint64_t addr) noexcept
	{
		wchar_t buf[160]{};
		swprintf_s(
			buf,
			L"%s (%02X:%02X:%02X:%02X:%02X:%02X)",
			tag,
			static_cast<unsigned>((addr >> 40) & 0xFF),
			static_cast<unsigned>((addr >> 32) & 0xFF),
			static_cast<unsigned>((addr >> 24) & 0xFF),
			static_cast<unsigned>((addr >> 16) & 0xFF),
			static_cast<unsigned>((addr >> 8) & 0xFF),
			static_cast<unsigned>(addr & 0xFF));
		Diag::LogEvent(buf);
	}

	void EnqueueDeviceEvent(DeviceEventKind kind, std::wstring deviceId, uint64_t btAddress = 0)
	{
		auto& rt = Runtime();
		{
			std::lock_guard lock(rt.eventsMutex);
			if (rt.deviceEvents.size() < 256)
				rt.deviceEvents.push_back({ kind, std::move(deviceId), btAddress });
		}
		PostMainMessage(WM_DEVICE_EVENT);
	}

	std::vector<DeviceEvent> DrainDeviceEvents()
	{
		auto& rt = Runtime();
		std::vector<DeviceEvent> out;
		std::lock_guard lock(rt.eventsMutex);
		out.swap(rt.deviceEvents);
		return out;
	}

	void TeardownDeviceWatcher() noexcept
	{
		auto& rt = Runtime();
		DeviceWatcher watcher{ nullptr };
		winrt::event_token added{};
		winrt::event_token updated{};
		winrt::event_token removed{};
		winrt::event_token stopped{};
		{
			std::lock_guard lock(rt.watcherMutex);
			watcher = std::move(rt.deviceWatcher);
			rt.deviceWatcher = nullptr;
			added = rt.watcherAddedToken;
			updated = rt.watcherUpdatedToken;
			removed = rt.watcherRemovedToken;
			stopped = rt.watcherStoppedToken;
			rt.watcherAddedToken = {};
			rt.watcherUpdatedToken = {};
			rt.watcherRemovedToken = {};
			rt.watcherStoppedToken = {};
			rt.knownDevices.clear();
		}

		if (watcher)
		{
			try
			{
				if (stopped.value != 0) watcher.Stopped(stopped);
				if (added.value != 0) watcher.Added(added);
				if (updated.value != 0) watcher.Updated(updated);
				if (removed.value != 0) watcher.Removed(removed);
				const auto st = watcher.Status();
				if (st == DeviceWatcherStatus::Started || st == DeviceWatcherStatus::EnumerationCompleted)
					watcher.Stop();
			}
			catch (...)
			{
			}
		}
	}

	void TeardownBluetoothAepWatcher() noexcept
	{
		auto& rt = Runtime();
		DeviceWatcher watcher{ nullptr };
		winrt::event_token added{};
		winrt::event_token updated{};
		winrt::event_token removed{};
		winrt::event_token enumCompleted{};
		winrt::event_token stopped{};
		{
			std::lock_guard lock(rt.aepMutex);
			watcher = std::move(rt.aepWatcher);
			rt.aepWatcher = nullptr;
			added = rt.aepAddedToken;
			updated = rt.aepUpdatedToken;
			removed = rt.aepRemovedToken;
			enumCompleted = rt.aepEnumCompletedToken;
			stopped = rt.aepStoppedToken;
			rt.aepAddedToken = {};
			rt.aepUpdatedToken = {};
			rt.aepRemovedToken = {};
			rt.aepEnumCompletedToken = {};
			rt.aepStoppedToken = {};
			rt.aepIdToAddr.clear();
			rt.btRadioConnected.clear();
		}

		if (watcher)
		{
			try
			{
				if (stopped.value != 0) watcher.Stopped(stopped);
				if (added.value != 0) watcher.Added(added);
				if (updated.value != 0) watcher.Updated(updated);
				if (removed.value != 0) watcher.Removed(removed);
				if (enumCompleted.value != 0) watcher.EnumerationCompleted(enumCompleted);
				const auto st = watcher.Status();
				if (st == DeviceWatcherStatus::Started || st == DeviceWatcherStatus::EnumerationCompleted)
					watcher.Stop();
			}
			catch (...)
			{
			}
		}
	}

	uint64_t ParseBluetoothAddress(std::wstring_view text) noexcept
	{
		uint64_t addr = 0;
		int digits = 0;
		for (wchar_t ch : text)
		{
			if (ch == L':' || ch == L'-' || ch == L' ')
				continue;
			uint64_t v = 0;
			if (ch >= L'0' && ch <= L'9') v = static_cast<uint64_t>(ch - L'0');
			else if (ch >= L'a' && ch <= L'f') v = static_cast<uint64_t>(ch - L'a' + 10);
			else if (ch >= L'A' && ch <= L'F') v = static_cast<uint64_t>(ch - L'A' + 10);
			else return 0;
			addr = (addr << 4) | v;
			if (++digits > 12)
				return 0;
		}
		return (digits == 12) ? addr : 0;
	}

	uint64_t ExtractBluetoothAddressFromId(std::wstring_view deviceId) noexcept
	{
		// BTHENUM A2DP IDs encode the 12-hex-digit MAC right before "_C00000000" (or after last '&').
		const auto marker = deviceId.find(L"_C00000000");
		if (marker != std::wstring_view::npos && marker >= 12)
		{
			if (const uint64_t parsed = ParseBluetoothAddress(deviceId.substr(marker - 12, 12)))
				return parsed;
		}
		return 0;
	}

	uint64_t ExtractBluetoothAddress(const DeviceInformation& device) noexcept
	{
		if (!device)
			return 0;
		try
		{
			if (auto val = device.Properties().TryLookup(L"System.DeviceInterface.Bluetooth.DeviceAddress"))
			{
				if (auto pv = val.try_as<IPropertyValue>())
				{
					if (pv.Type() == PropertyType::String)
					{
						if (const uint64_t parsed = ParseBluetoothAddress(std::wstring_view(pv.GetString())))
							return parsed;
					}
				}
			}
		}
		catch (...)
		{
		}
		return ExtractBluetoothAddressFromId(std::wstring_view(device.Id()));
	}

	bool IsBluetoothRadioKnownConnected(uint64_t btAddr)
	{
		if (btAddr == 0)
			return false;
		auto& rt = Runtime();
		std::lock_guard lock(rt.aepMutex);
		const auto it = rt.btRadioConnected.find(btAddr);
		return it != rt.btRadioConnected.end() && it->second;
	}

	bool IsBluetoothRadioKnownDisconnected(uint64_t btAddr)
	{
		if (btAddr == 0)
			return false;
		auto& rt = Runtime();
		std::lock_guard lock(rt.aepMutex);
		const auto it = rt.btRadioConnected.find(btAddr);
		return (it != rt.btRadioConnected.end()) && !it->second;
	}

	std::vector<DeviceInformation> SnapshotKnownDevices()
	{
		auto& rt = Runtime();
		std::vector<DeviceInformation> devices;
		std::lock_guard lock(rt.watcherMutex);
		devices.reserve(rt.knownDevices.size());
		for (const auto& [id, dev] : rt.knownDevices)
		{
			if (dev)
				devices.push_back(dev);
		}
		return devices;
	}

	DeviceInformation FindKnownDevice(const std::wstring& deviceId)
	{
		auto& rt = Runtime();
		std::lock_guard lock(rt.watcherMutex);
		const auto it = rt.knownDevices.find(deviceId);
		if (it != rt.knownDevices.end())
			return it->second;
		return nullptr;
	}

	void RememberKnownDeviceIfMissing(const std::wstring& deviceId, const DeviceInformation& device)
	{
		if (!device || deviceId.empty())
			return;
		auto& rt = Runtime();
		std::lock_guard lock(rt.watcherMutex);
		if (rt.knownDevices.find(deviceId) == rt.knownDevices.end())
			rt.knownDevices.emplace(deviceId, device);
	}

	void SetConnectError(const std::wstring& deviceId, std::wstring errorMsg)
	{
		auto& rt = Runtime();
		std::lock_guard lock(rt.statusMutex);
		if (errorMsg.empty())
			rt.lastConnectErrors.erase(deviceId);
		else
			rt.lastConnectErrors.insert_or_assign(deviceId, ConnectErrorEntry{ std::move(errorMsg), GetTickCount64() });
	}

	std::wstring GetConnectError(const std::wstring& deviceId)
	{
		auto& rt = Runtime();
		std::lock_guard lock(rt.statusMutex);
		const auto it = rt.lastConnectErrors.find(deviceId);
		if (it == rt.lastConnectErrors.end())
			return {};
		if ((GetTickCount64() - it->second.tick) >= CONNECT_ERROR_TTL_MS)
		{
			rt.lastConnectErrors.erase(it);
			return {};
		}
		return it->second.message;
	}

	void ClearAllConnectErrors()
	{
		auto& rt = Runtime();
		std::lock_guard lock(rt.statusMutex);
		rt.lastConnectErrors.clear();
	}

	void RecordOpenAttemptTick(uint64_t btAddr) noexcept
	{
		if (btAddr == 0)
			return;
		auto& rt = Runtime();
		std::lock_guard lock(rt.statusMutex);
		rt.lastOpenAttemptByAddr[btAddr] = GetTickCount64();
	}

	ULONGLONG GetLastOpenAttemptTick(uint64_t btAddr) noexcept
	{
		if (btAddr == 0)
			return 0;
		auto& rt = Runtime();
		std::lock_guard lock(rt.statusMutex);
		const auto it = rt.lastOpenAttemptByAddr.find(btAddr);
		return (it != rt.lastOpenAttemptByAddr.end()) ? it->second : 0;
	}

	// Pumps STA COM messages briefly during shutdown so in-flight StartAsync/OpenAsync
	// coroutines can resume on the STA, finish ConnectionSlot::EndOp() -> Close(), and exit
	// cleanly BEFORE winrt::uninit_apartment().
	bool DrainInFlightAsyncOps(DWORD timeoutMs) noexcept
	{
		const ULONGLONG deadline = GetTickCount64() + timeoutMs;
		while (Runtime().activeAsyncOps.load(std::memory_order_acquire) > 0)
		{
			MSG msg{};
			while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
			{
				if (msg.message != WM_QUIT)
					DispatchMessageW(&msg);
			}

			if (Runtime().activeAsyncOps.load(std::memory_order_acquire) <= 0)
				return true;

			const ULONGLONG now = GetTickCount64();
			if (now >= deadline)
				return false;

			const DWORD waitSlice = static_cast<DWORD>(std::min<ULONGLONG>(15, deadline - now));
			MsgWaitForMultipleObjects(0, nullptr, FALSE, waitSlice, QS_ALLINPUT);
		}
		return true;
	}

	StartupOptions ParseCommandLine() noexcept
	{
		StartupOptions opts{};
		int argc = 0;
		LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
		if (!argv)
			return opts;

		for (int i = 1; i < argc; ++i)
		{
			const std::wstring_view arg(argv[i]);
			if (arg == L"--settings")
			{
				opts.openSettings = true;
			}
			else if (arg == L"--restarting")
			{
				opts.restarting = true;
			}
			else if (arg.starts_with(L"--restart-count="))
			{
				const auto numPart = arg.substr(wcslen(L"--restart-count="));
				const long parsed = wcstol(numPart.data(), nullptr, 10);
				if (parsed > 0)
					opts.restartCount = static_cast<int>(std::min<long>(parsed, 10));
			}
#ifdef _DEBUG
			else if (arg == L"--test-hang")
			{
				opts.testHang = true;
			}
			else if (arg == L"--test-crash")
			{
				opts.testCrash = true;
			}
#endif
		}

		LocalFree(argv);
		return opts;
	}

	bool AcquireSingleInstance(const StartupOptions& opts) noexcept
	{
		const int maxAttempts = opts.restarting ? 50 : 1; // up to 5s when handing off a restart
		for (int attempt = 0; attempt < maxAttempts; ++attempt)
		{
			wil::unique_mutex mtx(CreateMutexW(nullptr, FALSE, SINGLE_INSTANCE_MUTEX_NAME));
			if (!mtx)
				return true;

			if (GetLastError() != ERROR_ALREADY_EXISTS)
			{
				g_singleInstanceMutex = std::move(mtx);
				return true;
			}

			if (attempt + 1 < maxAttempts)
				Sleep(100);
		}

		if (HWND existing = FindWindowW(MAIN_WINDOW_CLASS, nullptr))
		{
			DWORD existingPid = 0;
			GetWindowThreadProcessId(existing, &existingPid);
			if (existingPid != 0)
				AllowSetForegroundWindow(existingPid);
			PostMessageW(existing, opts.openSettings ? WM_SHOWSETTINGS : WM_SHOWPICKER, 0, 0);
		}
		return false;
	}

	std::vector<std::wstring> GetDeviceIdsToPersist(const std::vector<std::wstring>& activeIds)
	{
		if (!activeIds.empty())
			return activeIds;

		return g_savedLastDevices;
	}

	void PersistCurrentPreferences()
	{
		const auto activeIds = Runtime().connections.SnapshotConnectedIds();
		if (!activeIds.empty())
			g_savedLastDevices = activeIds;

		SaveSettingsTo(GetDeviceIdsToPersist(activeIds));
	}

	void FormatHResultMessage(winrt::hresult_error const& ex, std::wstring& out)
	{
		out.resize(96);
		for (int attempt = 0; ; ++attempt)
		{
			const int result = swprintf(
				out.data(),
				out.size(),
				L"%s (0x%08X)",
				ex.message().c_str(),
				static_cast<uint32_t>(ex.code()));
			if (result >= 0)
			{
				out.resize(static_cast<size_t>(result));
				return;
			}

			if (attempt >= 3)
			{
				out = _(L"Unknown error");
				return;
			}

			out.resize(out.size() * 2);
		}
	}

	winrt::fire_and_forget VerifyAndPromoteIncomingAsync(std::wstring deviceId, uint64_t gen, uint64_t btAddr);
	winrt::fire_and_forget VerifyActiveConnectionAsync(std::wstring deviceId, uint64_t gen, uint64_t btAddr);

	winrt::event_token AttachStateChangedHandler(
		const AudioPlaybackConnection& connection,
		const std::wstring& deviceId,
		uint64_t gen,
		uint64_t btAddr)
	{
		return connection.StateChanged([deviceId, gen, btAddr](const AudioPlaybackConnection& sender, const winrt::Windows::Foundation::IInspectable&) {
			try
			{
				auto& rt = Runtime();
				if (rt.connections.IsShuttingDown())
					return;

				const auto state = sender.State();
				if (state == AudioPlaybackConnectionState::Opened)
				{
					// Wake any in-flight ConnectDeviceHoldingAttemptAsync waiting for State -> Opened.
					std::shared_ptr<ConnectionSlot> slot;
					uint64_t storedAddr = 0;
					ConnectionPhase phase = ConnectionPhase::Standby;
					if (rt.connections.LookupConnection(deviceId, gen, slot, storedAddr, phase))
					{
						if (slot)
							slot->SignalOpened();

						// Do not blindly trust StateChanged(Opened): Windows 11 BthAvctpSvc can fire
						// spurious Opened notifications on Standby listeners for disconnected devices.
						// Verify physical Bluetooth radio connectivity before marking Connected.
						if (phase == ConnectionPhase::Standby)
							VerifyAndPromoteIncomingAsync(deviceId, gen, btAddr);
					}
					return;
				}

				if (state == AudioPlaybackConnectionState::Closed)
				{
					const auto res = rt.connections.RemoveAndClose(deviceId, gen);
					if (res.removed)
					{
						if (res.previousPhase == ConnectionPhase::Connected)
						{
							LogBtAddrEvent(L"dropped_state_closed", btAddr);
							EnqueueDeviceEvent(DeviceEventKind::UnexpectedDrop, deviceId, btAddr);
						}
						else if (res.previousPhase == ConnectionPhase::Standby)
						{
							EnqueueDeviceEvent(DeviceEventKind::StandbyEnded, deviceId, btAddr);
						}

						PostMainMessage(WM_CONNECTIONS_CHANGED, 0, 0);
					}
				}
			}
			catch (...)
			{
				LOG_CAUGHT_EXCEPTION();
			}
		});
	}

	winrt::fire_and_forget VerifyAndPromoteIncomingAsync(std::wstring deviceId, uint64_t gen, uint64_t btAddr)
	{
		AsyncOpGuard opGuard;
		try
		{
			auto& rt = Runtime();
			std::shared_ptr<ConnectionSlot> slot;
			uint64_t storedAddr = 0;
			ConnectionPhase phase = ConnectionPhase::Standby;
			if (!rt.connections.LookupConnection(deviceId, gen, slot, storedAddr, phase))
				co_return;
			if (phase != ConnectionPhase::Standby || !slot)
				co_return;

			auto conn = slot->GetConnection();
			if (!conn || conn.State() != AudioPlaybackConnectionState::Opened)
				co_return;

			const uint64_t effectiveAddr = btAddr ? btAddr : storedAddr;
			if (effectiveAddr != 0 && !IsBluetoothRadioKnownConnected(effectiveAddr))
			{
				// Fast cache says disconnected or unknown: confirm directly with Windows Bluetooth stack.
				bool radioConnected = false;
				try
				{
					auto btDev = co_await BluetoothDevice::FromBluetoothAddressAsync(effectiveAddr);
					if (btDev)
					{
						radioConnected = (btDev.ConnectionStatus() == BluetoothConnectionStatus::Connected);
						btDev.Close();
					}
				}
				catch (...)
				{
					LOG_CAUGHT_EXCEPTION();
				}

				if (!radioConnected || rt.connections.IsShuttingDown())
					co_return;

				{
					std::lock_guard lock(rt.aepMutex);
					rt.btRadioConnected[effectiveAddr] = true;
				}
			}

			// Re-verify live audio connection state after awaiting radio verification.
			if (!rt.connections.LookupConnection(deviceId, gen, slot, storedAddr, phase) || phase != ConnectionPhase::Standby)
				co_return;
			conn = slot ? slot->GetConnection() : AudioPlaybackConnection{ nullptr };
			if (!conn || conn.State() != AudioPlaybackConnectionState::Opened)
				co_return;

			DeviceInformation dev{ nullptr };
			if (rt.connections.MarkConnected(deviceId, gen, &dev, /*standbyOnly=*/true))
			{
				SetConnectError(deviceId, {});
				LogDeviceEvent(L"connected_incoming", dev ? std::wstring_view(dev.Name()) : std::wstring_view(deviceId));
				PostMainMessage(WM_CONNECTIONS_CHANGED, 1, 0);
			}
		}
		catch (...)
		{
			LOG_CAUGHT_EXCEPTION();
		}
	}

	// Confirms live BluetoothDevice::ConnectionStatus before dropping a connection that still
	// reports AudioPlaybackConnectionState::Opened. Prevents transient AEP watcher glitches from
	// falsely disconnecting an active audio stream while still catching stale BthAvctpSvc ghosts.
	winrt::fire_and_forget VerifyActiveConnectionAsync(std::wstring deviceId, uint64_t gen, uint64_t btAddr)
	{
		AsyncOpGuard opGuard;
		try
		{
			auto& rt = Runtime();
			if (btAddr == 0 || !rt.connections.TryBeginVerify(deviceId))
				co_return;

			auto endVerify = wil::scope_exit([deviceId]() noexcept {
				Runtime().connections.EndVerify(deviceId);
			});

			bool confirmedConnected = false;
			bool confirmedDisconnected = false;
			try
			{
				auto btDev = co_await BluetoothDevice::FromBluetoothAddressAsync(btAddr);
				if (btDev)
				{
					const auto st = btDev.ConnectionStatus();
					confirmedConnected = (st == BluetoothConnectionStatus::Connected);
					confirmedDisconnected = (st == BluetoothConnectionStatus::Disconnected);
					btDev.Close();
				}
			}
			catch (...)
			{
				LOG_CAUGHT_EXCEPTION();
			}

			if (rt.connections.IsShuttingDown())
				co_return;

			if (confirmedConnected)
			{
				{
					std::lock_guard lock(rt.aepMutex);
					rt.btRadioConnected[btAddr] = true;
				}
				LogBtAddrEvent(L"reconcile_healed_radio_connected", btAddr);
				co_return;
			}

			if (!confirmedDisconnected)
				co_return;

			std::shared_ptr<ConnectionSlot> slot;
			uint64_t storedAddr = 0;
			ConnectionPhase phase = ConnectionPhase::Standby;
			if (!rt.connections.LookupConnection(deviceId, gen, slot, storedAddr, phase) || phase != ConnectionPhase::Connected)
				co_return;

			const auto res = rt.connections.RemoveAndClose(deviceId, gen);
			if (res.removed)
			{
				LogBtAddrEvent(L"dropped_reconcile_radio_disconnected", btAddr);
				EnqueueDeviceEvent(DeviceEventKind::UnexpectedDrop, deviceId, btAddr);
				PostMainMessage(WM_CONNECTIONS_CHANGED, 0, 0);
			}
		}
		catch (...)
		{
			LOG_CAUGHT_EXCEPTION();
		}
	}
}

LRESULT CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM);
void SetupBluetoothAepWatcher();
void SetupDeviceWatcher();
void EnsureWatchersRunning();
void ReconcileConnections();
void SetupSvgIcon(UINT dpi) noexcept;
void UpdateNotifyIcon() noexcept;
void UpdateTrayTooltip();
void ShowDevicePopup();
void ShowContextMenu(HWND hWnd, POINT pt);
void ShowSettingsWindow();
void DisconnectAllUserInitiated(const wchar_t* logTag);
void QuickToggleLastDevice();
void ResetAudioConnections();
void ScheduleStandbyRearm();
void ArmAllStandbyDevices();
void SetIncomingMode(bool enabled);
void RequestExit(HWND hWnd);
void RequestRestart(HWND hWnd);
void PerformShutdownCleanup(HWND hWnd);
void QueueReconnectDevices(const std::vector<std::wstring>& ids, UINT initialDelayMs, int maxAttempts = MAX_RECONNECT_ATTEMPTS);
void TryReconnect();
void OnConnectionsChanged(bool newlyConnected);
void ProcessDeviceEvents();
winrt::fire_and_forget ArmStandbyAsync(DeviceInformation device);
winrt::fire_and_forget ConnectDevice(DeviceInformation device, bool showErrorInPicker);
winrt::fire_and_forget ConnectDeviceById(std::wstring deviceId, bool showErrorInPicker);
winrt::Windows::Foundation::IAsyncAction ConnectDeviceHoldingAttemptAsync(DeviceInformation device, std::wstring deviceId, bool showErrorInPicker);

int APIENTRY wWinMain(_In_ HINSTANCE hInstance,
	_In_opt_ HINSTANCE hPrevInstance,
	_In_ LPWSTR    lpCmdLine,
	_In_ int       nCmdShow)
{
	UNREFERENCED_PARAMETER(hPrevInstance);
	UNREFERENCED_PARAMETER(lpCmdLine);
	UNREFERENCED_PARAMETER(nCmdShow);

	try
	{
	g_hInst = hInstance;

	// Load translations first so even early error dialogs are localized.
	LoadTranslateData();

	const StartupOptions opts = ParseCommandLine();
	if (!AcquireSingleInstance(opts))
		return EXIT_SUCCESS;

	// Eagerly construct process-lifetime shared runtime state on the main thread.
	static_cast<void>(Runtime());

	// Single-Threaded Apartment (STA) is required for Win32 UI + Shell APIs (ShellExecuteW,
	// SHGetKnownFolderPath, TaskDialogIndirect) and works cleanly with WinRT Bluetooth async.
	winrt::init_apartment(winrt::apartment_type::single_threaded);
	auto uninitApartment = wil::scope_exit([]() noexcept {
		TeardownDeviceWatcher();
		TeardownBluetoothAepWatcher();
		DevicePopup::CloseIfOpen();
		g_hIconLight.reset();
		g_hIconDark.reset();
		winrt::uninit_apartment();
	});

	INITCOMMONCONTROLSEX icc{ sizeof(icc), ICC_STANDARD_CLASSES };
	InitCommonControlsEx(&icc);
	InitDarkModeSupport();

	bool supported = false;
	try
	{
		using namespace winrt::Windows::Foundation::Metadata;
		supported = ApiInformation::IsTypePresent(winrt::name_of<AudioPlaybackConnection>());
	}
	catch (winrt::hresult_error const&)
	{
		supported = false;
		LOG_CAUGHT_EXCEPTION();
	}
	if (!supported)
	{
		TaskDialog(nullptr, hInstance, _(L"Unsupported Operating System"), nullptr, _(L"Open Audio Bluetooth Receiver is not supported on this operating system version."), TDCBF_OK_BUTTON, TD_ERROR_ICON, nullptr);
		return EXIT_FAILURE;
	}

	try
	{
		Diag::InitDiagnostics(GetConfigDirectory(), GetModuleFsPath(g_hInst), opts.restartCount);
		Diag::InstallCrashHandler();
	}
	CATCH_LOG();

	WNDCLASSEXW wcex{};
	wcex.cbSize = sizeof(wcex);
	wcex.lpfnWndProc = WndProc;
	wcex.hInstance = hInstance;
	wcex.hIcon = LoadIconW(hInstance, MAKEINTRESOURCEW(IDI_OPENAUDIOBLUETOOTHRECEIVER));
	wcex.hIconSm = wcex.hIcon;
	wcex.hCursor = LoadCursorW(nullptr, IDC_ARROW);
	wcex.lpszClassName = MAIN_WINDOW_CLASS;
	RegisterClassExW(&wcex);

	// Hidden tool window: owns the tray icon and popup menu.
	g_hWnd = CreateWindowExW(
		WS_EX_TOOLWINDOW,
		MAIN_WINDOW_CLASS,
		nullptr,
		WS_POPUP,
		0, 0, 0, 0,
		nullptr, nullptr, hInstance, nullptr);
	FAIL_FAST_LAST_ERROR_IF_NULL(g_hWnd);
	Runtime().mainHwnd.store(g_hWnd, std::memory_order_release);

	LoadSettings();
	LoadTranslateData(g_language);
	{
		wchar_t startMsg[256]{};
		swprintf_s(
			startMsg,
			L"start v1.0.0.0 (lang=%s, reconnect=%d, incoming=%d, dropReconnect=%d, saved=%zu, restartCount=%d)",
			g_language.c_str(),
			g_reconnect ? 1 : 0,
			g_incomingMode ? 1 : 0,
			g_autoReconnectOnDrop ? 1 : 0,
			g_savedLastDevices.size(),
			opts.restartCount);
		Diag::LogEvent(startMsg);
	}
	SyncAutoStart();
	SetupBluetoothAepWatcher();
	SetupDeviceWatcher();
	SetupSvgIcon(GetDpiForWindow(g_hWnd));

	WM_TASKBAR_CREATED = RegisterWindowMessageW(L"TaskbarCreated");
	LOG_LAST_ERROR_IF(WM_TASKBAR_CREATED == 0);
	if (WM_TASKBAR_CREATED != 0)
		ChangeWindowMessageFilterEx(g_hWnd, WM_TASKBAR_CREATED, MSGFLT_ALLOW, nullptr);

	g_nid.hWnd = g_niid.hWnd = g_hWnd;
	UpdateTrayTooltip();
	UpdateNotifyIcon();
	SetTimer(g_hWnd, TIMER_TRAY_HEALTH, TRAY_HEALTH_INTERVAL_MS, nullptr);

#ifdef _DEBUG
	if (opts.testHang)
		Diag::g_gracePeriodMs.store(1000, std::memory_order_relaxed);
#endif
	Diag::StartWatchdog(g_hWnd);

	if (opts.openSettings)
		PostMessageW(g_hWnd, WM_SHOWSETTINGS, 0, 0);

	PostMessageW(g_hWnd, WM_CONNECTDEVICE, 0, 0);

#ifdef _DEBUG
	if (opts.testHang)
		PostMessageW(g_hWnd, WM_DEBUG_TEST_HANG, 0, 0);
	if (opts.testCrash)
		PostMessageW(g_hWnd, WM_DEBUG_TEST_CRASH, 0, 0);
#endif

	MSG msg{};
	BOOL bRet = 0;
	while ((bRet = GetMessageW(&msg, nullptr, 0, 0)) > 0)
	{
		if (HWND hSettings = SettingsUI::GetHandle(); hSettings && IsDialogMessageW(hSettings, &msg))
			continue;

		TranslateMessage(&msg);
		DispatchMessageW(&msg);
	}

	if (bRet == -1)
	{
		LOG_LAST_ERROR();
		PerformShutdownCleanup(g_hWnd);
		const bool drained = DrainInFlightAsyncOps(SHUTDOWN_DRAIN_TIMEOUT_MS);
		g_hIconLight.reset();
		g_hIconDark.reset();
		if (!drained)
		{
			Diag::LogEvent(L"shutdown_drain_timeout (GetMessage error); fast exit");
			uninitApartment.release();
			TerminateProcess(GetCurrentProcess(), EXIT_FAILURE);
		}
		return EXIT_FAILURE;
	}

	PerformShutdownCleanup(g_hWnd);
	const bool drained = DrainInFlightAsyncOps(SHUTDOWN_DRAIN_TIMEOUT_MS);
	g_hIconLight.reset();
	g_hIconDark.reset();

	if (g_restartRequested)
	{
		g_singleInstanceMutex.reset();
		Diag::LaunchRestartProcess(0);
	}

	if (!drained)
	{
		wchar_t buf[128]{};
		swprintf_s(buf, L"shutdown_drain_timeout remaining=%d; fast exit", Runtime().activeAsyncOps.load(std::memory_order_acquire));
		Diag::LogEvent(buf);
		uninitApartment.release();
		TerminateProcess(GetCurrentProcess(), static_cast<UINT>(msg.wParam));
	}

	return static_cast<int>(msg.wParam);
	}
	catch (...)
	{
		LOG_CAUGHT_EXCEPTION();
		Diag::LogEvent(L"caught_winmain_exception");
		return EXIT_FAILURE;
	}
}

void PerformShutdownCleanup(HWND hWnd)
{
	if (g_shutdownCleanedUp)
		return;
	g_shutdownCleanedUp = true;

	Runtime().mainHwnd.store(nullptr, std::memory_order_release);
	Diag::StopWatchdog();
	DevicePopup::CloseIfOpen();
	SettingsUI::CloseIfOpen();
	if (hWnd)
	{
		KillTimer(hWnd, TIMER_RECONNECT);
		KillTimer(hWnd, TIMER_STANDBY_REARM);
		KillTimer(hWnd, TIMER_RESET_AUDIO);
		KillTimer(hWnd, TIMER_RECONCILE);
		KillTimer(hWnd, TIMER_RADIO_RETURN);
		KillTimer(hWnd, TIMER_TRAY_RETRY);
		KillTimer(hWnd, TIMER_TRAY_HEALTH);
		KillTimer(hWnd, TIMER_WATCHER_RESTART);
	}

	TeardownDeviceWatcher();
	TeardownBluetoothAepWatcher();
	const auto connectedIds = Runtime().connections.ShutdownAndCloseAll();
	const auto idsToSave = GetDeviceIdsToPersist(connectedIds);
	SaveSettingsTo(idsToSave);

	Shell_NotifyIconW(NIM_DELETE, &g_nid);
	g_trayIconRegistered = false;

	wchar_t buf[160]{};
	swprintf_s(
		buf,
		L"shutdown (connected=%zu, saved=%zu, inFlightOps=%d, restart=%d)",
		connectedIds.size(),
		idsToSave.size(),
		Runtime().activeAsyncOps.load(std::memory_order_acquire),
		g_restartRequested ? 1 : 0);
	Diag::LogEvent(buf);
}

void SetIncomingMode(bool enabled)
{
	g_incomingMode = enabled;
	if (enabled)
	{
		ArmAllStandbyDevices();
	}
	else
	{
		if (g_hWnd)
			KillTimer(g_hWnd, TIMER_STANDBY_REARM);
		Runtime().connections.CloseAllStandby();
	}

	PersistCurrentPreferences();
	UpdateTrayTooltip();
	UpdateNotifyIcon();
	SettingsUI::RefreshContent();
}

void ScheduleStandbyRearm()
{
	if (g_incomingMode && g_hWnd && !g_shutdownCleanedUp && !Runtime().connections.IsShuttingDown())
	{
		SetTimer(g_hWnd, TIMER_STANDBY_REARM, STANDBY_REARM_DELAY_MS, nullptr);
	}
}

void ArmAllStandbyDevices()
{
	if (!g_incomingMode || g_shutdownCleanedUp || Runtime().connections.IsShuttingDown())
		return;

	const auto devices = SnapshotKnownDevices();
	for (const auto& dev : devices)
	{
		if (!dev)
			continue;
		const std::wstring id(dev.Id());
		if (std::find(g_pendingDevices.begin(), g_pendingDevices.end(), id) != g_pendingDevices.end())
			continue;
		if (!Runtime().connections.HasAnyEntry(id))
			ArmStandbyAsync(dev);
	}
}

void QueueReconnectDevices(const std::vector<std::wstring>& ids, UINT initialDelayMs, int maxAttempts)
{
	if (ids.empty() || g_shutdownCleanedUp || Runtime().connections.IsShuttingDown())
		return;

	size_t added = 0;
	for (const auto& id : ids)
	{
		if (!id.empty() && std::find(g_pendingDevices.begin(), g_pendingDevices.end(), id) == g_pendingDevices.end())
		{
			g_pendingDevices.push_back(id);
			++added;
		}
	}

	if (g_pendingDevices.empty())
		return;

	g_maxReconnectAttempts = std::max<int>(1, maxAttempts);
	if (added > 0)
	{
		wchar_t buf[160]{};
		swprintf_s(buf, L"reconnect_queued (added=%zu, total=%zu, delay=%ums, maxAttempts=%d)", added, g_pendingDevices.size(), initialDelayMs, g_maxReconnectAttempts);
		Diag::LogEvent(buf);
	}

	g_reconnectAttempts = 0;
	if (initialDelayMs == 0)
	{
		TryReconnect();
	}
	else if (g_hWnd)
	{
		SetTimer(g_hWnd, TIMER_RECONNECT, initialDelayMs, nullptr);
	}
}

void ProcessDeviceEvents()
{
	auto& rt = Runtime();
	const auto events = DrainDeviceEvents();
	bool watcherStoppedInBatch = false;
	for (const auto& ev : events)
	{
		if (g_shutdownCleanedUp || rt.connections.IsShuttingDown())
			break;

		switch (ev.kind)
		{
		case DeviceEventKind::DeviceAdded:
			g_watcherRestartStreak = 0;
			if (g_incomingMode && std::find(g_pendingDevices.begin(), g_pendingDevices.end(), ev.deviceId) == g_pendingDevices.end())
			{
				if (auto dev = FindKnownDevice(ev.deviceId))
					ArmStandbyAsync(dev);
			}
			break;

		case DeviceEventKind::DeviceRemoved:
			std::erase(g_pendingDevices, ev.deviceId);
			SetConnectError(ev.deviceId, {});
			if (rt.connections.RemoveAndClose(ev.deviceId, 0).removed)
				LogDeviceEvent(L"dropped_device_removed", ev.deviceId);
			OnConnectionsChanged(false);
			break;

		case DeviceEventKind::UnexpectedDrop:
			if (g_autoReconnectOnDrop && g_userDisconnectedIds.find(ev.deviceId) == g_userDisconnectedIds.end())
			{
				QueueReconnectDevices({ ev.deviceId }, DROP_RECONNECT_DELAY_MS);
			}
			else if (g_incomingMode)
			{
				ScheduleStandbyRearm();
			}
			break;

		case DeviceEventKind::StandbyEnded:
			if (g_incomingMode)
				ScheduleStandbyRearm();
			break;

		case DeviceEventKind::RadioDisconnected:
			if (ev.btAddress != 0)
			{
				std::erase(g_pendingRadioReturnAddrs, ev.btAddress);
				LogBtAddrEvent(L"radio_disconnected", ev.btAddress);
			}
			if (rt.connections.ConnectedCount() > 0)
				ReconcileConnections();
			break;

		case DeviceEventKind::RadioConnected:
			if (ev.btAddress != 0)
			{
				LogBtAddrEvent(L"radio_connected", ev.btAddress);
				const ULONGLONG now = GetTickCount64();
				const ULONGLONG lastAttempt = GetLastOpenAttemptTick(ev.btAddress);
				const auto coolIt = g_lastRadioReturnTick.find(ev.btAddress);
				const ULONGLONG lastReturn = (coolIt != g_lastRadioReturnTick.end()) ? coolIt->second : 0;
				const bool suppressedByOwnAttempt = (lastAttempt != 0 && (now - lastAttempt) < RADIO_RECONNECT_SUPPRESS_MS);
				const bool inCooldown = (lastReturn != 0 && (now - lastReturn) < RADIO_RETURN_COOLDOWN_MS);

				// Only schedule a debounced radio-return reconnect if no retry loop is already running
				// and this RadioConnected was NOT caused by our own OpenAsync() paging the phone.
				if (g_autoReconnectOnDrop && g_pendingDevices.empty() && !suppressedByOwnAttempt && !inCooldown)
				{
					if (std::find(g_pendingRadioReturnAddrs.begin(), g_pendingRadioReturnAddrs.end(), ev.btAddress) == g_pendingRadioReturnAddrs.end())
						g_pendingRadioReturnAddrs.push_back(ev.btAddress);
					if (g_hWnd)
						SetTimer(g_hWnd, TIMER_RADIO_RETURN, RADIO_RECONNECT_DELAY_MS, nullptr);
				}
			}
			if (g_incomingMode)
				ScheduleStandbyRearm();
			break;

		case DeviceEventKind::WatcherStopped:
			watcherStoppedInBatch = true;
			break;

		case DeviceEventKind::WatcherHealthy:
			g_watcherRestartStreak = 0;
			break;
		}
	}

	if (watcherStoppedInBatch)
		ScheduleWatcherRestart();

	if (!g_shutdownCleanedUp)
	{
		DevicePopup::RefreshIfOpen();
		UpdateTrayTooltip();
		UpdateNotifyIcon();
		SettingsUI::RefreshContent();
	}
}

LRESULT CALLBACK WndProc(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam)
{
	try
	{
	switch (message)
	{
	case WM_QUERYENDSESSION:
		return TRUE;

	case WM_ENDSESSION:
		if (wParam != FALSE)
			PerformShutdownCleanup(hWnd);
		return 0;

	case WM_POWERBROADCAST:
		if ((wParam == PBT_APMRESUMEAUTOMATIC || wParam == PBT_APMRESUMESUSPEND) && !g_shutdownCleanedUp)
		{
			Diag::NotifyPowerResume();
			Diag::LogEvent(L"power_resume");
			g_watcherRestartStreak = 0;
			if (g_autoReconnectOnDrop && !g_savedLastDevices.empty() && Runtime().connections.ConnectedOrConnectingCount() == 0)
			{
				std::vector<std::wstring> toReconnect;
				for (const auto& id : g_savedLastDevices)
				{
					if (g_userDisconnectedIds.find(id) == g_userDisconnectedIds.end())
						toReconnect.push_back(id);
				}
				if (!toReconnect.empty())
					QueueReconnectDevices(toReconnect, DROP_RECONNECT_DELAY_MS, MAX_RECONNECT_ATTEMPTS);
			}
			if (g_incomingMode)
			{
				ScheduleStandbyRearm();
			}
		}
		return TRUE;

	case WM_DESTROY:
		PerformShutdownCleanup(hWnd);
		PostQuitMessage(0);
		return 0;

	case WM_SETTINGCHANGE:
		if (lParam && CompareStringOrdinal(reinterpret_cast<LPCWCH>(lParam), -1, L"ImmersiveColorSet", -1, TRUE) == CSTR_EQUAL)
		{
			RefreshMenuThemes();
			UpdateNotifyIcon();
			// Call directly on STA main thread (never PostMessageW with synchronous lParam pointer).
			DevicePopup::RefreshTheme();
			SettingsUI::RefreshTheme();
		}
		return 0;

	case WM_DPICHANGED:
		SetupSvgIcon(HIWORD(wParam));
		UpdateNotifyIcon();
		return 0;

	case WM_NOTIFYICON:
		if (g_shutdownCleanedUp)
			return 0;
		switch (LOWORD(lParam))
		{
		case NIN_SELECT:
		case NIN_KEYSELECT:
			// Open or toggle the native Win32 device popup synchronously inside WM_NOTIFYICON
			// (0 ms delay, while Explorer's foreground activation grant is live).
			if (DevicePopup::IsVisible())
			{
				DevicePopup::Hide();
			}
			else if (!DevicePopup::WasJustDismissed(250))
			{
				ShowDevicePopup();
			}
			break;

		case WM_MBUTTONUP:
			DevicePopup::Hide();
			QuickToggleLastDevice();
			break;

		case WM_CONTEXTMENU:
		{
			DevicePopup::Hide();
			POINT pt{ GET_X_LPARAM(wParam), GET_Y_LPARAM(wParam) };
			if (pt.x == -1 && pt.y == -1)
			{
				RECT iconRect{};
				if (SUCCEEDED(Shell_NotifyIconGetRect(&g_niid, &iconRect)))
				{
					pt.x = (iconRect.left + iconRect.right) / 2;
					pt.y = iconRect.top;
				}
				else
				{
					GetCursorPos(&pt);
				}
			}
			ShowContextMenu(hWnd, pt);
			break;
		}
		}
		return 0;

	case WM_CONNECTDEVICE:
		if (!g_shutdownCleanedUp && g_reconnect && !g_savedLastDevices.empty())
		{
			QueueReconnectDevices(g_savedLastDevices, 0, STARTUP_RECONNECT_ATTEMPTS);
		}
		return 0;

	case WM_SHOWSETTINGS:
		if (!g_shutdownCleanedUp)
			ShowSettingsWindow();
		return 0;

	case WM_SHOWPICKER:
		if (!g_shutdownCleanedUp)
			ShowDevicePopup();
		return 0;

	case WM_CONNECTIONS_CHANGED:
		if (!g_shutdownCleanedUp)
			OnConnectionsChanged(wParam != 0);
		return 0;

	case WM_DEVICE_EVENT:
		if (!g_shutdownCleanedUp)
			ProcessDeviceEvents();
		return 0;

#ifdef _DEBUG
	case WM_DEBUG_TEST_HANG:
		Sleep(INFINITE);
		return 0;

	case WM_DEBUG_TEST_CRASH:
	{
		HANDLE h = CreateThread(nullptr, 0, [](LPVOID) -> DWORD {
			volatile int* nullPtr = nullptr;
			*nullPtr = 0xDEADBEEF;
			return 0;
		}, nullptr, 0, nullptr);
		if (h) CloseHandle(h);
		return 0;
	}
#endif

	case WM_TIMER:
		if (g_shutdownCleanedUp)
			return 0;
		if (wParam == TIMER_RECONNECT)
		{
			KillTimer(hWnd, TIMER_RECONNECT);
			std::erase_if(g_pendingDevices, [](const std::wstring& id) {
				return Runtime().connections.IsConnected(id);
			});

			if (g_pendingDevices.empty() || g_reconnectAttempts >= g_maxReconnectAttempts)
			{
				if (!g_pendingDevices.empty())
				{
					wchar_t buf[128]{};
					swprintf_s(buf, L"reconnect_exhausted (attempts=%d, remaining=%zu)", g_reconnectAttempts, g_pendingDevices.size());
					Diag::LogEvent(buf);
				}
				g_pendingDevices.clear();
				if (g_incomingMode)
					ScheduleStandbyRearm();
			}
			else
			{
				TryReconnect();
			}
		}
		else if (wParam == TIMER_STANDBY_REARM)
		{
			KillTimer(hWnd, TIMER_STANDBY_REARM);
			ArmAllStandbyDevices();
		}
		else if (wParam == TIMER_RESET_AUDIO)
		{
			KillTimer(hWnd, TIMER_RESET_AUDIO);
			auto ids = std::move(g_resetPendingDevices);
			g_resetPendingDevices.clear();
			for (const auto& id : ids)
			{
				if (auto dev = FindKnownDevice(id))
					ConnectDevice(dev, true);
				else
					ConnectDeviceById(id, true);
			}
		}
		else if (wParam == TIMER_RECONCILE)
		{
			ReconcileConnections();
		}
		else if (wParam == TIMER_RADIO_RETURN)
		{
			KillTimer(hWnd, TIMER_RADIO_RETURN);
			auto addrs = std::move(g_pendingRadioReturnAddrs);
			g_pendingRadioReturnAddrs.clear();
			auto& rt = Runtime();
			if (g_autoReconnectOnDrop && g_pendingDevices.empty())
			{
				const ULONGLONG now = GetTickCount64();
				std::vector<std::wstring> toReconnect;
				for (uint64_t addr : addrs)
				{
					// Confirm radio is STILL connected after the 2s debounce window (not a transient flap).
					if (!IsBluetoothRadioKnownConnected(addr))
						continue;
					const ULONGLONG lastAttempt = GetLastOpenAttemptTick(addr);
					if (lastAttempt != 0 && (now - lastAttempt) < RADIO_RECONNECT_SUPPRESS_MS)
						continue;

					for (const auto& id : g_savedLastDevices)
					{
						if (g_userDisconnectedIds.find(id) != g_userDisconnectedIds.end())
							continue;
						if (rt.connections.IsConnectedOrConnecting(id))
							continue;
						uint64_t devAddr = ExtractBluetoothAddressFromId(id);
						if (devAddr == 0)
						{
							if (auto dev = FindKnownDevice(id))
								devAddr = ExtractBluetoothAddress(dev);
						}
						if (devAddr == addr)
						{
							g_lastRadioReturnTick[addr] = now;
							toReconnect.push_back(id);
						}
					}
				}
				if (!toReconnect.empty())
				{
					Diag::LogEvent(L"radio_returned_auto_reconnect");
					QueueReconnectDevices(toReconnect, 0);
				}
			}
		}
		else if (wParam == TIMER_TRAY_RETRY || wParam == TIMER_TRAY_HEALTH)
		{
			UpdateNotifyIcon();
		}
		else if (wParam == TIMER_WATCHER_RESTART)
		{
			KillTimer(hWnd, TIMER_WATCHER_RESTART);
			EnsureWatchersRunning();
		}
		return 0;

	default:
		if (WM_TASKBAR_CREATED && message == WM_TASKBAR_CREATED)
		{
			g_trayIconRegistered = false;
			Diag::LogEvent(L"taskbar_created");
			UpdateNotifyIcon();
			return 0;
		}
		return DefWindowProcW(hWnd, message, wParam, lParam);
	}
	}
	catch (...)
	{
		LOG_CAUGHT_EXCEPTION();
		Diag::LogEvent(L"caught_wndproc_exception");
		return 0;
	}
}

void OnConnectionsChanged(bool newlyConnected)
{
	auto& rt = Runtime();
	if (newlyConnected)
	{
		const auto activeIds = rt.connections.SnapshotConnectedIds();
		if (!activeIds.empty())
		{
			for (const auto& id : activeIds)
				g_userDisconnectedIds.erase(id);
			g_savedLastDevices = activeIds;
			SaveSettingsTo(g_savedLastDevices);
		}

		std::erase_if(g_pendingDevices, [](const std::wstring& id) {
			return Runtime().connections.IsConnected(id);
		});
		if (g_pendingDevices.empty() && g_hWnd)
			KillTimer(g_hWnd, TIMER_RECONNECT);
	}

	if (g_hWnd && !g_shutdownCleanedUp)
	{
		if (rt.connections.ConnectedCount() > 0)
			SetTimer(g_hWnd, TIMER_RECONCILE, RECONCILE_INTERVAL_MS, nullptr);
		else
			KillTimer(g_hWnd, TIMER_RECONCILE);
	}

	if (!g_shutdownCleanedUp)
	{
		DevicePopup::RefreshIfOpen();
		UpdateTrayTooltip();
		UpdateNotifyIcon();
		SettingsUI::RefreshContent();
	}
}

// Verifies every entry marked Connected against the live AudioPlaybackConnection::State().
// If the connection reports Closed, purge immediately. If it still reports Opened while the
// cached AEP radio map indicates Disconnected, verify live via BluetoothDevice::FromBluetoothAddressAsync
// before dropping so transient AEP watcher glitches can never kill an active audio stream.
void ReconcileConnections()
{
	auto& rt = Runtime();
	if (g_shutdownCleanedUp || rt.connections.IsShuttingDown())
		return;

	const auto entries = rt.connections.SnapshotAllEntries();
	std::vector<std::wstring> staleDropped;

	for (const auto& entry : entries)
	{
		if (entry.phase != ConnectionPhase::Connected)
			continue;

		bool stillOpen = false;
		if (entry.slot)
		{
			if (auto conn = entry.slot->GetConnection())
			{
				try
				{
					stillOpen = (conn.State() == AudioPlaybackConnectionState::Opened);
				}
				catch (...)
				{
					stillOpen = false;
				}
			}
		}

		if (!stillOpen)
		{
			const auto res = rt.connections.RemoveAndClose(entry.deviceId, entry.generation);
			if (res.removed)
			{
				LogBtAddrEvent(L"dropped_reconcile_closed", entry.btAddress);
				staleDropped.push_back(entry.deviceId);
			}
		}
		else if (entry.btAddress != 0 && IsBluetoothRadioKnownDisconnected(entry.btAddress))
		{
			VerifyActiveConnectionAsync(entry.deviceId, entry.generation, entry.btAddress);
		}
	}

	if (!staleDropped.empty())
	{
		if (g_autoReconnectOnDrop)
		{
			std::vector<std::wstring> toRetry;
			for (const auto& id : staleDropped)
			{
				if (g_userDisconnectedIds.find(id) == g_userDisconnectedIds.end())
					toRetry.push_back(id);
			}
			if (!toRetry.empty())
				QueueReconnectDevices(toRetry, DROP_RECONNECT_DELAY_MS);
			else if (g_incomingMode)
				ScheduleStandbyRearm();
		}
		else if (g_incomingMode)
		{
			ScheduleStandbyRearm();
		}

		OnConnectionsChanged(false);
	}
}

void DisconnectAllUserInitiated(const wchar_t* logTag)
{
	if (g_hWnd)
	{
		KillTimer(g_hWnd, TIMER_RECONNECT);
		KillTimer(g_hWnd, TIMER_RADIO_RETURN);
	}
	const bool hadPending = !g_pendingDevices.empty();
	g_pendingDevices.clear();
	g_pendingRadioReturnAddrs.clear();

	std::vector<std::wstring> disconnectedIds;
	if (Runtime().connections.DisconnectAllActive(false, &disconnectedIds))
	{
		for (const auto& id : disconnectedIds)
		{
			g_userDisconnectedIds.insert(id);
			SetConnectError(id, {});
		}
		LogDeviceEvent(logTag);
		OnConnectionsChanged(false);
		ScheduleStandbyRearm();
	}
	else if (hadPending)
	{
		LogDeviceEvent(logTag);
		OnConnectionsChanged(false);
		if (g_incomingMode)
			ScheduleStandbyRearm();
	}
}

void QuickToggleLastDevice()
{
	auto& rt = Runtime();
	if (rt.connections.ConnectedCount() > 0)
	{
		DisconnectAllUserInitiated(L"user_disconnect_quick_toggle");
		return;
	}

	// If a connection attempt is already in flight, show the popup so the user sees
	// progress (and can cancel explicitly) instead of silently aborting or re-triggering.
	if (rt.connections.HasAnyConnectingAttempt())
	{
		ShowDevicePopup();
		return;
	}

	if (!g_savedLastDevices.empty())
	{
		LogDeviceEvent(L"user_connect_quick_toggle");
		for (const auto& id : g_savedLastDevices)
		{
			g_userDisconnectedIds.erase(id);
			if (auto dev = FindKnownDevice(id))
				ConnectDevice(dev, true);
			else
				ConnectDeviceById(id, true);
		}
		return;
	}

	// If no history yet and exactly one paired Bluetooth audio device exists, connect directly.
	const auto known = SnapshotKnownDevices();
	if (known.size() == 1)
	{
		LogDeviceEvent(L"user_connect_quick_toggle");
		g_userDisconnectedIds.erase(std::wstring(known[0].Id()));
		ConnectDevice(known[0], true);
		return;
	}

	ShowDevicePopup();
}

void ResetAudioConnections()
{
	if (!g_hWnd)
		return;

	auto ids = Runtime().connections.ResetConnected();
	if (ids.empty())
		return;

	for (const auto& id : ids)
	{
		g_userDisconnectedIds.erase(id);
		SetConnectError(id, {});
	}
	LogDeviceEvent(L"user_reset_audio");
	g_resetPendingDevices = std::move(ids);
	OnConnectionsChanged(false);
	SetTimer(g_hWnd, TIMER_RESET_AUDIO, RESET_AUDIO_DELAY_MS, nullptr);
}

std::vector<DevicePopup::DeviceItem> BuildPopupItems()
{
	auto& rt = Runtime();
	const auto known = SnapshotKnownDevices();
	std::vector<DevicePopup::DeviceItem> items;
	items.reserve(known.size());

	for (const auto& dev : known)
	{
		if (!dev)
			continue;

		DevicePopup::DeviceItem item{};
		item.deviceId = std::wstring(dev.Id());
		item.displayName = std::wstring(dev.Name());
		if (item.displayName.empty())
			item.displayName = item.deviceId;

		const uint64_t btAddr = ExtractBluetoothAddress(dev);
		item.radioConnected = IsBluetoothRadioKnownConnected(btAddr);

		if (rt.connections.IsConnected(item.deviceId))
		{
			item.state = DevicePopup::ItemState::Connected;
		}
		else if (rt.connections.IsConnectingInMap(item.deviceId))
		{
			item.state = DevicePopup::ItemState::Connecting;
		}
		else
		{
			auto err = GetConnectError(item.deviceId);
			if (!err.empty())
			{
				item.state = DevicePopup::ItemState::Error;
				item.errorMessage = std::move(err);
			}
			else if (rt.connections.IsStandby(item.deviceId) || g_incomingMode)
			{
				item.state = DevicePopup::ItemState::Standby;
			}
			else
			{
				item.state = DevicePopup::ItemState::Disconnected;
			}
		}
		items.push_back(std::move(item));
	}

	const auto rank = [](const DevicePopup::DeviceItem& item) noexcept -> int {
		if (item.state == DevicePopup::ItemState::Connected) return 0;
		if (item.state == DevicePopup::ItemState::Connecting) return 1;
		if (item.radioConnected) return 2;
		if (std::find(g_savedLastDevices.begin(), g_savedLastDevices.end(), item.deviceId) != g_savedLastDevices.end()) return 3;
		return 4;
	};
	std::sort(items.begin(), items.end(), [&](const DevicePopup::DeviceItem& a, const DevicePopup::DeviceItem& b) {
		const int ra = rank(a);
		const int rb = rank(b);
		if (ra != rb)
			return ra < rb;
		return CompareStringOrdinal(a.displayName.c_str(), -1, b.displayName.c_str(), -1, TRUE) == CSTR_LESS_THAN;
	});
	return items;
}

void ShowDevicePopup()
{
	if (!g_hWnd || g_shutdownCleanedUp)
		return;

	ReconcileConnections();

	RECT iconRect{};
	POINT anchorPt{};
	if (SUCCEEDED(Shell_NotifyIconGetRect(&g_niid, &iconRect)))
	{
		anchorPt = { (iconRect.left + iconRect.right) / 2, (iconRect.top + iconRect.bottom) / 2 };
	}
	else
	{
		GetCursorPos(&anchorPt);
		iconRect = { anchorPt.x, anchorPt.y, anchorPt.x + 1, anchorPt.y + 1 };
	}

	DevicePopup::Callbacks cb{};
	cb.getItems = []() {
		return BuildPopupItems();
	};
	cb.onConnect = [](const std::wstring& deviceId) {
		g_userDisconnectedIds.erase(deviceId);
		SetConnectError(deviceId, {});
		if (auto dev = FindKnownDevice(deviceId))
		{
			LogDeviceEvent(L"user_connect_popup", std::wstring_view(dev.Name()));
			ConnectDevice(dev, true);
		}
		else
		{
			LogDeviceEvent(L"user_connect_popup", deviceId);
			ConnectDeviceById(deviceId, true);
		}
		DevicePopup::RefreshIfOpen();
	};
	cb.onDisconnect = [](const std::wstring& deviceId) {
		g_userDisconnectedIds.insert(deviceId);
		SetConnectError(deviceId, {});
		std::erase(g_pendingDevices, deviceId);
		if (g_pendingDevices.empty() && g_hWnd)
			KillTimer(g_hWnd, TIMER_RECONNECT);
		Runtime().connections.RemoveAndClose(deviceId, 0);
		if (auto dev = FindKnownDevice(deviceId))
			LogDeviceEvent(L"user_disconnect_popup", std::wstring_view(dev.Name()));
		else
			LogDeviceEvent(L"user_disconnect_popup", deviceId);
		OnConnectionsChanged(false);
		if (g_incomingMode)
			ScheduleStandbyRearm();
	};
	cb.onBluetoothSettings = []() {
		try
		{
			winrt::Windows::System::Launcher::LaunchUriAsync(Uri(L"ms-settings:bluetooth"));
		}
		catch (...)
		{
			LOG_CAUGHT_EXCEPTION();
		}
	};
	cb.onOpenSettings = []() {
		ShowSettingsWindow();
	};
	cb.onDismissed = []() {
		ClearAllConnectErrors();
	};

	DevicePopup::Show(iconRect, anchorPt, cb);
}

void ShowContextMenu(HWND hWnd, POINT pt)
{
	ReconcileConnections();

	wil::unique_hmenu menu(CreatePopupMenu());
	if (!menu)
		return;

	const bool hasConnected = Runtime().connections.ConnectedCount() > 0;
	const bool hasActive = Runtime().connections.ConnectedOrConnectingCount() > 0;
	const bool canReconnect = !g_savedLastDevices.empty() || SnapshotKnownDevices().size() == 1;

	AppendMenuW(menu.get(), MF_STRING, IDM_DEVICES, _(L"Select Device..."));
	if (hasActive)
	{
		AppendMenuW(menu.get(), MF_STRING, IDM_DISCONNECT_ALL, _(L"Disconnect All"));
	}
	else
	{
		AppendMenuW(menu.get(), MF_STRING | (canReconnect ? MF_ENABLED : MF_GRAYED), IDM_QUICK_TOGGLE, _(L"Reconnect Last Device"));
	}
	AppendMenuW(menu.get(), MF_STRING | (hasConnected ? MF_ENABLED : MF_GRAYED), IDM_RESET_AUDIO, _(L"Reset Audio Connection"));
	AppendMenuW(menu.get(), MF_SEPARATOR, 0, nullptr);
	AppendMenuW(menu.get(), MF_STRING, IDM_BLUETOOTH_SETTINGS, _(L"Bluetooth Settings"));
	AppendMenuW(menu.get(), MF_STRING, IDM_SETTINGS, _(L"Settings..."));
	AppendMenuW(menu.get(), MF_SEPARATOR, 0, nullptr);
	AppendMenuW(menu.get(), MF_STRING, IDM_RESTART, _(L"Restart"));
	AppendMenuW(menu.get(), MF_STRING, IDM_EXIT, _(L"Exit"));
	SetMenuDefaultItem(menu.get(), IDM_DEVICES, FALSE);

	SetForegroundWindow(hWnd);
	const UINT cmd = TrackPopupMenuEx(
		menu.get(),
		TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY,
		pt.x,
		pt.y,
		hWnd,
		nullptr);
	PostMessageW(hWnd, WM_NULL, 0, 0);

	switch (cmd)
	{
	case IDM_DEVICES:
		ShowDevicePopup();
		break;
	case IDM_QUICK_TOGGLE:
		QuickToggleLastDevice();
		break;
	case IDM_DISCONNECT_ALL:
		DisconnectAllUserInitiated(L"user_disconnect_menu");
		break;
	case IDM_RESET_AUDIO:
		ResetAudioConnections();
		break;
	case IDM_BLUETOOTH_SETTINGS:
		try
		{
			winrt::Windows::System::Launcher::LaunchUriAsync(Uri(L"ms-settings:bluetooth"));
		}
		catch (...)
		{
			LOG_CAUGHT_EXCEPTION();
		}
		break;
	case IDM_SETTINGS:
		ShowSettingsWindow();
		break;
	case IDM_RESTART:
		RequestRestart(hWnd);
		break;
	case IDM_EXIT:
		RequestExit(hWnd);
		break;
	default:
		break;
	}
}

void ShowSettingsWindow()
{
	ReconcileConnections();

	SettingsUI::Callbacks cb{};
	cb.getConnectedNames = []() {
		return Runtime().connections.SnapshotConnectedNames();
	};
	cb.getConnectingCount = []() {
		return Runtime().connections.ConnectingCount();
	};
	cb.getStandbyCount = []() {
		return Runtime().connections.StandbyCount();
	};
	cb.onSelectDevice = []() {
		ShowDevicePopup();
	};
	cb.onResetAudio = []() {
		ResetAudioConnections();
	};
	cb.onDisconnectAll = []() {
		DisconnectAllUserInitiated(L"user_disconnect_settings");
	};
	cb.onAutoStartChanged = [](bool enabled) -> bool {
		if (!SetAutoStart(enabled))
			return false;
		g_autoStart = enabled;
		PersistCurrentPreferences();
		return true;
	};
	cb.onReconnectChanged = [](bool enabled) {
		g_reconnect = enabled;
		PersistCurrentPreferences();
	};
	cb.onDropReconnectChanged = [](bool enabled) {
		g_autoReconnectOnDrop = enabled;
		PersistCurrentPreferences();
	};
	cb.onIncomingModeChanged = [](bool enabled) {
		SetIncomingMode(enabled);
	};
	cb.onLanguageChanged = [](const std::wstring& langCode) {
		if (!IsSupportedLanguageCode(langCode))
			return;
		g_language = langCode;
		LoadTranslateData(g_language);
		PersistCurrentPreferences();
		SettingsUI::ApplyLocalization();
		DevicePopup::RefreshIfOpen();
		UpdateTrayTooltip();
		UpdateNotifyIcon();
	};
	cb.onOpenConfigFolder = [](HWND owner) {
		try
		{
			const auto dir = GetConfigDirectory();
			ShellExecuteW(owner, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
		}
		CATCH_LOG();
	};

	SettingsUI::Show(cb);
}

void RequestExit(HWND hWnd)
{
	if (Runtime().connections.ConnectedOrConnectingCount() == 0)
	{
		PostMessageW(hWnd, WM_CLOSE, 0, 0);
		return;
	}

	const TASKDIALOG_BUTTON buttons[] = {
		{ IDOK, _(L"Exit") },
		{ IDCANCEL, _(L"Cancel") }
	};

	TASKDIALOGCONFIG tdc{};
	tdc.cbSize = sizeof(tdc);
	tdc.hwndParent = SettingsUI::GetHandle();
	tdc.hInstance = g_hInst;
	tdc.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW;
	if (g_reconnect)
		tdc.dwFlags |= TDF_VERIFICATION_FLAG_CHECKED;
	tdc.pszWindowTitle = _(L"Open Audio Bluetooth Receiver");
	tdc.pszMainInstruction = _(L"All connections will be closed.\nExit anyway?");
	tdc.pszVerificationText = _(L"Reconnect on next start");
	tdc.cButtons = ARRAYSIZE(buttons);
	tdc.pButtons = buttons;
	tdc.nDefaultButton = IDCANCEL;

	int clicked = IDCANCEL;
	BOOL reconnectChecked = g_reconnect ? TRUE : FALSE;
	const HRESULT hr = TaskDialogIndirect(&tdc, &clicked, nullptr, &reconnectChecked);
	if (SUCCEEDED(hr) && clicked == IDOK)
	{
		g_reconnect = (reconnectChecked != FALSE);
		PostMessageW(hWnd, WM_CLOSE, 0, 0);
	}
}

void RequestRestart(HWND hWnd)
{
	g_restartRequested = true;
	PostMessageW(hWnd, WM_CLOSE, 0, 0);
}

void TryReconnect()
{
	auto& rt = Runtime();
	if (g_shutdownCleanedUp || rt.connections.IsShuttingDown())
		return;

	std::erase_if(g_pendingDevices, [](const std::wstring& id) {
		return Runtime().connections.IsConnected(id);
	});
	if (g_pendingDevices.empty())
	{
		if (g_hWnd)
			KillTimer(g_hWnd, TIMER_RECONNECT);
		if (g_incomingMode)
			ScheduleStandbyRearm();
		return;
	}

	++g_reconnectAttempts;
	for (const auto& deviceId : g_pendingDevices)
	{
		if (!rt.connections.IsConnectedOrConnecting(deviceId))
		{
			if (auto dev = FindKnownDevice(deviceId))
				ConnectDevice(dev, false);
			else
				ConnectDeviceById(deviceId, false);
		}
	}

	// Always arm a single follow-up check timer so the final attempt deterministically
	// cleans up g_pendingDevices and re-arms Standby once its timeout window elapses.
	if (g_hWnd)
		SetTimer(g_hWnd, TIMER_RECONNECT, RECONNECT_INTERVAL_MS, nullptr);
}

// Arms a passive A2DP sink listener (StartAsync only, no OpenAsync) so a paired phone can
// initiate playback connection directly from the phone's Bluetooth settings.
winrt::fire_and_forget ArmStandbyAsync(DeviceInformation device)
{
	AsyncOpGuard opGuard;
	uint64_t gen = 0;
	std::wstring deviceId;
	try
	{
		auto& rt = Runtime();
		if (!device || !g_incomingMode || rt.connections.IsShuttingDown())
			co_return;

		deviceId = std::wstring(device.Id());
		if (!rt.connections.TryBeginStandbyArm(deviceId, MAX_LAST_DEVICES))
			co_return;

		auto endArm = wil::scope_exit([deviceId]() noexcept {
			Runtime().connections.EndStandbyArm(deviceId);
		});

		const uint64_t btAddr = ExtractBluetoothAddress(device);
		auto connection = AudioPlaybackConnection::TryCreateFromId(device.Id());
		if (!connection)
			co_return;

		gen = rt.connections.AllocateGeneration();
		auto token = AttachStateChangedHandler(connection, deviceId, gen, btAddr);

		auto slot = std::make_shared<ConnectionSlot>();
		slot->connection = connection;
		slot->stateChangedToken = token;
		slot->InitEvents();

		slot->BeginOp();
		auto endOp = wil::scope_exit([slot]() noexcept {
			slot->SignalStartDone();
			slot->EndOp();
		});

		ActiveConnection replaced{};
		if (!rt.connections.RegisterConnection(deviceId, gen, btAddr, ConnectionPhase::Standby, device, slot, replaced))
		{
			slot->RequestClose();
			co_return;
		}
		ConnectionManager::CloseEntryUnlocked(replaced);

		co_await connection.StartAsync();
		slot->startSucceeded.store(true, std::memory_order_release);
		slot->SignalStartDone();

		if (!rt.connections.MarkStarted(deviceId, gen))
			co_return;

		// Check if the remote phone is genuinely connected (verified against Bluetooth radio).
		if (auto liveConn = slot->GetConnection(); liveConn && liveConn.State() == AudioPlaybackConnectionState::Opened)
		{
			VerifyAndPromoteIncomingAsync(deviceId, gen, btAddr);
		}
		else
		{
			PostMainMessage(WM_CONNECTIONS_CHANGED, 0, 0);
		}
	}
	catch (...)
	{
		if (gen != 0 && !deviceId.empty())
			Runtime().connections.RemoveAndClose(deviceId, gen);
		LOG_CAUGHT_EXCEPTION();
	}
}

winrt::Windows::Foundation::IAsyncAction ConnectDeviceHoldingAttemptAsync(DeviceInformation device, std::wstring deviceId, bool showErrorInPicker)
{
	auto& rt = Runtime();
	RememberKnownDeviceIfMissing(deviceId, device);
	SetConnectError(deviceId, {});

	bool success = false;
	std::wstring errorMessage;
	uint64_t gen = 0;
	const uint64_t btAddr = ExtractBluetoothAddress(device);
	RecordOpenAttemptTick(btAddr);

	int openStatusLog = -1;
	uint32_t openExtErrorLog = 0;
	int stateAfterOpenLog = -1;
	try
	{
		std::shared_ptr<ConnectionSlot> slot;
		bool alreadyStarted = false;
		bool promotedFromStandby = false;

		// Reuse an existing Standby listener (even if its StartAsync is still in flight!)
		// so we never call Close() on a connection while Windows.Media.Devices.dll is inside StartAsync.
		if (rt.connections.TryPromoteStandbyToConnecting(deviceId, device, slot, alreadyStarted, gen))
		{
			promotedFromStandby = true;
		}
		else
		{
			auto connection = AudioPlaybackConnection::TryCreateFromId(device.Id());
			if (connection)
			{
				gen = rt.connections.AllocateGeneration();
				auto token = AttachStateChangedHandler(connection, deviceId, gen, btAddr);

				slot = std::make_shared<ConnectionSlot>();
				slot->connection = connection;
				slot->stateChangedToken = token;
				slot->InitEvents();

				ActiveConnection replaced{};
				if (!rt.connections.RegisterConnection(deviceId, gen, btAddr, ConnectionPhase::Connecting, device, slot, replaced))
				{
					slot->RequestClose();
					co_return;
				}
				ConnectionManager::CloseEntryUnlocked(replaced);
			}
		}

		if (slot)
		{
			// Notify UI now that the Connecting phase is registered in m_connections.
			PostMainMessage(WM_CONNECTIONS_CHANGED, 0, 0);

			bool readyToOpen = true;
			if (!alreadyStarted)
			{
				if (promotedFromStandby)
				{
					// ArmStandbyAsync is the sole awaiter of its StartAsync() IAsyncAction.
					// Never co_await the same WinRT IAsyncAction twice (doing so throws
					// E_ILLEGAL_DELEGATE_ASSIGNMENT and triggers a CppWinRT disconnect_aware_handler
					// double-resume UAF / 0xC0000374 heap corruption). Wait on the Win32 event instead.
					if (slot->startDoneEvent)
					{
						slot->BeginOp();
						auto endStartWait = wil::scope_exit([slot]() noexcept { slot->EndOp(); });
						const bool signaled = co_await winrt::resume_on_signal(slot->startDoneEvent.get(), std::chrono::seconds(10));
						if (!signaled || !slot->startSucceeded.load(std::memory_order_acquire) || rt.connections.IsShuttingDown())
						{
							readyToOpen = false;
							success = false;
							errorMessage = signaled ? _(L"Unknown error") : _(L"The request timed out");
						}
					}
				}
				else if (auto conn = slot->GetConnection())
				{
					slot->BeginOp();
					auto endStartOp = wil::scope_exit([slot]() noexcept { slot->EndOp(); });
					co_await conn.StartAsync();
				}
				if (readyToOpen && !rt.connections.MarkStarted(deviceId, gen))
					co_return;
			}

			if (readyToOpen)
			{
				if (auto conn = slot->GetConnection())
				{
					RecordOpenAttemptTick(btAddr);
					slot->ResetOpened();
					slot->BeginOp();
					auto endOpenOp = wil::scope_exit([slot]() noexcept { slot->EndOp(); });
					auto result = co_await conn.OpenAsync();
					RecordOpenAttemptTick(btAddr);
					openStatusLog = static_cast<int>(result.Status());
					openExtErrorLog = static_cast<uint32_t>(result.ExtendedError().value);
					stateAfterOpenLog = static_cast<int>(conn.State());
					switch (result.Status())
					{
					case AudioPlaybackConnectionOpenResultStatus::Success:
						if (conn.State() == AudioPlaybackConnectionState::Opened)
						{
							success = true;
						}
						else
						{
							// Windows 11 BthAvctpSvc frequently returns OpenAsync() == Success BEFORE
							// AudioPlaybackConnection::State() flips from Closed(0) to Opened(1)
							// (typically 100-1000 ms later while AVDTP completes). Wait up to 3 s for
							// StateChanged(Opened) instead of prematurely closing a succeeding link.
							const ULONGLONG waitDeadline = GetTickCount64() + 3000ULL;
							while (!rt.connections.IsShuttingDown() && slot->GetConnection())
							{
								if (conn.State() == AudioPlaybackConnectionState::Opened)
								{
									success = true;
									break;
								}
								const ULONGLONG now = GetTickCount64();
								if (now >= waitDeadline)
									break;
								const auto sliceMs = std::min<ULONGLONG>(300ULL, waitDeadline - now);
								if (slot->openedEvent)
								{
									const bool woke = co_await winrt::resume_on_signal(slot->openedEvent.get(), std::chrono::milliseconds(sliceMs));
									if (woke && conn.State() != AudioPlaybackConnectionState::Opened && slot->GetConnection())
									{
										slot->ResetOpened();
										co_await winrt::resume_after(std::chrono::milliseconds(100));
									}
								}
								else
								{
									co_await winrt::resume_after(std::chrono::milliseconds(sliceMs));
								}
							}
							stateAfterOpenLog = static_cast<int>(conn.State());
							if (!success)
							{
								errorMessage = (btAddr != 0 && IsBluetoothRadioKnownDisconnected(btAddr))
									? std::wstring(_(L"Device unreachable or Bluetooth disconnected"))
									: std::wstring(_(L"Device did not open audio playback"));
							}
						}
						break;
					case AudioPlaybackConnectionOpenResultStatus::RequestTimedOut:
						success = false;
						errorMessage = _(L"The request timed out");
						break;
					case AudioPlaybackConnectionOpenResultStatus::DeniedBySystem:
						success = false;
						errorMessage = _(L"The operation was denied by the system");
						break;
					case AudioPlaybackConnectionOpenResultStatus::UnknownFailure:
						success = false;
						if (FAILED(result.ExtendedError()))
							winrt::throw_hresult(result.ExtendedError());
						errorMessage = _(L"Connection failed");
						break;
					}
				}
				else
				{
					co_return;
				}
			}
		}
		else
		{
			success = false;
			errorMessage = _(L"Unknown error");
		}
	}
	catch (winrt::hresult_error const& ex)
	{
		success = false;
		FormatHResultMessage(ex, errorMessage);
		LOG_CAUGHT_EXCEPTION();
	}
	catch (...)
	{
		success = false;
		errorMessage = _(L"Unknown error");
		LOG_CAUGHT_EXCEPTION();
	}

	if (success)
	{
		if (btAddr != 0)
		{
			std::lock_guard lock(rt.aepMutex);
			rt.btRadioConnected[btAddr] = true;
		}
		if (rt.connections.MarkConnected(deviceId, gen))
		{
			SetConnectError(deviceId, {});
			LogDeviceEvent(L"connected_active", device ? std::wstring_view(device.Name()) : std::wstring_view(deviceId));
			PostMainMessage(WM_CONNECTIONS_CHANGED, 1, 0);
		}
	}
	else
	{
		const auto res = (gen != 0) ? rt.connections.RemoveAndClose(deviceId, gen) : RemoveResult{};
		if (!rt.connections.IsShuttingDown())
		{
			if (res.removed || gen == 0)
			{
				const std::wstring devLabel = device ? std::wstring(device.Name()) : deviceId;
				wchar_t failBuf[384]{};
				swprintf_s(
					failBuf,
					L"connect_failed (%.*s): status=%d ext=0x%08lX state=%d radio=%d msg=%.*s",
					static_cast<int>(std::min<size_t>(devLabel.size(), 64)), devLabel.c_str(),
					openStatusLog,
					static_cast<unsigned long>(openExtErrorLog),
					stateAfterOpenLog,
					(btAddr != 0 && IsBluetoothRadioKnownConnected(btAddr)) ? 1 : 0,
					static_cast<int>(std::min<size_t>(errorMessage.size(), 120)), errorMessage.c_str());
				Diag::LogEvent(failBuf);
			}
			if (showErrorInPicker && (res.removed || gen == 0))
				SetConnectError(deviceId, std::move(errorMessage));
			else
				SetConnectError(deviceId, {});
			if (g_incomingMode)
				EnqueueDeviceEvent(DeviceEventKind::StandbyEnded, deviceId, btAddr);
			PostMainMessage(WM_CONNECTIONS_CHANGED, 0, 0);
		}
	}
}

winrt::fire_and_forget ConnectDevice(DeviceInformation device, bool showErrorInPicker)
{
	AsyncOpGuard opGuard;
	try
	{
		if (!device)
			co_return;

		const std::wstring deviceId(device.Id());
		if (!Runtime().connections.TryBeginConnect(deviceId))
			co_return;

		auto endAttempt = wil::scope_exit([deviceId]() noexcept {
			Runtime().connections.EndConnectAttempt(deviceId);
		});

		co_await ConnectDeviceHoldingAttemptAsync(device, deviceId, showErrorInPicker);
	}
	catch (...)
	{
		LOG_CAUGHT_EXCEPTION();
	}
}

winrt::fire_and_forget ConnectDeviceById(std::wstring deviceId, bool showErrorInPicker)
{
	AsyncOpGuard opGuard;
	try
	{
		if (deviceId.empty())
			co_return;

		if (!Runtime().connections.TryBeginConnect(deviceId))
			co_return;

		auto endAttempt = wil::scope_exit([deviceId]() noexcept {
			Runtime().connections.EndConnectAttempt(deviceId);
		});

		DeviceInformation device{ nullptr };
		try
		{
			device = co_await DeviceInformation::CreateFromIdAsync(deviceId);
		}
		catch (...)
		{
			LOG_CAUGHT_EXCEPTION();
			co_return;
		}

		if (!device || Runtime().connections.IsShuttingDown())
			co_return;

		co_await ConnectDeviceHoldingAttemptAsync(device, deviceId, showErrorInPicker);
	}
	catch (...)
	{
		LOG_CAUGHT_EXCEPTION();
	}
}

void SetupBluetoothAepWatcher()
{
	try
	{
		// Track paired Classic Bluetooth radio connectivity (System.Devices.Aep.IsConnected).
		// IMPORTANT: Use GetDeviceSelectorFromPairingState(true) which sets IssueInquiry=False;
		// omitting IsPaired/IssueInquiry triggers a 30-second active Bluetooth inquiry radio scan
		// that spikes CPU and disrupts active A2DP audio links.
		auto props = winrt::single_threaded_vector<winrt::hstring>({
			L"System.Devices.Aep.IsConnected",
			L"System.Devices.Aep.DeviceAddress"
		});
		auto watcher = DeviceInformation::CreateWatcher(
			BluetoothDevice::GetDeviceSelectorFromPairingState(true),
			props,
			DeviceInformationKind::AssociationEndpoint);

		const auto addedToken = watcher.Added([](const DeviceWatcher&, const DeviceInformation& info) {
			try
			{
				auto& rt = Runtime();
				if (!info || rt.connections.IsShuttingDown())
					return;
				uint64_t addr = 0;
				bool hasConnectedProp = false;
				bool connected = false;
				if (auto v = info.Properties().TryLookup(L"System.Devices.Aep.DeviceAddress"))
				{
					if (auto pv = v.try_as<IPropertyValue>(); pv && pv.Type() == PropertyType::String)
						addr = ParseBluetoothAddress(std::wstring_view(pv.GetString()));
				}
				if (auto v = info.Properties().TryLookup(L"System.Devices.Aep.IsConnected"))
				{
					if (auto pv = v.try_as<IPropertyValue>(); pv && pv.Type() == PropertyType::Boolean)
					{
						hasConnectedProp = true;
						connected = pv.GetBoolean();
					}
				}
				if (addr != 0)
				{
					std::lock_guard lock(rt.aepMutex);
					rt.aepIdToAddr.insert_or_assign(std::wstring(info.Id()), addr);
					if (hasConnectedProp)
						rt.btRadioConnected.insert_or_assign(addr, connected);
				}
			}
			catch (...)
			{
				LOG_CAUGHT_EXCEPTION();
			}
		});

		const auto updatedToken = watcher.Updated([](const DeviceWatcher&, const DeviceInformationUpdate& update) {
			try
			{
				auto& rt = Runtime();
				if (!update || rt.connections.IsShuttingDown())
					return;
				auto v = update.Properties().TryLookup(L"System.Devices.Aep.IsConnected");
				if (!v)
					return;
				auto pv = v.try_as<IPropertyValue>();
				if (!pv || pv.Type() != PropertyType::Boolean)
					return;

				const bool connected = pv.GetBoolean();
				uint64_t changedAddr = 0;
				bool becameDisconnected = false;
				bool becameConnected = false;
				{
					std::lock_guard lock(rt.aepMutex);
					if (auto it = rt.aepIdToAddr.find(std::wstring(update.Id())); it != rt.aepIdToAddr.end())
					{
						changedAddr = it->second;
						const auto cit = rt.btRadioConnected.find(changedAddr);
						const bool prev = (cit != rt.btRadioConnected.end()) ? cit->second : false;
						rt.btRadioConnected[changedAddr] = connected;
						becameDisconnected = (prev && !connected);
						becameConnected = (!prev && connected);
					}
				}
				if (becameDisconnected)
					EnqueueDeviceEvent(DeviceEventKind::RadioDisconnected, {}, changedAddr);
				else if (becameConnected)
					EnqueueDeviceEvent(DeviceEventKind::RadioConnected, {}, changedAddr);
			}
			catch (...)
			{
				LOG_CAUGHT_EXCEPTION();
			}
		});

		const auto removedToken = watcher.Removed([](const DeviceWatcher&, const DeviceInformationUpdate& update) {
			try
			{
				auto& rt = Runtime();
				if (!update || rt.connections.IsShuttingDown())
					return;
				uint64_t removedAddr = 0;
				bool hadConnected = false;
				{
					std::lock_guard lock(rt.aepMutex);
					if (auto it = rt.aepIdToAddr.find(std::wstring(update.Id())); it != rt.aepIdToAddr.end())
					{
						removedAddr = it->second;
						if (auto cit = rt.btRadioConnected.find(removedAddr); cit != rt.btRadioConnected.end())
						{
							hadConnected = cit->second;
							rt.btRadioConnected.erase(cit);
						}
						rt.aepIdToAddr.erase(it);
					}
				}
				if (hadConnected)
					EnqueueDeviceEvent(DeviceEventKind::RadioDisconnected, {}, removedAddr);
			}
			catch (...)
			{
				LOG_CAUGHT_EXCEPTION();
			}
		});

		const auto enumToken = watcher.EnumerationCompleted([](const DeviceWatcher&, const winrt::Windows::Foundation::IInspectable&) {
			try
			{
				if (Runtime().connections.IsShuttingDown())
					return;
				Diag::LogEvent(L"aep_enumerated");
				EnqueueDeviceEvent(DeviceEventKind::WatcherHealthy, {});
			}
			catch (...)
			{
				LOG_CAUGHT_EXCEPTION();
			}
		});

		const auto stoppedToken = watcher.Stopped([](const DeviceWatcher&, const winrt::Windows::Foundation::IInspectable&) {
			try
			{
				if (Runtime().connections.IsShuttingDown())
					return;
				Diag::LogEvent(L"aep_watcher_stopped");
				EnqueueDeviceEvent(DeviceEventKind::WatcherStopped, {});
			}
			catch (...)
			{
				LOG_CAUGHT_EXCEPTION();
			}
		});

		{
			auto& rt = Runtime();
			std::lock_guard lock(rt.aepMutex);
			rt.aepWatcher = watcher;
			rt.aepAddedToken = addedToken;
			rt.aepUpdatedToken = updatedToken;
			rt.aepRemovedToken = removedToken;
			rt.aepEnumCompletedToken = enumToken;
			rt.aepStoppedToken = stoppedToken;
		}
		watcher.Start();
	}
	catch (...)
	{
		LOG_CAUGHT_EXCEPTION();
		ScheduleWatcherRestart();
	}
}

void SetupDeviceWatcher()
{
	try
	{
		auto props = winrt::single_threaded_vector<winrt::hstring>({
			L"System.DeviceInterface.Bluetooth.DeviceAddress"
		});
		auto watcher = DeviceInformation::CreateWatcher(AudioPlaybackConnection::GetDeviceSelector(), props);
		const auto addedToken = watcher.Added([](const DeviceWatcher&, const DeviceInformation& info) {
			try
			{
				auto& rt = Runtime();
				if (!info || rt.connections.IsShuttingDown())
					return;
				const std::wstring id(info.Id());
				{
					std::lock_guard lock(rt.watcherMutex);
					rt.knownDevices.insert_or_assign(id, info);
				}
				EnqueueDeviceEvent(DeviceEventKind::DeviceAdded, id);
			}
			catch (...)
			{
				LOG_CAUGHT_EXCEPTION();
			}
		});

		const auto updatedToken = watcher.Updated([](const DeviceWatcher&, const DeviceInformationUpdate& update) {
			try
			{
				auto& rt = Runtime();
				if (!update || rt.connections.IsShuttingDown())
					return;
				const std::wstring id(update.Id());
				DeviceInformation dev{ nullptr };
				{
					std::lock_guard lock(rt.watcherMutex);
					if (auto it = rt.knownDevices.find(id); it != rt.knownDevices.end())
						dev = it->second;
				}
				if (dev)
					dev.Update(update);
			}
			catch (...)
			{
				LOG_CAUGHT_EXCEPTION();
			}
		});

		const auto removedToken = watcher.Removed([](const DeviceWatcher&, const DeviceInformationUpdate& update) {
			try
			{
				auto& rt = Runtime();
				if (!update || rt.connections.IsShuttingDown())
					return;
				const std::wstring id(update.Id());
				{
					std::lock_guard lock(rt.watcherMutex);
					rt.knownDevices.erase(id);
				}
				EnqueueDeviceEvent(DeviceEventKind::DeviceRemoved, id);
			}
			catch (...)
			{
				LOG_CAUGHT_EXCEPTION();
			}
		});

		const auto stoppedToken = watcher.Stopped([](const DeviceWatcher&, const winrt::Windows::Foundation::IInspectable&) {
			try
			{
				if (Runtime().connections.IsShuttingDown())
					return;
				Diag::LogEvent(L"device_watcher_stopped");
				EnqueueDeviceEvent(DeviceEventKind::WatcherStopped, {});
			}
			catch (...)
			{
				LOG_CAUGHT_EXCEPTION();
			}
		});

		{
			auto& rt = Runtime();
			std::lock_guard lock(rt.watcherMutex);
			rt.deviceWatcher = watcher;
			rt.watcherAddedToken = addedToken;
			rt.watcherUpdatedToken = updatedToken;
			rt.watcherRemovedToken = removedToken;
			rt.watcherStoppedToken = stoppedToken;
		}
		watcher.Start();
	}
	catch (...)
	{
		LOG_CAUGHT_EXCEPTION();
		ScheduleWatcherRestart();
	}
}

void EnsureWatchersRunning()
{
	auto& rt = Runtime();
	if (g_shutdownCleanedUp || rt.connections.IsShuttingDown())
		return;

	auto needsRestart = [](const DeviceWatcher& w) noexcept -> bool {
		if (!w)
			return true;
		try
		{
			const auto st = w.Status();
			return st == DeviceWatcherStatus::Stopped || st == DeviceWatcherStatus::Aborted;
		}
		catch (...)
		{
			return true;
		}
	};

	bool restartAep = false;
	{
		std::lock_guard lock(rt.aepMutex);
		restartAep = needsRestart(rt.aepWatcher);
	}
	if (restartAep)
	{
		Diag::LogEvent(L"aep_watcher_restarting");
		TeardownBluetoothAepWatcher();
		SetupBluetoothAepWatcher();
	}

	bool restartDev = false;
	{
		std::lock_guard lock(rt.watcherMutex);
		restartDev = needsRestart(rt.deviceWatcher);
	}
	if (restartDev)
	{
		Diag::LogEvent(L"device_watcher_restarting");
		TeardownDeviceWatcher();
		SetupDeviceWatcher();
	}
}

void SetupSvgIcon(UINT dpi) noexcept
{
	if (dpi == 0)
		dpi = USER_DEFAULT_SCREEN_DPI;
	int width = GetSystemMetricsForDpi(SM_CXSMICON, dpi);
	int height = GetSystemMetricsForDpi(SM_CYSMICON, dpi);
	if (width <= 0) width = GetSystemMetrics(SM_CXSMICON);
	if (height <= 0) height = GetSystemMetrics(SM_CYSMICON);
	if (width <= 0) width = 16;
	if (height <= 0) height = 16;

	try
	{
		auto hRes = FindResourceW(g_hInst, MAKEINTRESOURCEW(1), L"SVG");
		if (hRes)
		{
			const auto size = SizeofResource(g_hInst, hRes);
			auto hResData = (size > 0) ? LoadResource(g_hInst, hRes) : nullptr;
			const auto* svgData = hResData ? reinterpret_cast<const char*>(LockResource(hResData)) : nullptr;
			if (svgData && size > 0)
			{
				const std::string_view svg(svgData, size);
				auto newLight = SvgTohIcon(svg, width, height, { 0, 0, 0, 1 });
				auto newDark = SvgTohIcon(svg, width, height, { 1, 1, 1, 1 });
				if (newLight && newDark)
				{
					g_hIconLight = std::move(newLight);
					g_hIconDark = std::move(newDark);
					return;
				}
			}
		}
	}
	catch (...)
	{
		LOG_CAUGHT_EXCEPTION();
		Diag::LogEvent(L"svg_icon_render_fallback");
	}

	// Fallback: never fail-fast on Direct2D/GPU TDR/DPI errors; keep existing icons or load embedded .ico.
	if (!g_hIconLight)
		g_hIconLight.reset(reinterpret_cast<HICON>(LoadImageW(g_hInst, MAKEINTRESOURCEW(IDI_OPENAUDIOBLUETOOTHRECEIVER), IMAGE_ICON, width, height, LR_DEFAULTCOLOR)));
	if (!g_hIconDark)
		g_hIconDark.reset(reinterpret_cast<HICON>(LoadImageW(g_hInst, MAKEINTRESOURCEW(IDI_OPENAUDIOBLUETOOTHRECEIVER), IMAGE_ICON, width, height, LR_DEFAULTCOLOR)));
}

void UpdateTrayTooltip()
{
	std::wstring tip = _(L"Open Audio Bluetooth Receiver");
	const auto names = Runtime().connections.SnapshotConnectedNames();
	if (!names.empty())
	{
		tip += L" - ";
		tip += _(L"Connected");
		tip += L": ";
		for (size_t i = 0; i < names.size(); ++i)
		{
			if (i > 0)
				tip += L", ";
			tip += names[i];
		}
	}
	else if (Runtime().connections.ConnectingCount() > 0)
	{
		tip += L" - ";
		tip += _(L"Connecting");
	}
	else if (g_incomingMode)
	{
		tip += L" - ";
		tip += _(L"Standby");
	}

	wcsncpy_s(g_nid.szTip, tip.c_str(), _TRUNCATE);
}

void UpdateNotifyIcon() noexcept
{
	HICON icon = IsSystemLightTheme() ? g_hIconLight.get() : g_hIconDark.get();
	if (!icon)
		icon = g_hIconDark.get() ? g_hIconDark.get() : g_hIconLight.get();
	if (!icon)
		icon = LoadIconW(g_hInst, MAKEINTRESOURCEW(IDI_OPENAUDIOBLUETOOTHRECEIVER));
	g_nid.hIcon = icon;

	if (g_trayIconRegistered && Shell_NotifyIconW(NIM_MODIFY, &g_nid))
	{
		if (g_hWnd)
			KillTimer(g_hWnd, TIMER_TRAY_RETRY);
		return;
	}

	const bool wasRegistered = g_trayIconRegistered;
	if (Shell_NotifyIconW(NIM_ADD, &g_nid))
	{
		g_trayIconRegistered = true;
		LOG_IF_WIN32_BOOL_FALSE(Shell_NotifyIconW(NIM_SETVERSION, &g_nid));
		if (g_hWnd)
			KillTimer(g_hWnd, TIMER_TRAY_RETRY);
		if (wasRegistered)
			Diag::LogEvent(L"tray_readded_self_heal");
	}
	else if (Shell_NotifyIconW(NIM_MODIFY, &g_nid))
	{
		g_trayIconRegistered = true;
		if (g_hWnd)
			KillTimer(g_hWnd, TIMER_TRAY_RETRY);
	}
	else
	{
		g_trayIconRegistered = false;
		LOG_LAST_ERROR();
		if (g_hWnd && !g_shutdownCleanedUp)
			SetTimer(g_hWnd, TIMER_TRAY_RETRY, TRAY_RETRY_INTERVAL_MS, nullptr);
	}
}

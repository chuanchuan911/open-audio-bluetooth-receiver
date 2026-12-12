#pragma once

#include <memory>

enum class ConnectionPhase
{
	Standby,    // StartAsync() active, listening for incoming phone connection
	Connecting, // PC-initiated OpenAsync() in progress
	Connected,  // AudioPlaybackConnectionState::Opened (PC or incoming phone)
};

// Coordinates safe lifetime for a single WinRT AudioPlaybackConnection.
// Windows.Media.Devices.dll crashes with 0xC0000005 if Close() is invoked while StartAsync()
// or OpenAsync() is still executing on an internal worker thread. ConnectionSlot defers
// Close() automatically until all in-flight async operations finish.
struct ConnectionSlot
{
	std::mutex opMutex;
	AudioPlaybackConnection connection{ nullptr };
	winrt::event_token stateChangedToken{};
	wil::unique_event startDoneEvent;
	wil::unique_event openedEvent;
	std::atomic<bool> startSucceeded{ false };
	int inFlightOps = 0;
	bool closeRequested = false;

	void InitEvents()
	{
		if (!startDoneEvent)
			startDoneEvent.create(wil::EventOptions::ManualReset);
		if (!openedEvent)
			openedEvent.create(wil::EventOptions::ManualReset);
	}

	void SignalStartDone() noexcept
	{
		if (startDoneEvent)
			startDoneEvent.SetEvent();
	}

	void SignalOpened() noexcept
	{
		if (openedEvent)
			openedEvent.SetEvent();
	}

	void ResetOpened() noexcept
	{
		if (openedEvent)
			openedEvent.ResetEvent();
	}

	void BeginOp()
	{
		std::lock_guard lock(opMutex);
		++inFlightOps;
	}

	void EndOp() noexcept
	{
		AudioPlaybackConnection toClose{ nullptr };
		winrt::event_token tok{};
		{
			std::lock_guard lock(opMutex);
			if (inFlightOps > 0)
				--inFlightOps;
			if (inFlightOps == 0 && closeRequested && connection)
			{
				toClose = std::move(connection);
				connection = nullptr;
				tok = stateChangedToken;
				stateChangedToken = {};
			}
		}
		CloseNow(toClose, tok);
	}

	void RequestClose() noexcept
	{
		AudioPlaybackConnection toClose{ nullptr };
		winrt::event_token tok{};
		{
			std::lock_guard lock(opMutex);
			closeRequested = true;
			// Only close/revoke immediately when no StartAsync/OpenAsync is in flight.
			// When inFlightOps > 0, EndOp() will perform both token revocation and Close()
			// after the WinRT worker finishes, avoiding concurrent calls into Windows.Media.Devices.dll.
			if (inFlightOps == 0 && connection)
			{
				toClose = std::move(connection);
				connection = nullptr;
				tok = stateChangedToken;
				stateChangedToken = {};
			}
		}

		// Wake any coroutine waiting on startDoneEvent or openedEvent so disconnect/shutdown never stalls.
		SignalStartDone();
		SignalOpened();
		CloseNow(toClose, tok);
	}

	AudioPlaybackConnection GetConnection()
	{
		std::lock_guard lock(opMutex);
		return closeRequested ? AudioPlaybackConnection{ nullptr } : connection;
	}

	static void CloseNow(AudioPlaybackConnection& conn, winrt::event_token tok) noexcept
	{
		if (!conn)
			return;
		try
		{
			if (tok.value != 0)
				conn.StateChanged(tok);
		}
		catch (...)
		{
		}
		try
		{
			conn.Close();
		}
		catch (...)
		{
		}
		conn = nullptr;
	}
};

struct ActiveConnection
{
	DeviceInformation device{ nullptr };
	std::shared_ptr<ConnectionSlot> slot;
	uint64_t generation = 0;
	uint64_t btAddress = 0;
	ConnectionPhase phase = ConnectionPhase::Connecting;
	bool started = false;
	std::wstring displayName;
};

struct ReconcileEntry
{
	std::wstring deviceId;
	uint64_t generation = 0;
	uint64_t btAddress = 0;
	std::shared_ptr<ConnectionSlot> slot;
	DeviceInformation device{ nullptr };
	ConnectionPhase phase = ConnectionPhase::Standby;
};

struct RemoveResult
{
	bool removed = false;
	ConnectionPhase previousPhase = ConnectionPhase::Standby;
};

// Thread-safe owner for all AudioPlaybackConnection state (Standby / Connecting / Connected).
// Invariant: NEVER invoke WinRT/Win32 callbacks (Close, PostMessage) while holding m_mutex;
// UI updates (DevicePopup, SettingsWindow, tray icon) are synchronized strictly on the STA main thread.
class ConnectionManager
{
public:
	bool TryBeginConnect(const std::wstring& deviceId)
	{
		std::lock_guard lock(m_mutex);
		if (m_shuttingDown)
			return false;
		const auto it = m_connections.find(deviceId);
		if (it != m_connections.end() && it->second.phase != ConnectionPhase::Standby)
			return false;
		if (m_connecting.find(deviceId) != m_connecting.end())
			return false;
		m_connecting.insert(deviceId);
		return true;
	}

	void EndConnectAttempt(const std::wstring& deviceId)
	{
		std::lock_guard lock(m_mutex);
		m_connecting.erase(deviceId);
	}

	bool TryBeginStandbyArm(const std::wstring& deviceId, size_t maxStandby)
	{
		std::lock_guard lock(m_mutex);
		if (m_shuttingDown)
			return false;
		if (m_connections.find(deviceId) != m_connections.end())
			return false;
		if (m_connecting.find(deviceId) != m_connecting.end())
			return false;
		if (m_armingStandby.find(deviceId) != m_armingStandby.end())
			return false;

		size_t standbyCount = m_armingStandby.size();
		for (const auto& [id, entry] : m_connections)
		{
			if (entry.phase == ConnectionPhase::Standby)
				++standbyCount;
		}
		if (standbyCount >= maxStandby)
			return false;

		m_armingStandby.insert(deviceId);
		return true;
	}

	void EndStandbyArm(const std::wstring& deviceId)
	{
		std::lock_guard lock(m_mutex);
		m_armingStandby.erase(deviceId);
	}

	bool TryBeginVerify(const std::wstring& deviceId)
	{
		std::lock_guard lock(m_mutex);
		if (m_shuttingDown)
			return false;
		return m_verifying.insert(deviceId).second;
	}

	void EndVerify(const std::wstring& deviceId)
	{
		std::lock_guard lock(m_mutex);
		m_verifying.erase(deviceId);
	}

	bool IsConnectedOrConnecting(const std::wstring& deviceId) const
	{
		std::lock_guard lock(m_mutex);
		if (m_connecting.find(deviceId) != m_connecting.end())
			return true;
		const auto it = m_connections.find(deviceId);
		return it != m_connections.end() && it->second.phase != ConnectionPhase::Standby;
	}

	// Checks only the live connection map (not m_connecting) so UI status reflects
	// connect failures and mid-connect disconnects immediately without waiting for
	// an in-flight WinRT async operation to unwind.
	bool IsConnectingInMap(const std::wstring& deviceId) const
	{
		std::lock_guard lock(m_mutex);
		const auto it = m_connections.find(deviceId);
		return it != m_connections.end() && it->second.phase == ConnectionPhase::Connecting;
	}

	bool IsConnected(const std::wstring& deviceId) const
	{
		std::lock_guard lock(m_mutex);
		const auto it = m_connections.find(deviceId);
		return it != m_connections.end() && it->second.phase == ConnectionPhase::Connected;
	}

	bool IsStandby(const std::wstring& deviceId) const
	{
		std::lock_guard lock(m_mutex);
		const auto it = m_connections.find(deviceId);
		return it != m_connections.end() && it->second.phase == ConnectionPhase::Standby;
	}

	bool HasAnyConnectingAttempt() const
	{
		std::lock_guard lock(m_mutex);
		if (!m_connecting.empty())
			return true;
		for (const auto& [id, entry] : m_connections)
		{
			if (entry.phase == ConnectionPhase::Connecting)
				return true;
		}
		return false;
	}

	bool HasAnyEntry(const std::wstring& deviceId) const
	{
		std::lock_guard lock(m_mutex);
		return m_connections.find(deviceId) != m_connections.end() ||
			m_connecting.find(deviceId) != m_connecting.end() ||
			m_armingStandby.find(deviceId) != m_armingStandby.end();
	}

	uint64_t AllocateGeneration()
	{
		std::lock_guard lock(m_mutex);
		return m_nextGeneration++;
	}

	// Promotes an existing Standby connection (whether StartAsync finished or is still running)
	// to Connecting so caller can await slot->startDoneEvent (never double-awaiting IAsyncAction)
	// and then call OpenAsync().
	bool TryPromoteStandbyToConnecting(
		const std::wstring& deviceId,
		const DeviceInformation& device,
		std::shared_ptr<ConnectionSlot>& outSlot,
		bool& outAlreadyStarted,
		uint64_t& outGen)
	{
		std::lock_guard lock(m_mutex);
		if (m_shuttingDown)
			return false;
		auto it = m_connections.find(deviceId);
		if (it == m_connections.end() || it->second.phase != ConnectionPhase::Standby || !it->second.slot)
			return false;

		it->second.phase = ConnectionPhase::Connecting;
		if (device)
		{
			it->second.device = device;
			it->second.displayName = std::wstring(device.Name());
		}
		outSlot = it->second.slot;
		outAlreadyStarted = it->second.started;
		outGen = it->second.generation;
		return true;
	}

	bool RegisterConnection(
		const std::wstring& deviceId,
		uint64_t gen,
		uint64_t btAddress,
		ConnectionPhase phase,
		const DeviceInformation& device,
		const std::shared_ptr<ConnectionSlot>& slot,
		ActiveConnection& outReplaced)
	{
		std::lock_guard lock(m_mutex);
		if (m_shuttingDown)
			return false;
		if (phase == ConnectionPhase::Standby && m_connecting.find(deviceId) != m_connecting.end())
			return false;

		auto it = m_connections.find(deviceId);
		if (it != m_connections.end())
		{
			if (phase == ConnectionPhase::Connecting && it->second.phase == ConnectionPhase::Standby)
			{
				outReplaced = std::move(it->second);
				m_connections.erase(it);
			}
			else
			{
				return false;
			}
		}

		ActiveConnection entry;
		entry.device = device;
		entry.slot = slot;
		entry.generation = gen;
		entry.btAddress = btAddress;
		entry.phase = phase;
		entry.started = false;
		entry.displayName = device ? std::wstring(device.Name()) : deviceId;
		m_connections.emplace(deviceId, std::move(entry));
		return true;
	}

	bool MarkStarted(const std::wstring& deviceId, uint64_t expectedGen)
	{
		std::lock_guard lock(m_mutex);
		if (m_shuttingDown)
			return false;
		auto it = m_connections.find(deviceId);
		if (it == m_connections.end() || it->second.generation != expectedGen)
			return false;
		it->second.started = true;
		return true;
	}

	bool MarkConnected(const std::wstring& deviceId, uint64_t expectedGen, DeviceInformation* outDevice = nullptr, bool standbyOnly = false)
	{
		std::lock_guard lock(m_mutex);
		if (m_shuttingDown)
			return false;

		auto it = m_connections.find(deviceId);
		if (it == m_connections.end() || it->second.generation != expectedGen)
			return false;

		if (it->second.phase == ConnectionPhase::Connected)
			return false;
		if (standbyOnly && it->second.phase != ConnectionPhase::Standby)
			return false;

		it->second.phase = ConnectionPhase::Connected;
		it->second.started = true;
		if (outDevice)
			*outDevice = it->second.device;
		return true;
	}

	std::vector<ReconcileEntry> SnapshotAllEntries() const
	{
		std::lock_guard lock(m_mutex);
		std::vector<ReconcileEntry> out;
		out.reserve(m_connections.size());
		for (const auto& [id, entry] : m_connections)
		{
			out.push_back({ id, entry.generation, entry.btAddress, entry.slot, entry.device, entry.phase });
		}
		return out;
	}

	bool LookupConnection(const std::wstring& deviceId, uint64_t expectedGen, std::shared_ptr<ConnectionSlot>& outSlot, uint64_t& outBtAddr, ConnectionPhase& outPhase) const
	{
		std::lock_guard lock(m_mutex);
		const auto it = m_connections.find(deviceId);
		if (it == m_connections.end() || it->second.generation != expectedGen)
			return false;
		outSlot = it->second.slot;
		outBtAddr = it->second.btAddress;
		outPhase = it->second.phase;
		return true;
	}

	RemoveResult RemoveAndClose(
		const std::wstring& deviceId,
		uint64_t expectedGen)
	{
		ActiveConnection removed;
		RemoveResult res{};
		{
			std::lock_guard lock(m_mutex);
			auto it = m_connections.find(deviceId);
			if (it == m_connections.end())
				return res;
			if (expectedGen != 0 && it->second.generation != expectedGen)
				return res;

			res.removed = true;
			res.previousPhase = it->second.phase;
			removed = std::move(it->second);
			m_connections.erase(it);
		}

		CloseEntryUnlocked(removed);
		return res;
	}

	void CloseAllStandby()
	{
		std::vector<ActiveConnection> toClose;
		{
			std::lock_guard lock(m_mutex);
			for (auto it = m_connections.begin(); it != m_connections.end(); )
			{
				if (it->second.phase == ConnectionPhase::Standby)
				{
					toClose.push_back(std::move(it->second));
					it = m_connections.erase(it);
				}
				else
				{
					++it;
				}
			}
		}

		for (auto& entry : toClose)
		{
			CloseEntryUnlocked(entry);
		}
	}

	bool DisconnectAllActive(bool closeStandby = false, std::vector<std::wstring>* outDisconnectedIds = nullptr)
	{
		std::vector<ActiveConnection> toClose;
		bool hadActive = false;
		{
			std::lock_guard lock(m_mutex);
			for (auto it = m_connections.begin(); it != m_connections.end(); )
			{
				const bool isActive = (it->second.phase != ConnectionPhase::Standby);
				if (isActive || closeStandby)
				{
					if (isActive)
					{
						hadActive = true;
						if (outDisconnectedIds)
							outDisconnectedIds->push_back(it->first);
					}
					toClose.push_back(std::move(it->second));
					it = m_connections.erase(it);
				}
				else
				{
					++it;
				}
			}
		}

		for (auto& entry : toClose)
		{
			CloseEntryUnlocked(entry);
		}
		return hadActive;
	}

	std::vector<std::wstring> ResetConnected()
	{
		std::vector<std::wstring> resetIds;
		std::vector<ActiveConnection> toClose;
		{
			std::lock_guard lock(m_mutex);
			for (auto it = m_connections.begin(); it != m_connections.end(); )
			{
				if (it->second.phase == ConnectionPhase::Connected)
				{
					resetIds.push_back(it->first);
					toClose.push_back(std::move(it->second));
					it = m_connections.erase(it);
				}
				else
				{
					++it;
				}
			}
		}

		for (auto& entry : toClose)
		{
			CloseEntryUnlocked(entry);
		}
		return resetIds;
	}

	std::vector<std::wstring> ShutdownAndCloseAll()
	{
		std::vector<std::wstring> connectedIds;
		std::unordered_map<std::wstring, ActiveConnection> snapshot;
		{
			std::lock_guard lock(m_mutex);
			m_shuttingDown = true;
			connectedIds.reserve(m_connections.size());
			for (const auto& [id, entry] : m_connections)
			{
				if (entry.phase == ConnectionPhase::Connected)
					connectedIds.push_back(id);
			}
			snapshot.swap(m_connections);
			m_connecting.clear();
			m_armingStandby.clear();
			m_verifying.clear();
		}

		for (auto& [id, entry] : snapshot)
		{
			CloseEntryUnlocked(entry);
		}
		return connectedIds;
	}

	std::vector<std::wstring> SnapshotConnectedIds() const
	{
		std::lock_guard lock(m_mutex);
		std::vector<std::wstring> ids;
		ids.reserve(m_connections.size());
		for (const auto& [id, entry] : m_connections)
		{
			if (entry.phase == ConnectionPhase::Connected)
				ids.push_back(id);
		}
		return ids;
	}

	std::vector<std::wstring> SnapshotConnectedNames() const
	{
		std::lock_guard lock(m_mutex);
		std::vector<std::wstring> names;
		names.reserve(m_connections.size());
		for (const auto& [id, entry] : m_connections)
		{
			if (entry.phase == ConnectionPhase::Connected)
				names.push_back(entry.displayName.empty() ? id : entry.displayName);
		}
		return names;
	}

	size_t ConnectedCount() const
	{
		std::lock_guard lock(m_mutex);
		size_t count = 0;
		for (const auto& [id, entry] : m_connections)
		{
			if (entry.phase == ConnectionPhase::Connected)
				++count;
		}
		return count;
	}

	size_t ConnectingCount() const
	{
		std::lock_guard lock(m_mutex);
		size_t count = 0;
		for (const auto& [id, entry] : m_connections)
		{
			if (entry.phase == ConnectionPhase::Connecting)
				++count;
		}
		return count;
	}

	size_t ConnectedOrConnectingCount() const
	{
		std::lock_guard lock(m_mutex);
		size_t count = 0;
		for (const auto& [id, entry] : m_connections)
		{
			if (entry.phase != ConnectionPhase::Standby)
				++count;
		}
		return count;
	}

	size_t StandbyCount() const
	{
		std::lock_guard lock(m_mutex);
		size_t count = 0;
		for (const auto& [id, entry] : m_connections)
		{
			if (entry.phase == ConnectionPhase::Standby)
				++count;
		}
		return count;
	}

	bool IsShuttingDown() const
	{
		std::lock_guard lock(m_mutex);
		return m_shuttingDown;
	}

	static void CloseEntryUnlocked(ActiveConnection& entry) noexcept
	{
		if (entry.slot)
		{
			entry.slot->RequestClose();
			entry.slot.reset();
		}
	}

private:
	mutable std::mutex m_mutex;
	std::unordered_map<std::wstring, ActiveConnection> m_connections;
	std::unordered_set<std::wstring> m_connecting;
	std::unordered_set<std::wstring> m_armingStandby;
	std::unordered_set<std::wstring> m_verifying;
	uint64_t m_nextGeneration = 1;
	bool m_shuttingDown = false;
};

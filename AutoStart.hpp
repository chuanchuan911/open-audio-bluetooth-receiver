#pragma once

// Per-user autostart through HKCU\...\Run. No admin rights, no scheduled task, no service.
constexpr auto RUN_KEY_PATH = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr auto STARTUP_APPROVED_RUN_PATH = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";
constexpr auto RUN_VALUE_NAME = L"OpenAudioBluetoothReceiver";

// Windows Task Manager / Settings stores per-entry enable/disable overrides in
// HKCU\...\Explorer\StartupApproved\Run (first byte odd = disabled, even = enabled).
// If disabled there, Windows silently skips HKCU\...\Run at boot even when the Run entry exists.
inline bool IsStartupApprovedDisabled() noexcept
{
	BYTE data[12]{};
	DWORD size = sizeof(data);
	DWORD type = 0;
	const auto status = RegGetValueW(
		HKEY_CURRENT_USER,
		STARTUP_APPROVED_RUN_PATH,
		RUN_VALUE_NAME,
		RRF_RT_REG_BINARY,
		&type,
		data,
		&size);
	return status == ERROR_SUCCESS && size > 0 && (data[0] & 0x01) != 0;
}

inline void EnsureStartupApprovedEnabled() noexcept
{
	if (!IsStartupApprovedDisabled())
		return;

	// Re-enable in StartupApproved (standard enabled marker: 02 followed by 11 zero bytes).
	constexpr BYTE enabledBytes[12] = { 0x02 };
	RegSetKeyValueW(
		HKEY_CURRENT_USER,
		STARTUP_APPROVED_RUN_PATH,
		RUN_VALUE_NAME,
		REG_BINARY,
		enabledBytes,
		sizeof(enabledBytes));
}

inline std::wstring GetAutoStartCommand()
{
	return L"\"" + GetModuleFsPath(g_hInst).wstring() + L"\"";
}

// Reads the Run value; returns false when it is absent.
inline bool ReadAutoStartValue(std::wstring& value)
{
	DWORD size = 0;
	auto status = RegGetValueW(HKEY_CURRENT_USER, RUN_KEY_PATH, RUN_VALUE_NAME, RRF_RT_REG_SZ, nullptr, nullptr, &size);
	if (status != ERROR_SUCCESS || size < sizeof(wchar_t))
		return false;

	std::wstring buffer(size / sizeof(wchar_t), L'\0');
	status = RegGetValueW(HKEY_CURRENT_USER, RUN_KEY_PATH, RUN_VALUE_NAME, RRF_RT_REG_SZ, nullptr, buffer.data(), &size);
	if (status != ERROR_SUCCESS)
		return false;

	buffer.resize(wcsnlen(buffer.c_str(), buffer.size()));
	value = std::move(buffer);
	return !value.empty();
}

// True only when the Run value points at this executable's current path.
inline bool IsAutoStartRegistered()
{
	std::wstring value;
	if (!ReadAutoStartValue(value))
		return false;

	const auto expected = GetAutoStartCommand();
	return CompareStringOrdinal(value.c_str(), -1, expected.c_str(), -1, TRUE) == CSTR_EQUAL;
}

inline bool SetAutoStart(bool enable) noexcept
{
	try
	{
		if (!enable)
		{
			const auto status = RegDeleteKeyValueW(HKEY_CURRENT_USER, RUN_KEY_PATH, RUN_VALUE_NAME);
			return status == ERROR_SUCCESS || status == ERROR_FILE_NOT_FOUND;
		}

		const auto command = GetAutoStartCommand();
		const auto status = RegSetKeyValueW(HKEY_CURRENT_USER, RUN_KEY_PATH, RUN_VALUE_NAME, REG_SZ,
			command.c_str(), static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
		if (status != ERROR_SUCCESS)
			return false;

		EnsureStartupApprovedEnabled();
		return true;
	}
	catch (...)
	{
		LOG_CAUGHT_EXCEPTION();
		return false;
	}
}

// Keeps the Run entry in sync with the stored preference and the current exe location.
// Respects explicit Task Manager / Windows Settings disable overrides in StartupApproved\Run;
// only explicit user opt-in via SetAutoStart(true) clears a previous StartupApproved disable.
inline void SyncAutoStart() noexcept
{
	try
	{
		std::wstring value;
		if (ReadAutoStartValue(value))
		{
			if (IsStartupApprovedDisabled())
			{
				// User explicitly disabled startup in Task Manager / Windows Settings: honor it.
				g_autoStart = false;
				return;
			}
			if (!g_autoStart)
			{
				// The user (or an installer) created the entry by hand: honour it.
				g_autoStart = true;
			}
			// Repair a stale path (for example if the executable moved) even after adoption.
			const auto expected = GetAutoStartCommand();
			if (CompareStringOrdinal(value.c_str(), -1, expected.c_str(), -1, TRUE) != CSTR_EQUAL)
			{
				SetAutoStart(true);
			}
			return;
		}

		if (g_autoStart)
			SetAutoStart(true);
	}
	catch (...)
	{
		LOG_CAUGHT_EXCEPTION();
	}
}

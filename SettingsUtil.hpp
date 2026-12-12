#pragma once

constexpr auto CONFIG_NAME = L"config.json";
constexpr auto APP_DIR_NAME = L"OpenAudioBluetoothReceiver";
constexpr auto LEGACY_CONFIG_NAME = L"AudioPlaybackConnector.json";
constexpr auto LEGACY_APP_DIR_NAME = L"AudioPlaybackConnector";
constexpr auto BUFFER_SIZE = 4096;
// Hardening limits: bound every quantity that the settings file can influence so a
// malformed or hostile file cannot exhaust memory or flood the reconnect path.
constexpr size_t MAX_CONFIG_BYTES = 64 * 1024;
constexpr size_t MAX_LAST_DEVICES = 16;
constexpr size_t MAX_DEVICE_ID_LENGTH = 512;

inline void DefaultSettings()
{
	g_reconnect = false;
	g_autoStart = false;
	g_incomingMode = true;
	g_autoReconnectOnDrop = true;
	g_language = L"auto";
	g_savedLastDevices.clear();
}

// Per-user configuration directory: %LOCALAPPDATA%\OpenAudioBluetoothReceiver.
inline std::filesystem::path GetConfigDirectory()
{
	wil::unique_cotaskmem_string rawPath;
	THROW_IF_FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_CREATE, nullptr, &rawPath));

	std::filesystem::path directory = std::filesystem::path(rawPath.get()) / APP_DIR_NAME;
	std::error_code ec;
	std::filesystem::create_directories(directory, ec);
	return directory;
}

inline std::filesystem::path GetConfigPath()
{
	return GetConfigDirectory() / CONFIG_NAME;
}

// One-time non-destructive migration from legacy AudioPlaybackConnector config
// (either %LOCALAPPDATA%\AudioPlaybackConnector or portable exe directory).
inline void MigrateLegacySettings(const std::filesystem::path& configPath)
{
	try
	{
		std::error_code ec;
		if (std::filesystem::exists(configPath, ec))
			return;

		// 1) Check legacy %LOCALAPPDATA%\AudioPlaybackConnector\AudioPlaybackConnector.json
		wil::unique_cotaskmem_string rawPath;
		if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &rawPath)))
		{
			const auto legacyLocal = std::filesystem::path(rawPath.get()) / LEGACY_APP_DIR_NAME / LEGACY_CONFIG_NAME;
			if (std::filesystem::exists(legacyLocal, ec))
			{
				std::filesystem::copy_file(legacyLocal, configPath, std::filesystem::copy_options::none, ec);
				if (!ec)
					return;
			}
		}

		// 2) Check portable legacy file next to executable
		auto legacyPortable = GetModuleFsPath(g_hInst).remove_filename() / LEGACY_CONFIG_NAME;
		if (!std::filesystem::exists(legacyPortable, ec))
			return;

		std::filesystem::copy_file(legacyPortable, configPath, std::filesystem::copy_options::none, ec);
	}
	CATCH_LOG();
}

inline void LoadSettingsFromPath(const std::filesystem::path& configPath)
{
	try
	{
		DefaultSettings();

		wil::unique_hfile hFile(CreateFileW(configPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
		if (!hFile)
		{
			const DWORD err = GetLastError();
			if (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND)
				LOG_WIN32(err);
			return;
		}

		std::string content;
		while (true)
		{
			const size_t size = content.size();
			// Hardening: refuse a configuration file larger than MAX_CONFIG_BYTES.
			THROW_HR_IF(E_INVALIDARG, size >= MAX_CONFIG_BYTES);
			content.resize(size + BUFFER_SIZE);
			DWORD read = 0;
			THROW_IF_WIN32_BOOL_FALSE(ReadFile(hFile.get(), content.data() + size, BUFFER_SIZE, &read, nullptr));
			content.resize(size + read);
			if (read == 0)
				break;
		}

		const std::wstring utf16 = Utf8ToUtf16(content);
		const auto jsonObj = JsonObject::Parse(utf16);

		if (jsonObj.HasKey(L"reconnect"))
		{
			const auto val = jsonObj.Lookup(L"reconnect");
			if (val.ValueType() == JsonValueType::Boolean)
				g_reconnect = val.GetBoolean();
		}

		if (jsonObj.HasKey(L"autoStart"))
		{
			const auto val = jsonObj.Lookup(L"autoStart");
			if (val.ValueType() == JsonValueType::Boolean)
				g_autoStart = val.GetBoolean();
		}

		if (jsonObj.HasKey(L"incomingMode"))
		{
			const auto val = jsonObj.Lookup(L"incomingMode");
			if (val.ValueType() == JsonValueType::Boolean)
				g_incomingMode = val.GetBoolean();
		}

		if (jsonObj.HasKey(L"autoReconnectOnDrop"))
		{
			const auto val = jsonObj.Lookup(L"autoReconnectOnDrop");
			if (val.ValueType() == JsonValueType::Boolean)
				g_autoReconnectOnDrop = val.GetBoolean();
		}

		if (jsonObj.HasKey(L"language"))
		{
			const auto val = jsonObj.Lookup(L"language");
			if (val.ValueType() == JsonValueType::String)
			{
				std::wstring lang(val.GetString());
				if (IsSupportedLanguageCode(lang))
					g_language = std::move(lang);
			}
		}

		if (jsonObj.HasKey(L"lastDevices"))
		{
			const auto val = jsonObj.Lookup(L"lastDevices");
			if (val.ValueType() == JsonValueType::Array)
			{
				const auto lastDevices = val.GetArray();
				g_savedLastDevices.reserve(std::min<size_t>(lastDevices.Size(), MAX_LAST_DEVICES));
				std::unordered_set<std::wstring> seen;
				for (const auto& item : lastDevices)
				{
					if (g_savedLastDevices.size() >= MAX_LAST_DEVICES)
						break;

					if (item.ValueType() == JsonValueType::String)
					{
						std::wstring id(item.GetString());
						if (!id.empty() && id.size() <= MAX_DEVICE_ID_LENGTH && seen.insert(id).second)
							g_savedLastDevices.push_back(std::move(id));
					}
				}
			}
		}
	}
	CATCH_LOG();
}

inline void LoadSettings()
{
	try
	{
		const auto configPath = GetConfigPath();
		MigrateLegacySettings(configPath);
		LoadSettingsFromPath(configPath);
	}
	CATCH_LOG();
}

inline bool SaveSettingsToPath(const std::filesystem::path& configPath, const std::vector<std::wstring>& deviceIds)
{
	try
	{
		JsonObject jsonObj;
		jsonObj.Insert(L"reconnect", JsonValue::CreateBooleanValue(g_reconnect));
		jsonObj.Insert(L"autoStart", JsonValue::CreateBooleanValue(g_autoStart));
		jsonObj.Insert(L"incomingMode", JsonValue::CreateBooleanValue(g_incomingMode));
		jsonObj.Insert(L"autoReconnectOnDrop", JsonValue::CreateBooleanValue(g_autoReconnectOnDrop));
		jsonObj.Insert(L"language", JsonValue::CreateStringValue(g_language.empty() ? L"auto" : g_language));

		JsonArray lastDevices;
		std::unordered_set<std::wstring> seen;
		for (const auto& id : deviceIds)
		{
			if (lastDevices.Size() >= MAX_LAST_DEVICES)
				break;
			if (!id.empty() && id.size() <= MAX_DEVICE_ID_LENGTH && seen.insert(id).second)
				lastDevices.Append(JsonValue::CreateStringValue(id));
		}
		jsonObj.Insert(L"lastDevices", lastDevices);

		auto tempPath = configPath;
		tempPath += L".tmp";

		const auto utf8 = Utf16ToUtf8(jsonObj.Stringify());
		{
			wil::unique_hfile hFile(CreateFileW(tempPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
			THROW_LAST_ERROR_IF(!hFile);

			DWORD written = 0;
			THROW_IF_WIN32_BOOL_FALSE(WriteFile(hFile.get(), utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr));
			THROW_HR_IF(E_FAIL, written != utf8.size());
			THROW_IF_WIN32_BOOL_FALSE(FlushFileBuffers(hFile.get()));
		}

		if (!MoveFileExW(tempPath.c_str(), configPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
		{
			const auto error = GetLastError();
			DeleteFileW(tempPath.c_str());
			THROW_WIN32(error);
		}
		return true;
	}
	CATCH_LOG();
	return false;
}

inline bool SaveSettingsTo(const std::vector<std::wstring>& deviceIds)
{
	try
	{
		return SaveSettingsToPath(GetConfigPath(), deviceIds);
	}
	CATCH_LOG();
	return false;
}

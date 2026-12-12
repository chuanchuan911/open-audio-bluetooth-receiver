#pragma once

enum class PreferredAppMode : int
{
	Default = 0,
	AllowDark = 1,
	ForceDark = 2,
	ForceLight = 3,
	Max = 4
};

inline bool ReadPersonalizeDword(const wchar_t* valueName, DWORD defaultValue) noexcept
{
	DWORD value = defaultValue;
	DWORD cbValue = sizeof(value);
	const auto status = RegGetValueW(
		HKEY_CURRENT_USER,
		LR"(Software\Microsoft\Windows\CurrentVersion\Themes\Personalize)",
		valueName,
		RRF_RT_REG_DWORD,
		nullptr,
		&value,
		&cbValue);
	if (status != ERROR_SUCCESS)
		return defaultValue != 0;
	return value != 0;
}

inline bool IsSystemLightTheme() noexcept
{
	return ReadPersonalizeDword(L"SystemUsesLightTheme", 0);
}

inline bool IsAppDarkMode() noexcept
{
	return !ReadPersonalizeDword(L"AppsUseLightTheme", 1);
}

inline void InitDarkModeSupport() noexcept
{
	HMODULE hUxTheme = GetModuleHandleW(L"uxtheme.dll");
	if (!hUxTheme)
		hUxTheme = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
	if (!hUxTheme)
		return;

	using fnSetPreferredAppMode = PreferredAppMode(WINAPI*)(PreferredAppMode);
	using fnFlushMenuThemes = void(WINAPI*)();

	auto setPreferredAppMode = reinterpret_cast<fnSetPreferredAppMode>(GetProcAddress(hUxTheme, MAKEINTRESOURCEA(135)));
	if (setPreferredAppMode)
		setPreferredAppMode(PreferredAppMode::AllowDark);

	auto flushMenuThemes = reinterpret_cast<fnFlushMenuThemes>(GetProcAddress(hUxTheme, MAKEINTRESOURCEA(136)));
	if (flushMenuThemes)
		flushMenuThemes();
}

inline void RefreshMenuThemes() noexcept
{
	HMODULE hUxTheme = GetModuleHandleW(L"uxtheme.dll");
	if (!hUxTheme)
		return;

	using fnFlushMenuThemes = void(WINAPI*)();
	auto flushMenuThemes = reinterpret_cast<fnFlushMenuThemes>(GetProcAddress(hUxTheme, MAKEINTRESOURCEA(136)));
	if (flushMenuThemes)
		flushMenuThemes();
}

inline void ApplyWindowDarkMode(HWND hwnd, bool dark) noexcept
{
	if (!hwnd)
		return;

	const BOOL useDark = dark ? TRUE : FALSE;
	// DWMWA_USE_IMMERSIVE_DARK_MODE = 20 (Win10 20H1+/Win11); fallback 19 for older Win10 1903/1909.
	constexpr DWORD kDwmwaImmersiveDarkMode = 20;
	constexpr DWORD kDwmwaImmersiveDarkModeLegacy = 19;
	if (FAILED(DwmSetWindowAttribute(hwnd, kDwmwaImmersiveDarkMode, &useDark, sizeof(useDark))))
	{
		DwmSetWindowAttribute(hwnd, kDwmwaImmersiveDarkModeLegacy, &useDark, sizeof(useDark));
	}
}

inline int ScaleDpi(int px, UINT dpi) noexcept
{
	return MulDiv(px, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI);
}

inline UINT GetDpiForPointSafe(POINT pt, HWND fallbackHwnd) noexcept
{
	HMONITOR hMon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
	if (hMon)
	{
		// Dynamically call GetDpiForMonitor from shcore.dll so we don't need shcore.lib.
		HMODULE hShcore = GetModuleHandleW(L"shcore.dll");
		if (!hShcore)
			hShcore = LoadLibraryExW(L"shcore.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
		if (hShcore)
		{
			using fnGetDpiForMonitor = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
			auto getDpiForMonitor = reinterpret_cast<fnGetDpiForMonitor>(GetProcAddress(hShcore, "GetDpiForMonitor"));
			if (getDpiForMonitor)
			{
				UINT dpiX = USER_DEFAULT_SCREEN_DPI, dpiY = USER_DEFAULT_SCREEN_DPI;
				if (SUCCEEDED(getDpiForMonitor(hMon, 0 /*MDT_EFFECTIVE_DPI*/, &dpiX, &dpiY)) && dpiX > 0)
					return dpiX;
			}
		}
	}

	if (fallbackHwnd)
	{
		const UINT dpi = GetDpiForWindow(fallbackHwnd);
		if (dpi > 0)
			return dpi;
	}
	return USER_DEFAULT_SCREEN_DPI;
}

inline wil::unique_hfont CreateUIFontForDpi(UINT dpi, bool bold = false) noexcept
{
	NONCLIENTMETRICSW ncm = { .cbSize = sizeof(ncm) };
	if (SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0, dpi))
	{
		LOGFONTW lf = ncm.lfMessageFont;
		if (bold)
			lf.lfWeight = FW_SEMIBOLD;
		wil::unique_hfont font(CreateFontIndirectW(&lf));
		if (font)
			return font;
	}

	LOGFONTW fallback{};
	fallback.lfHeight = -ScaleDpi(14, dpi);
	fallback.lfWeight = bold ? FW_SEMIBOLD : FW_NORMAL;
	fallback.lfCharSet = DEFAULT_CHARSET;
	wcscpy_s(fallback.lfFaceName, L"Segoe UI");
	return wil::unique_hfont(CreateFontIndirectW(&fallback));
}

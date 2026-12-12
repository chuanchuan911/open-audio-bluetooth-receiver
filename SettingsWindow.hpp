#pragma once

// Native Win32 DPI-aware, Light/Dark-mode-aware Settings window.
namespace SettingsUI
{
	constexpr wchar_t kSettingsWindowClass[] = L"OpenAudioBluetoothReceiverSettings";

	constexpr int IDC_STATUS_HEADER = 1001;
	constexpr int IDC_STATUS_TEXT = 1002;
	constexpr int IDC_BTN_SELECT_DEVICE = 1003;
	constexpr int IDC_BTN_RESET_AUDIO = 1004;
	constexpr int IDC_BTN_DISCONNECT_ALL = 1005;
	constexpr int IDC_CHK_AUTOSTART = 1006;
	constexpr int IDC_LBL_AUTOSTART = 1007;
	constexpr int IDC_CHK_RECONNECT = 1008;
	constexpr int IDC_LBL_RECONNECT = 1009;
	constexpr int IDC_CHK_DROP_RECONNECT = 1010;
	constexpr int IDC_LBL_DROP_RECONNECT = 1011;
	constexpr int IDC_CHK_INCOMING = 1012;
	constexpr int IDC_LBL_INCOMING = 1013;
	constexpr int IDC_LBL_LANGUAGE = 1018;
	constexpr int IDC_CMB_LANGUAGE = 1019;
	constexpr int IDC_LBL_CONFIG = 1014;
	constexpr int IDC_EDIT_CONFIG_PATH = 1015;
	constexpr int IDC_BTN_OPEN_FOLDER = 1016;
	constexpr int IDC_BTN_CLOSE = 1017;

	constexpr int kClientWidthDip = 540;
	constexpr int kClientHeightDip = 414;

	struct Callbacks
	{
		std::vector<std::wstring>(*getConnectedNames)() = nullptr;
		size_t(*getConnectingCount)() = nullptr;
		size_t(*getStandbyCount)() = nullptr;
		void(*onSelectDevice)() = nullptr;
		void(*onResetAudio)() = nullptr;
		void(*onDisconnectAll)() = nullptr;
		bool(*onAutoStartChanged)(bool enabled) = nullptr;
		void(*onReconnectChanged)(bool enabled) = nullptr;
		void(*onDropReconnectChanged)(bool enabled) = nullptr;
		void(*onIncomingModeChanged)(bool enabled) = nullptr;
		void(*onLanguageChanged)(const std::wstring& langCode) = nullptr;
		void(*onOpenConfigFolder)(HWND owner) = nullptr;
	};

	struct WindowState
	{
		HWND hwnd = nullptr;
		HWND hStatusHeader = nullptr;
		HWND hStatusText = nullptr;
		HWND hBtnSelect = nullptr;
		HWND hBtnResetAudio = nullptr;
		HWND hBtnDisconnect = nullptr;
		HWND hChkAutoStart = nullptr;
		HWND hLblAutoStart = nullptr;
		HWND hChkReconnect = nullptr;
		HWND hLblReconnect = nullptr;
		HWND hChkDropReconnect = nullptr;
		HWND hLblDropReconnect = nullptr;
		HWND hChkIncoming = nullptr;
		HWND hLblIncoming = nullptr;
		HWND hLblLanguage = nullptr;
		HWND hCmbLanguage = nullptr;
		HWND hLblConfig = nullptr;
		HWND hEditConfigPath = nullptr;
		HWND hBtnOpenFolder = nullptr;
		HWND hBtnClose = nullptr;

		UINT dpi = USER_DEFAULT_SCREEN_DPI;
		bool darkMode = false;
		bool updatingControls = false;
		wil::unique_hfont fontNormal;
		wil::unique_hfont fontBold;
		wil::unique_hbrush brushBg;
		wil::unique_hbrush brushSurface;
		wil::unique_hbrush brushDivider;
		std::wstring lastConfigPathText;
		COLORREF colorBg = RGB(249, 249, 249);
		COLORREF colorSurface = RGB(255, 255, 255);
		COLORREF colorText = RGB(26, 26, 26);
		COLORREF colorMuted = RGB(96, 96, 96);
		COLORREF colorDivider = RGB(224, 224, 224);

		Callbacks callbacks{};
	};

	inline WindowState g_state;
	inline bool g_classRegistered = false;

	inline void RebuildThemeResources(WindowState& s) noexcept
	{
		s.darkMode = IsAppDarkMode();
		if (s.darkMode)
		{
			s.colorBg = RGB(32, 32, 32);
			s.colorSurface = RGB(45, 45, 45);
			s.colorText = RGB(243, 243, 243);
			s.colorMuted = RGB(180, 180, 180);
			s.colorDivider = RGB(64, 64, 64);
		}
		else
		{
			s.colorBg = RGB(249, 249, 249);
			s.colorSurface = RGB(255, 255, 255);
			s.colorText = RGB(26, 26, 26);
			s.colorMuted = RGB(96, 96, 96);
			s.colorDivider = RGB(224, 224, 224);
		}
		s.brushBg.reset(CreateSolidBrush(s.colorBg));
		s.brushSurface.reset(CreateSolidBrush(s.colorSurface));
		s.brushDivider.reset(CreateSolidBrush(s.colorDivider));

		if (s.hwnd)
		{
			ApplyWindowDarkMode(s.hwnd, s.darkMode);
			const wchar_t* themeName = s.darkMode ? L"DarkMode_Explorer" : L"Explorer";
			HWND themedControls[] = {
				s.hBtnSelect, s.hBtnResetAudio, s.hBtnDisconnect,
				s.hChkAutoStart, s.hChkReconnect, s.hChkDropReconnect, s.hChkIncoming,
				s.hEditConfigPath, s.hBtnOpenFolder, s.hBtnClose
			};
			for (HWND ctrl : themedControls)
			{
				if (ctrl)
					SetWindowTheme(ctrl, themeName, nullptr);
			}
			if (s.hCmbLanguage)
			{
				SetWindowTheme(s.hCmbLanguage, s.darkMode ? L"DarkMode_CFD" : L"CFD", nullptr);
			}
			RedrawWindow(s.hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME);
		}
	}

	inline void ApplyFonts(WindowState& s) noexcept
	{
		s.fontNormal = CreateUIFontForDpi(s.dpi, false);
		s.fontBold = CreateUIFontForDpi(s.dpi, true);

		if (s.hStatusHeader && s.fontBold)
			SendMessageW(s.hStatusHeader, WM_SETFONT, reinterpret_cast<WPARAM>(s.fontBold.get()), TRUE);

		HWND normalControls[] = {
			s.hStatusText, s.hBtnSelect, s.hBtnResetAudio, s.hBtnDisconnect,
			s.hChkAutoStart, s.hLblAutoStart,
			s.hChkReconnect, s.hLblReconnect,
			s.hChkDropReconnect, s.hLblDropReconnect,
			s.hChkIncoming, s.hLblIncoming,
			s.hLblLanguage, s.hCmbLanguage,
			s.hLblConfig, s.hEditConfigPath, s.hBtnOpenFolder, s.hBtnClose
		};
		for (HWND ctrl : normalControls)
		{
			if (ctrl && s.fontNormal)
				SendMessageW(ctrl, WM_SETFONT, reinterpret_cast<WPARAM>(s.fontNormal.get()), TRUE);
		}
	}

	inline void LayoutControls(WindowState& s) noexcept
	{
		const auto S = [&](int dip) { return ScaleDpi(dip, s.dpi); };

		const int margin = S(16);
		const int clientW = S(kClientWidthDip);
		const int contentW = clientW - margin * 2;

		MoveWindow(s.hStatusHeader, margin, S(14), contentW, S(20), TRUE);
		MoveWindow(s.hStatusText, margin, S(36), contentW, S(34), TRUE);

		const int btnGap = S(8);
		const int btnW = (contentW - btnGap * 2) / 3;
		MoveWindow(s.hBtnSelect, margin, S(76), btnW, S(28), TRUE);
		MoveWindow(s.hBtnResetAudio, margin + btnW + btnGap, S(76), btnW, S(28), TRUE);
		MoveWindow(s.hBtnDisconnect, margin + (btnW + btnGap) * 2, S(76), contentW - (btnW + btnGap) * 2, S(28), TRUE);

		// Divider 1 at y = 116
		const int checkSize = S(18);
		const int labelGap = S(6);
		const int labelX = margin + checkSize + labelGap;
		const int labelW = contentW - checkSize - labelGap;

		MoveWindow(s.hChkAutoStart, margin, S(130), checkSize, S(22), TRUE);
		MoveWindow(s.hLblAutoStart, labelX, S(130), labelW, S(22), TRUE);

		MoveWindow(s.hChkReconnect, margin, S(160), checkSize, S(22), TRUE);
		MoveWindow(s.hLblReconnect, labelX, S(160), labelW, S(22), TRUE);

		MoveWindow(s.hChkDropReconnect, margin, S(190), checkSize, S(22), TRUE);
		MoveWindow(s.hLblDropReconnect, labelX, S(190), labelW, S(22), TRUE);

		MoveWindow(s.hChkIncoming, margin, S(220), checkSize, S(22), TRUE);
		MoveWindow(s.hLblIncoming, labelX, S(220), labelW, S(22), TRUE);

		// Language selector row at y = 256
		const int langLblW = S(130);
		MoveWindow(s.hLblLanguage, margin, S(258), langLblW, S(24), TRUE);
		MoveWindow(s.hCmbLanguage, margin + langLblW + S(8), S(256), S(240), S(240), TRUE);

		// Divider 2 at y = 298
		MoveWindow(s.hLblConfig, margin, S(310), contentW, S(20), TRUE);
		MoveWindow(s.hEditConfigPath, margin, S(332), contentW, S(24), TRUE);

		const int closeW = S(96);
		MoveWindow(s.hBtnOpenFolder, margin, S(370), S(220), S(28), TRUE);
		MoveWindow(s.hBtnClose, clientW - margin - closeW, S(370), closeW, S(28), TRUE);
	}

	inline void PopulateLanguageCombo(WindowState& s) noexcept
	{
		if (!s.hCmbLanguage)
			return;
		s.updatingControls = true;
		SendMessageW(s.hCmbLanguage, CB_RESETCONTENT, 0, 0);
		int selectedIdx = 0;
		for (int i = 0; i < static_cast<int>(ARRAYSIZE(kSupportedLanguages)); ++i)
		{
			const auto& opt = kSupportedLanguages[i];
			const wchar_t* label = opt.nativeLabel ? opt.nativeLabel : _(L"Auto (System)");
			SendMessageW(s.hCmbLanguage, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label));
			if (g_language == opt.code)
				selectedIdx = i;
		}
		SendMessageW(s.hCmbLanguage, CB_SETCURSEL, static_cast<WPARAM>(selectedIdx), 0);
		s.updatingControls = false;
	}

	inline void RefreshContent() noexcept
	{
		try
		{
		WindowState& s = g_state;
		if (!s.hwnd)
			return;

		s.updatingControls = true;
		SendMessageW(s.hChkAutoStart, BM_SETCHECK, g_autoStart ? BST_CHECKED : BST_UNCHECKED, 0);
		SendMessageW(s.hChkReconnect, BM_SETCHECK, g_reconnect ? BST_CHECKED : BST_UNCHECKED, 0);
		SendMessageW(s.hChkDropReconnect, BM_SETCHECK, g_autoReconnectOnDrop ? BST_CHECKED : BST_UNCHECKED, 0);
		SendMessageW(s.hChkIncoming, BM_SETCHECK, g_incomingMode ? BST_CHECKED : BST_UNCHECKED, 0);
		s.updatingControls = false;

		std::vector<std::wstring> names;
		if (s.callbacks.getConnectedNames)
			names = s.callbacks.getConnectedNames();

		if (names.empty())
		{
			const size_t connectingCount = s.callbacks.getConnectingCount ? s.callbacks.getConnectingCount() : 0;
			const size_t standbyCount = s.callbacks.getStandbyCount ? s.callbacks.getStandbyCount() : 0;
			if (connectingCount > 0)
			{
				SetWindowTextW(s.hStatusText, _(L"Connecting"));
			}
			else if (g_incomingMode && standbyCount > 0)
			{
				wchar_t buf[256]{};
				swprintf_s(buf, _(L"Standby (ready for incoming connection, %zu paired)"), standbyCount);
				SetWindowTextW(s.hStatusText, buf);
			}
			else if (g_incomingMode)
			{
				SetWindowTextW(s.hStatusText, _(L"Standby (no paired Bluetooth audio device)"));
			}
			else
			{
				SetWindowTextW(s.hStatusText, _(L"No device connected"));
			}
			EnableWindow(s.hBtnResetAudio, FALSE);
			EnableWindow(s.hBtnDisconnect, connectingCount > 0 ? TRUE : FALSE);
		}
		else
		{
			std::wstring text = _(L"Connected");
			text += L": ";
			for (size_t i = 0; i < names.size(); ++i)
			{
				if (i > 0)
					text += L", ";
				text += names[i];
			}
			SetWindowTextW(s.hStatusText, text.c_str());
			EnableWindow(s.hBtnResetAudio, TRUE);
			EnableWindow(s.hBtnDisconnect, TRUE);
		}

		try
		{
			const auto cfgPath = GetConfigPath().wstring();
			if (cfgPath != s.lastConfigPathText)
			{
				s.lastConfigPathText = cfgPath;
				SetWindowTextW(s.hEditConfigPath, cfgPath.c_str());
			}
		}
		CATCH_LOG();
		}
		CATCH_LOG();
	}

	inline void ApplyLocalization() noexcept
	{
		try
		{
			WindowState& s = g_state;
			if (!s.hwnd || !IsWindow(s.hwnd))
				return;

			std::wstring title = _(L"Open Audio Bluetooth Receiver");
			title += L" - ";
			title += _(L"Settings");
			SetWindowTextW(s.hwnd, title.c_str());

			SetWindowTextW(s.hStatusHeader, _(L"Status"));
			SetWindowTextW(s.hBtnSelect, _(L"Select Device..."));
			SetWindowTextW(s.hBtnResetAudio, _(L"Reset Audio"));
			SetWindowTextW(s.hBtnDisconnect, _(L"Disconnect All"));
			SetWindowTextW(s.hLblAutoStart, _(L"Start with Windows"));
			SetWindowTextW(s.hLblReconnect, _(L"Reconnect on next start"));
			SetWindowTextW(s.hLblDropReconnect, _(L"Auto-reconnect on drop or wake"));
			SetWindowTextW(s.hLblIncoming, _(L"Allow incoming connections from phone (Standby)"));
			SetWindowTextW(s.hLblLanguage, _(L"Language"));
			SetWindowTextW(s.hLblConfig, _(L"Config file"));
			SetWindowTextW(s.hBtnOpenFolder, _(L"Open config folder"));
			SetWindowTextW(s.hBtnClose, _(L"Close"));

			PopulateLanguageCombo(s);
			RefreshContent();
			InvalidateRect(s.hwnd, nullptr, TRUE);
		}
		CATCH_LOG();
	}

	inline LRESULT CALLBACK SettingsWndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
	{
		try
		{
			WindowState& s = g_state;

		switch (message)
		{
		case WM_CREATE:
		{
			s.hwnd = hwnd;
			s.dpi = GetDpiForWindow(hwnd);
			if (s.dpi == 0)
				s.dpi = USER_DEFAULT_SCREEN_DPI;

			auto mk = [&](const wchar_t* cls, const wchar_t* text, DWORD style, DWORD exStyle, int id) -> HWND {
				return CreateWindowExW(exStyle, cls, text, WS_CHILD | WS_VISIBLE | style,
					0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), g_hInst, nullptr);
			};

			s.hStatusHeader = mk(L"STATIC", _(L"Status"), SS_LEFT | SS_NOPREFIX, 0, IDC_STATUS_HEADER);
			s.hStatusText = mk(L"STATIC", _(L"No device connected"), SS_LEFT | SS_NOPREFIX | SS_ENDELLIPSIS, 0, IDC_STATUS_TEXT);
			s.hBtnSelect = mk(L"BUTTON", _(L"Select Device..."), WS_TABSTOP | BS_PUSHBUTTON, 0, IDC_BTN_SELECT_DEVICE);
			s.hBtnResetAudio = mk(L"BUTTON", _(L"Reset Audio"), WS_TABSTOP | BS_PUSHBUTTON, 0, IDC_BTN_RESET_AUDIO);
			s.hBtnDisconnect = mk(L"BUTTON", _(L"Disconnect All"), WS_TABSTOP | BS_PUSHBUTTON, 0, IDC_BTN_DISCONNECT_ALL);

			// Empty-text themed checkboxes + clickable static labels guarantee crisp Dark Mode text contrast.
			s.hChkAutoStart = mk(L"BUTTON", L"", WS_TABSTOP | BS_AUTOCHECKBOX, 0, IDC_CHK_AUTOSTART);
			s.hLblAutoStart = mk(L"STATIC", _(L"Start with Windows"), SS_LEFT | SS_CENTERIMAGE | SS_NOTIFY | SS_NOPREFIX, 0, IDC_LBL_AUTOSTART);

			s.hChkReconnect = mk(L"BUTTON", L"", WS_TABSTOP | BS_AUTOCHECKBOX, 0, IDC_CHK_RECONNECT);
			s.hLblReconnect = mk(L"STATIC", _(L"Reconnect on next start"), SS_LEFT | SS_CENTERIMAGE | SS_NOTIFY | SS_NOPREFIX, 0, IDC_LBL_RECONNECT);

			s.hChkDropReconnect = mk(L"BUTTON", L"", WS_TABSTOP | BS_AUTOCHECKBOX, 0, IDC_CHK_DROP_RECONNECT);
			s.hLblDropReconnect = mk(L"STATIC", _(L"Auto-reconnect on drop or wake"), SS_LEFT | SS_CENTERIMAGE | SS_NOTIFY | SS_NOPREFIX, 0, IDC_LBL_DROP_RECONNECT);

			s.hChkIncoming = mk(L"BUTTON", L"", WS_TABSTOP | BS_AUTOCHECKBOX, 0, IDC_CHK_INCOMING);
			s.hLblIncoming = mk(L"STATIC", _(L"Allow incoming connections from phone (Standby)"), SS_LEFT | SS_CENTERIMAGE | SS_NOTIFY | SS_NOPREFIX, 0, IDC_LBL_INCOMING);

			s.hLblLanguage = mk(L"STATIC", _(L"Language"), SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX, 0, IDC_LBL_LANGUAGE);
			s.hCmbLanguage = mk(L"COMBOBOX", L"", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, 0, IDC_CMB_LANGUAGE);

			s.hLblConfig = mk(L"STATIC", _(L"Config file"), SS_LEFT | SS_NOPREFIX, 0, IDC_LBL_CONFIG);
			s.hEditConfigPath = mk(L"EDIT", L"", WS_TABSTOP | ES_READONLY | ES_AUTOHSCROLL | WS_BORDER, 0, IDC_EDIT_CONFIG_PATH);

			s.hBtnOpenFolder = mk(L"BUTTON", _(L"Open config folder"), WS_TABSTOP | BS_PUSHBUTTON, 0, IDC_BTN_OPEN_FOLDER);
			s.hBtnClose = mk(L"BUTTON", _(L"Close"), WS_TABSTOP | BS_DEFPUSHBUTTON, 0, IDC_BTN_CLOSE);

			ApplyFonts(s);
			LayoutControls(s);
			PopulateLanguageCombo(s);
			SendMessageW(s.hEditConfigPath, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(ScaleDpi(6, s.dpi), ScaleDpi(6, s.dpi)));
			RebuildThemeResources(s);
			RefreshContent();
			return 0;
		}
		case WM_ERASEBKGND:
		{
			HDC hdc = reinterpret_cast<HDC>(wParam);
			RECT rc{};
			GetClientRect(hwnd, &rc);
			if (s.brushBg)
				FillRect(hdc, &rc, s.brushBg.get());
			return 1;
		}
		case WM_PAINT:
		{
			PAINTSTRUCT ps{};
			HDC hdc = BeginPaint(hwnd, &ps);
			if (s.brushBg)
				FillRect(hdc, &ps.rcPaint, s.brushBg.get());

			const int margin = ScaleDpi(16, s.dpi);
			RECT rc{};
			GetClientRect(hwnd, &rc);

			if (s.brushDivider)
			{
				const int y1 = ScaleDpi(116, s.dpi);
				const int y2 = ScaleDpi(298, s.dpi);
				RECT line1{ margin, y1, rc.right - margin, y1 + 1 };
				RECT line2{ margin, y2, rc.right - margin, y2 + 1 };
				FillRect(hdc, &line1, s.brushDivider.get());
				FillRect(hdc, &line2, s.brushDivider.get());
			}
			EndPaint(hwnd, &ps);
			return 0;
		}
		case WM_CTLCOLORSTATIC:
		{
			HDC hdc = reinterpret_cast<HDC>(wParam);
			HWND hCtrl = reinterpret_cast<HWND>(lParam);
			if (hCtrl == s.hEditConfigPath)
			{
				SetTextColor(hdc, s.colorText);
				SetBkColor(hdc, s.colorSurface);
				return reinterpret_cast<LRESULT>(s.brushSurface.get());
			}
			const bool isMuted = (hCtrl == s.hStatusText || hCtrl == s.hLblConfig);
			SetTextColor(hdc, isMuted ? s.colorMuted : s.colorText);
			SetBkColor(hdc, s.colorBg);
			return reinterpret_cast<LRESULT>(s.brushBg.get());
		}
		case WM_CTLCOLOREDIT:
		case WM_CTLCOLORLISTBOX:
		{
			HDC hdc = reinterpret_cast<HDC>(wParam);
			SetTextColor(hdc, s.colorText);
			SetBkColor(hdc, s.colorSurface);
			return reinterpret_cast<LRESULT>(s.brushSurface.get());
		}
		case WM_CTLCOLORBTN:
		{
			HDC hdc = reinterpret_cast<HDC>(wParam);
			SetTextColor(hdc, s.colorText);
			SetBkColor(hdc, s.colorBg);
			return reinterpret_cast<LRESULT>(s.brushBg.get());
		}
		case WM_COMMAND:
		{
			const int id = LOWORD(wParam);
			const int code = HIWORD(wParam);

			if (code == STN_CLICKED)
			{
				HWND targetCheck = nullptr;
				if (id == IDC_LBL_AUTOSTART) targetCheck = s.hChkAutoStart;
				else if (id == IDC_LBL_RECONNECT) targetCheck = s.hChkReconnect;
				else if (id == IDC_LBL_DROP_RECONNECT) targetCheck = s.hChkDropReconnect;
				else if (id == IDC_LBL_INCOMING) targetCheck = s.hChkIncoming;

				if (targetCheck)
				{
					SetFocus(targetCheck);
					SendMessageW(targetCheck, BM_CLICK, 0, 0);
					return 0;
				}
			}

			if (code == CBN_SELCHANGE && id == IDC_CMB_LANGUAGE && !s.updatingControls)
			{
				const LRESULT sel = SendMessageW(s.hCmbLanguage, CB_GETCURSEL, 0, 0);
				if (sel >= 0 && sel < static_cast<LRESULT>(ARRAYSIZE(kSupportedLanguages)))
				{
					if (s.callbacks.onLanguageChanged)
						s.callbacks.onLanguageChanged(kSupportedLanguages[sel].code);
				}
				return 0;
			}

			if (code == BN_CLICKED && !s.updatingControls)
			{
				if (id == IDC_CHK_AUTOSTART)
				{
					const bool want = (SendMessageW(s.hChkAutoStart, BM_GETCHECK, 0, 0) == BST_CHECKED);
					if (s.callbacks.onAutoStartChanged && !s.callbacks.onAutoStartChanged(want))
					{
						s.updatingControls = true;
						SendMessageW(s.hChkAutoStart, BM_SETCHECK, want ? BST_UNCHECKED : BST_CHECKED, 0);
						s.updatingControls = false;
						TaskDialog(hwnd, g_hInst, _(L"Settings"), nullptr, _(L"Failed to update startup setting."), TDCBF_OK_BUTTON, TD_ERROR_ICON, nullptr);
					}
					return 0;
				}
				if (id == IDC_CHK_RECONNECT)
				{
					const bool want = (SendMessageW(s.hChkReconnect, BM_GETCHECK, 0, 0) == BST_CHECKED);
					if (s.callbacks.onReconnectChanged)
						s.callbacks.onReconnectChanged(want);
					return 0;
				}
				if (id == IDC_CHK_DROP_RECONNECT)
				{
					const bool want = (SendMessageW(s.hChkDropReconnect, BM_GETCHECK, 0, 0) == BST_CHECKED);
					if (s.callbacks.onDropReconnectChanged)
						s.callbacks.onDropReconnectChanged(want);
					return 0;
				}
				if (id == IDC_CHK_INCOMING)
				{
					const bool want = (SendMessageW(s.hChkIncoming, BM_GETCHECK, 0, 0) == BST_CHECKED);
					if (s.callbacks.onIncomingModeChanged)
						s.callbacks.onIncomingModeChanged(want);
					return 0;
				}
				if (id == IDC_BTN_SELECT_DEVICE)
				{
					if (s.callbacks.onSelectDevice)
						s.callbacks.onSelectDevice();
					return 0;
				}
				if (id == IDC_BTN_RESET_AUDIO)
				{
					if (s.callbacks.onResetAudio)
						s.callbacks.onResetAudio();
					return 0;
				}
				if (id == IDC_BTN_DISCONNECT_ALL)
				{
					if (s.callbacks.onDisconnectAll)
						s.callbacks.onDisconnectAll();
					return 0;
				}
				if (id == IDC_BTN_OPEN_FOLDER)
				{
					if (s.callbacks.onOpenConfigFolder)
						s.callbacks.onOpenConfigFolder(hwnd);
					return 0;
				}
			}

			if (id == IDC_BTN_CLOSE || id == IDCANCEL || id == IDOK)
			{
				DestroyWindow(hwnd);
				return 0;
			}
			break;
		}
		case WM_DPICHANGED:
		{
			s.dpi = HIWORD(wParam);
			if (s.dpi == 0)
				s.dpi = USER_DEFAULT_SCREEN_DPI;
			if (const auto* suggested = reinterpret_cast<const RECT*>(lParam))
			{
				SetWindowPos(hwnd, nullptr,
					suggested->left, suggested->top,
					suggested->right - suggested->left, suggested->bottom - suggested->top,
					SWP_NOZORDER | SWP_NOACTIVATE);
			}
			ApplyFonts(s);
			LayoutControls(s);
			SendMessageW(s.hEditConfigPath, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(ScaleDpi(6, s.dpi), ScaleDpi(6, s.dpi)));
			InvalidateRect(hwnd, nullptr, TRUE);
			return 0;
		}
		case WM_SETTINGCHANGE:
		{
			if (lParam && CompareStringOrdinal(reinterpret_cast<LPCWCH>(lParam), -1, L"ImmersiveColorSet", -1, TRUE) == CSTR_EQUAL)
			{
				RebuildThemeResources(s);
			}
			return 0;
		}
		case WM_CLOSE:
			DestroyWindow(hwnd);
			return 0;
		case WM_DESTROY:
			s.hwnd = nullptr;
			s.hStatusHeader = nullptr;
			s.hStatusText = nullptr;
			s.hBtnSelect = nullptr;
			s.hBtnResetAudio = nullptr;
			s.hBtnDisconnect = nullptr;
			s.hChkAutoStart = nullptr;
			s.hLblAutoStart = nullptr;
			s.hChkReconnect = nullptr;
			s.hLblReconnect = nullptr;
			s.hChkDropReconnect = nullptr;
			s.hLblDropReconnect = nullptr;
			s.hChkIncoming = nullptr;
			s.hLblIncoming = nullptr;
			s.hLblConfig = nullptr;
			s.hEditConfigPath = nullptr;
			s.hBtnOpenFolder = nullptr;
			s.hBtnClose = nullptr;
			s.fontNormal.reset();
			s.fontBold.reset();
			s.brushBg.reset();
			s.brushSurface.reset();
			s.brushDivider.reset();
			s.lastConfigPathText.clear();
			return 0;
		}

		}
		catch (...)
		{
			LOG_CAUGHT_EXCEPTION();
			return 0;
		}

		return DefWindowProcW(hwnd, message, wParam, lParam);
	}

	inline void Show(const Callbacks& callbacks)
	{
		g_state.callbacks = callbacks;

		if (g_state.hwnd && IsWindow(g_state.hwnd))
		{
			RefreshContent();
			ShowWindow(g_state.hwnd, SW_SHOWNORMAL);
			SetForegroundWindow(g_state.hwnd);
			return;
		}

		if (!g_classRegistered)
		{
			WNDCLASSEXW wcex{};
			wcex.cbSize = sizeof(wcex);
			wcex.lpfnWndProc = SettingsWndProc;
			wcex.hInstance = g_hInst;
			wcex.hIcon = LoadIconW(g_hInst, MAKEINTRESOURCEW(IDI_OPENAUDIOBLUETOOTHRECEIVER));
			wcex.hIconSm = wcex.hIcon;
			wcex.hCursor = LoadCursorW(nullptr, IDC_ARROW);
			wcex.lpszClassName = kSettingsWindowClass;
			if (RegisterClassExW(&wcex))
				g_classRegistered = true;
		}

		POINT pt{};
		GetCursorPos(&pt);
		const UINT dpi = GetDpiForPointSafe(pt, g_hWnd);
		const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
		const DWORD exStyle = WS_EX_APPWINDOW;

		RECT wr{ 0, 0, ScaleDpi(kClientWidthDip, dpi), ScaleDpi(kClientHeightDip, dpi) };
		AdjustWindowRectExForDpi(&wr, style, FALSE, exStyle, dpi);
		const int winW = wr.right - wr.left;
		const int winH = wr.bottom - wr.top;

		MONITORINFO mi{ .cbSize = sizeof(mi) };
		int x = CW_USEDEFAULT;
		int y = CW_USEDEFAULT;
		if (HMONITOR hMon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST); hMon && GetMonitorInfoW(hMon, &mi))
		{
			const int margin = ScaleDpi(16, dpi);
			x = mi.rcWork.right - winW - margin;
			y = mi.rcWork.bottom - winH - margin;
			if (x < mi.rcWork.left) x = mi.rcWork.left;
			if (y < mi.rcWork.top) y = mi.rcWork.top;
		}

		std::wstring title = _(L"Open Audio Bluetooth Receiver");
		title += L" - ";
		title += _(L"Settings");

		HWND hwnd = CreateWindowExW(
			exStyle,
			kSettingsWindowClass,
			title.c_str(),
			style,
			x, y, winW, winH,
			nullptr, nullptr, g_hInst, nullptr);

		if (hwnd)
		{
			ShowWindow(hwnd, SW_SHOWNORMAL);
			UpdateWindow(hwnd);
			SetForegroundWindow(hwnd);
		}
	}

	inline void CloseIfOpen() noexcept
	{
		if (g_state.hwnd && IsWindow(g_state.hwnd))
			DestroyWindow(g_state.hwnd);
	}

	inline void RefreshTheme() noexcept
	{
		if (g_state.hwnd && IsWindow(g_state.hwnd))
			RebuildThemeResources(g_state);
	}

	inline HWND GetHandle() noexcept
	{
		return (g_state.hwnd && IsWindow(g_state.hwnd)) ? g_state.hwnd : nullptr;
	}
}

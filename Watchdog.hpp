#pragma once

#include <dbghelp.h>

namespace Diag
{
	constexpr DWORD kWatchdogProbeIntervalMs = 5000;
	constexpr DWORD kWatchdogSendTimeoutMs = 3000;
	constexpr int kWatchdogFailThreshold = 4;
	constexpr ULONGLONG kWatchdogGracePeriodMs = 60000;
	constexpr ULONGLONG kSleepJumpThresholdMs = 15000;
	constexpr ULONGLONG kResumeQuietPeriodMs = 30000;
	constexpr ULONGLONG kRestartResetUptimeMs = 5ULL * 60ULL * 1000ULL;
	constexpr int kMaxAutoRestarts = 3;
	constexpr DWORD kMaxWatchdogLogBytes = 256 * 1024;
	constexpr DWORD kMaxEventsLogBytes = 64 * 1024;
	constexpr size_t kMaxDumpFilesPerPrefix = 3;
	constexpr UINT kWatchdogExitCode = 0xE0000001u;
	constexpr size_t kDiagPathChars = 1024;
	constexpr size_t kDiagCmdLineChars = 2048;

	// Precomputed once on the STA main thread before starting the watchdog thread,
	// so the watchdog and crash handler never touch COM/Shell or allocate heap memory.
	inline wchar_t g_diagDir[kDiagPathChars]{};
	inline wchar_t g_selfExePath[kDiagPathChars]{};
	inline std::atomic<HWND> g_watchdogHwnd{ nullptr };
	inline std::atomic<bool> g_shuttingDown{ false };
	inline std::atomic<ULONGLONG> g_lastResumeTick{ 0 };
	inline std::atomic<int> g_restartCount{ 0 };
	inline std::atomic<ULONGLONG> g_gracePeriodMs{ kWatchdogGracePeriodMs };
	inline std::atomic<bool> g_crashHandling{ false };
	inline wil::unique_handle g_shutdownEvent;
	inline wil::unique_handle g_watchdogThread;

	inline void InitDiagnostics(const std::filesystem::path& configDir, const std::filesystem::path& exePath, int restartCount) noexcept
	{
		wcsncpy_s(g_diagDir, configDir.c_str(), _TRUNCATE);
		wcsncpy_s(g_selfExePath, exePath.c_str(), _TRUNCATE);
		g_restartCount.store(restartCount, std::memory_order_relaxed);
		g_shuttingDown.store(false, std::memory_order_relaxed);
		g_lastResumeTick.store(0, std::memory_order_relaxed);
		g_crashHandling.store(false, std::memory_order_relaxed);
	}

	inline void NotifyPowerResume() noexcept
	{
		g_lastResumeTick.store(GetTickCount64(), std::memory_order_relaxed);
	}

	// Allocation-free UTF-8 append log (safe even if another thread holds the CRT heap lock).
	inline void AppendLogFile(const wchar_t* fileName, const wchar_t* oldFileName, DWORD maxBytes, const wchar_t* text) noexcept
	{
		if (g_diagDir[0] == L'\0' || !fileName || !text)
			return;

		wchar_t logPath[kDiagPathChars]{};
		if (swprintf_s(logPath, L"%s\\%s", g_diagDir, fileName) <= 0)
			return;

		// Rotate log if it exceeds maxBytes.
		WIN32_FILE_ATTRIBUTE_DATA fad{};
		if (GetFileAttributesExW(logPath, GetFileExInfoStandard, &fad) &&
		    fad.nFileSizeHigh == 0 && fad.nFileSizeLow >= maxBytes)
		{
			wchar_t oldPath[kDiagPathChars]{};
			if (oldFileName && swprintf_s(oldPath, L"%s\\%s", g_diagDir, oldFileName) > 0)
				MoveFileExW(logPath, oldPath, MOVEFILE_REPLACE_EXISTING);
		}

		HANDLE hFile = CreateFileW(logPath, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (hFile == INVALID_HANDLE_VALUE)
			return;

		SYSTEMTIME st{};
		GetLocalTime(&st);
		wchar_t line[1024]{};
		const int wlen = swprintf_s(
			line,
			L"%04u-%02u-%02u %02u:%02u:%02u [PID %lu] %s\r\n",
			st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
			GetCurrentProcessId(), text);

		if (wlen > 0)
		{
			char utf8[2048]{};
			const int ulen = WideCharToMultiByte(CP_UTF8, 0, line, wlen, utf8, static_cast<int>(sizeof(utf8)), nullptr, nullptr);
			if (ulen > 0)
			{
				DWORD written = 0;
				WriteFile(hFile, utf8, static_cast<DWORD>(ulen), &written, nullptr);
			}
		}

		CloseHandle(hFile);
	}

	inline void WatchdogLog(const wchar_t* text) noexcept
	{
		AppendLogFile(L"watchdog.log", L"watchdog.log.old", kMaxWatchdogLogBytes, text);
	}

	inline void LogEvent(const wchar_t* text) noexcept
	{
		AppendLogFile(L"events.log", L"events.log.old", kMaxEventsLogBytes, text);
	}

	inline void PruneOldDumps(const wchar_t* prefix) noexcept
	{
		if (g_diagDir[0] == L'\0' || !prefix)
			return;

		wchar_t pattern[kDiagPathChars]{};
		if (swprintf_s(pattern, L"%s\\%s-*.dmp", g_diagDir, prefix) <= 0)
			return;

		struct DumpFile
		{
			wchar_t name[MAX_PATH];
			FILETIME writeTime;
		};

		DumpFile files[32]{};
		size_t count = 0;

		WIN32_FIND_DATAW fd{};
		HANDLE hFind = FindFirstFileW(pattern, &fd);
		if (hFind == INVALID_HANDLE_VALUE)
			return;

		do
		{
			if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && count < ARRAYSIZE(files))
			{
				wcsncpy_s(files[count].name, fd.cFileName, _TRUNCATE);
				files[count].writeTime = fd.ftLastWriteTime;
				++count;
			}
		} while (FindNextFileW(hFind, &fd));
		FindClose(hFind);

		if (count <= kMaxDumpFilesPerPrefix)
			return;

		// Simple insertion sort newest-first (no heap allocation).
		for (size_t i = 1; i < count; ++i)
		{
			DumpFile key = files[i];
			size_t j = i;
			while (j > 0 && CompareFileTime(&files[j - 1].writeTime, &key.writeTime) < 0)
			{
				files[j] = files[j - 1];
				--j;
			}
			files[j] = key;
		}

		for (size_t i = kMaxDumpFilesPerPrefix; i < count; ++i)
		{
			wchar_t delPath[kDiagPathChars]{};
			if (swprintf_s(delPath, L"%s\\%s", g_diagDir, files[i].name) > 0)
				DeleteFileW(delPath);
		}
	}

	// Dynamically loads dbghelp.dll only on hang/crash so normal runs have zero dbghelp overhead.
	inline bool WriteMiniDump(const wchar_t* prefix, EXCEPTION_POINTERS* exPtrs, wchar_t* outPath, size_t outPathChars) noexcept
	{
		if (outPath && outPathChars > 0)
			outPath[0] = L'\0';

		if (g_diagDir[0] == L'\0' || !prefix)
			return false;

		HMODULE hDbgHelp = LoadLibraryExW(L"dbghelp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
		if (!hDbgHelp)
			return false;

		using fnMiniDumpWriteDump = BOOL(WINAPI*)(
			HANDLE, DWORD, HANDLE, MINIDUMP_TYPE,
			PMINIDUMP_EXCEPTION_INFORMATION,
			PMINIDUMP_USER_STREAM_INFORMATION,
			PMINIDUMP_CALLBACK_INFORMATION);

		auto miniDumpWriteDump = reinterpret_cast<fnMiniDumpWriteDump>(GetProcAddress(hDbgHelp, "MiniDumpWriteDump"));
		if (!miniDumpWriteDump)
		{
			FreeLibrary(hDbgHelp);
			return false;
		}

		SYSTEMTIME st{};
		GetLocalTime(&st);
		wchar_t dumpPath[kDiagPathChars]{};
		if (swprintf_s(
			dumpPath,
			L"%s\\%s-%04u%02u%02u-%02u%02u%02u-pid%lu.dmp",
			g_diagDir, prefix,
			st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
			GetCurrentProcessId()) <= 0)
		{
			FreeLibrary(hDbgHelp);
			return false;
		}

		HANDLE hFile = CreateFileW(dumpPath, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (hFile == INVALID_HANDLE_VALUE)
		{
			FreeLibrary(hDbgHelp);
			return false;
		}

		MINIDUMP_EXCEPTION_INFORMATION mei{};
		PMINIDUMP_EXCEPTION_INFORMATION pMei = nullptr;
		if (exPtrs)
		{
			mei.ThreadId = GetCurrentThreadId();
			mei.ExceptionPointers = exPtrs;
			mei.ClientPointers = FALSE;
			pMei = &mei;
		}

		const auto dumpType = static_cast<MINIDUMP_TYPE>(
			MiniDumpWithThreadInfo |
			MiniDumpWithIndirectlyReferencedMemory |
			MiniDumpWithHandleData |
			MiniDumpWithUnloadedModules);

		const BOOL ok = miniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), hFile, dumpType, pMei, nullptr, nullptr);
		CloseHandle(hFile);
		FreeLibrary(hDbgHelp);

		if (!ok)
		{
			DeleteFileW(dumpPath);
			return false;
		}

		if (outPath && outPathChars > 0)
			wcsncpy_s(outPath, outPathChars, dumpPath, _TRUNCATE);

		PruneOldDumps(prefix);
		return true;
	}

	inline bool LaunchRestartProcess(int nextRestartCount) noexcept;

	inline void RemoveTrayIconBestEffort() noexcept
	{
		HWND hwnd = g_watchdogHwnd.load(std::memory_order_relaxed);
		if (hwnd)
		{
			NOTIFYICONDATAW nid{};
			nid.cbSize = sizeof(nid);
			nid.hWnd = hwnd;
			nid.uID = 0;
			Shell_NotifyIconW(NIM_DELETE, &nid);
		}
	}

	inline LONG WINAPI UnhandledExceptionHandler(EXCEPTION_POINTERS* exPtrs) noexcept
	{
		if (g_crashHandling.exchange(true, std::memory_order_acq_rel))
			return EXCEPTION_CONTINUE_SEARCH;

		wchar_t dumpPath[1024]{};
		const bool dumped = WriteMiniDump(L"crash", exPtrs, dumpPath, ARRAYSIZE(dumpPath));
		const DWORD code = (exPtrs && exPtrs->ExceptionRecord) ? exPtrs->ExceptionRecord->ExceptionCode : 0;
		const bool shuttingDown = g_shuttingDown.load(std::memory_order_acquire);
		const int nextCount = g_restartCount.load(std::memory_order_relaxed) + 1;
		const bool shouldRestart = !shuttingDown && (nextCount <= kMaxAutoRestarts);

		wchar_t msg[1536]{};
		if (shouldRestart)
		{
			swprintf_s(
				msg,
				L"Unhandled exception 0x%08lX (restart %d/%d, dump=%s); restarting",
				code,
				nextCount,
				kMaxAutoRestarts,
				dumped ? dumpPath : L"failed");
		}
		else
		{
			swprintf_s(
				msg,
				L"Unhandled exception 0x%08lX (shuttingDown=%d, restart=%d/%d, dump=%s); exiting",
				code,
				shuttingDown ? 1 : 0,
				nextCount,
				kMaxAutoRestarts,
				dumped ? dumpPath : L"failed");
		}
		WatchdogLog(msg);

		RemoveTrayIconBestEffort();

		if (shouldRestart)
		{
			if (!LaunchRestartProcess(nextCount))
				WatchdogLog(L"Failed to launch replacement process after crash");
			TerminateProcess(GetCurrentProcess(), code ? code : kWatchdogExitCode);
		}

		return EXCEPTION_CONTINUE_SEARCH;
	}

	inline void InstallCrashHandler() noexcept
	{
		SetUnhandledExceptionFilter(UnhandledExceptionHandler);
	}

	inline bool LaunchRestartProcess(int nextRestartCount) noexcept
	{
		if (g_selfExePath[0] == L'\0')
			return false;

		wchar_t cmdLine[kDiagCmdLineChars]{};
		if (nextRestartCount > 0)
		{
			if (swprintf_s(cmdLine, L"\"%s\" --restarting --restart-count=%d", g_selfExePath, nextRestartCount) <= 0)
				return false;
		}
		else
		{
			if (swprintf_s(cmdLine, L"\"%s\" --restarting", g_selfExePath) <= 0)
				return false;
		}

		STARTUPINFOW si{};
		si.cb = sizeof(si);
		PROCESS_INFORMATION pi{};
		if (!CreateProcessW(g_selfExePath, cmdLine, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi))
			return false;

		CloseHandle(pi.hProcess);
		CloseHandle(pi.hThread);
		return true;
	}

	inline void TriggerHangRecovery(ULONGLONG uptimeMs) noexcept
	{
		wchar_t dumpPath[1024]{};
		const bool dumped = WriteMiniDump(L"hang", nullptr, dumpPath, ARRAYSIZE(dumpPath));

		const int currentCount = g_restartCount.load(std::memory_order_relaxed);
		const int nextCount = currentCount + 1;

		wchar_t msg[1536]{};
		if (nextCount <= kMaxAutoRestarts)
		{
			swprintf_s(
				msg,
				L"UI thread unresponsive (uptime %llus, restart %d/%d, dump=%s); restarting",
				uptimeMs / 1000ULL,
				nextCount,
				kMaxAutoRestarts,
				dumped ? dumpPath : L"failed");
			WatchdogLog(msg);
		}
		else
		{
			swprintf_s(
				msg,
				L"UI thread unresponsive (uptime %llus, dump=%s); max auto-restarts (%d) reached, terminating without relaunch",
				uptimeMs / 1000ULL,
				dumped ? dumpPath : L"failed",
				kMaxAutoRestarts);
			WatchdogLog(msg);
		}

		// Best-effort tray icon removal so we don't leave a ghost icon behind.
		RemoveTrayIconBestEffort();

		if (nextCount <= kMaxAutoRestarts)
		{
			if (!LaunchRestartProcess(nextCount))
				WatchdogLog(L"Failed to launch replacement process");
		}

		TerminateProcess(GetCurrentProcess(), kWatchdogExitCode);
	}

	inline DWORD WINAPI WatchdogThreadProc(LPVOID) noexcept
	{
		const ULONGLONG startedAt = GetTickCount64();
		ULONGLONG lastWake = startedAt;
		int failures = 0;

		while (true)
		{
			const DWORD wait = WaitForSingleObject(g_shutdownEvent.get(), kWatchdogProbeIntervalMs);
			if (wait == WAIT_OBJECT_0 || g_shuttingDown.load(std::memory_order_acquire))
				break;

			const ULONGLONG now = GetTickCount64();
			const ULONGLONG delta = now - lastWake;
			lastWake = now;

			// If the machine slept/hibernated or was paused in a debugger, reset counters.
			if (delta > kSleepJumpThresholdMs)
			{
				failures = 0;
				continue;
			}

			const ULONGLONG resumeTick = g_lastResumeTick.load(std::memory_order_relaxed);
			if (resumeTick != 0 && (now - resumeTick) < kResumeQuietPeriodMs)
			{
				failures = 0;
				continue;
			}

			HWND hwnd = g_watchdogHwnd.load(std::memory_order_acquire);
			if (!hwnd)
				continue;

			DWORD_PTR result = 0;
			if (SendMessageTimeoutW(hwnd, WM_NULL, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, kWatchdogSendTimeoutMs, &result))
			{
				failures = 0;
				// After 5 minutes of healthy uptime, reset restart counter so rare days-apart
				// incidents never exhaust the auto-recovery budget (tight crash loops still cap at 3).
				if ((now - startedAt) >= kRestartResetUptimeMs && g_restartCount.load(std::memory_order_relaxed) > 0)
				{
					g_restartCount.store(0, std::memory_order_relaxed);
				}
				continue;
			}

			if (g_shuttingDown.load(std::memory_order_acquire))
				break;

			const ULONGLONG uptime = now - startedAt;
			if (uptime < g_gracePeriodMs.load(std::memory_order_relaxed))
			{
				failures = 0;
				continue;
			}

			if (++failures >= kWatchdogFailThreshold)
				TriggerHangRecovery(uptime);
		}

		return 0;
	}

	inline void StartWatchdog(HWND hWnd) noexcept
	{
		g_watchdogHwnd.store(hWnd, std::memory_order_release);
		g_shutdownEvent.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
		if (g_shutdownEvent)
		{
			g_watchdogThread.reset(CreateThread(nullptr, 0, WatchdogThreadProc, nullptr, 0, nullptr));
		}
	}

	inline void StopWatchdog() noexcept
	{
		g_shuttingDown.store(true, std::memory_order_release);
		g_watchdogHwnd.store(nullptr, std::memory_order_release);
		if (g_shutdownEvent)
			SetEvent(g_shutdownEvent.get());

		if (g_watchdogThread)
		{
			WaitForSingleObject(g_watchdogThread.get(), 5000);
			g_watchdogThread.reset();
		}
		g_shutdownEvent.reset();
	}
}

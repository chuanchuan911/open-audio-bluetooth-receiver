#pragma once
#include "FnvHash.hpp"

// Thread-safe runtime localization with 9 built-in languages and live switching.
// Map entries point into immutable PE YMO resource memory, so returned wchar_t*
// strings remain valid permanently even after an interactive language switch.
struct LanguageOption
{
	const wchar_t* code;        // Saved in config.json ("auto", "en", "zh_CN", ...)
	const wchar_t* nativeLabel; // Displayed in Settings language selector (nullptr => localized "Auto (System)")
	LANGID langId;              // Target Windows LANGID (0 for auto / en)
};

inline constexpr LanguageOption kSupportedLanguages[] = {
	{ L"auto",  nullptr,        0 },
	{ L"en",    L"English",     MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US) },
	{ L"zh_CN", L"简体中文",     MAKELANGID(LANG_CHINESE, SUBLANG_CHINESE_SIMPLIFIED) },
	{ L"zh_TW", L"繁體中文",     MAKELANGID(LANG_CHINESE, SUBLANG_CHINESE_TRADITIONAL) },
	{ L"ja_JP", L"日本語",       MAKELANGID(LANG_JAPANESE, SUBLANG_DEFAULT) },
	{ L"ko_KR", L"한국어",       MAKELANGID(LANG_KOREAN, SUBLANG_DEFAULT) },
	{ L"de_DE", L"Deutsch",     MAKELANGID(LANG_GERMAN, SUBLANG_GERMAN) },
	{ L"fr_FR", L"Français",    MAKELANGID(LANG_FRENCH, SUBLANG_FRENCH) },
	{ L"es_ES", L"Español",     MAKELANGID(LANG_SPANISH, SUBLANG_SPANISH_MODERN) },
	{ L"ru_RU", L"Русский",     MAKELANGID(LANG_RUSSIAN, SUBLANG_DEFAULT) },
};

inline SRWLOCK g_i18nLock = SRWLOCK_INIT;
inline std::unordered_map<uint32_t, const wchar_t*> g_hashToStrMap;

#pragma pack(push, 1)
struct YMOEntry
{
	uint32_t hash;
	uint16_t offset;
};

struct YMOData
{
	uint16_t len;
	YMOEntry table[1];
};
#pragma pack(pop)

inline bool IsSupportedLanguageCode(std::wstring_view code) noexcept
{
	for (const auto& opt : kSupportedLanguages)
	{
		if (code == opt.code)
			return true;
	}
	return false;
}

inline HRSRC FindTranslationResource(LANGID langId) noexcept
{
	auto hRes = FindResourceExW(g_hInst, L"YMO", MAKEINTRESOURCEW(1), langId);
	if (hRes)
		return hRes;

	LANGID fallback = 0;
	switch (PRIMARYLANGID(langId))
	{
	case LANG_CHINESE:
		fallback = (SUBLANGID(langId) == SUBLANG_CHINESE_SIMPLIFIED ||
		            SUBLANGID(langId) == SUBLANG_CHINESE_SINGAPORE)
			? MAKELANGID(LANG_CHINESE, SUBLANG_CHINESE_SIMPLIFIED)
			: MAKELANGID(LANG_CHINESE, SUBLANG_CHINESE_TRADITIONAL);
		break;
	case LANG_JAPANESE:
		fallback = MAKELANGID(LANG_JAPANESE, SUBLANG_DEFAULT);
		break;
	case LANG_KOREAN:
		fallback = MAKELANGID(LANG_KOREAN, SUBLANG_DEFAULT);
		break;
	case LANG_GERMAN:
		fallback = MAKELANGID(LANG_GERMAN, SUBLANG_GERMAN);
		break;
	case LANG_FRENCH:
		fallback = MAKELANGID(LANG_FRENCH, SUBLANG_FRENCH);
		break;
	case LANG_SPANISH:
		fallback = MAKELANGID(LANG_SPANISH, SUBLANG_SPANISH_MODERN);
		break;
	case LANG_RUSSIAN:
		fallback = MAKELANGID(LANG_RUSSIAN, SUBLANG_DEFAULT);
		break;
	default:
		return nullptr;
	}

	return FindResourceExW(g_hInst, L"YMO", MAKEINTRESOURCEW(1), fallback);
}

inline void LoadTranslateData(std::wstring_view langCode = L"auto")
{
	std::unordered_map<uint32_t, const wchar_t*> nextMap;

	if (langCode != L"en")
	{
		LANGID targetLang = 0;
		if (langCode.empty() || langCode == L"auto")
		{
			targetLang = GetThreadUILanguage();
		}
		else
		{
			for (const auto& opt : kSupportedLanguages)
			{
				if (langCode == opt.code)
				{
					targetLang = opt.langId;
					break;
				}
			}
			if (targetLang == 0)
				targetLang = GetThreadUILanguage();
		}

		if (auto hRes = FindTranslationResource(targetLang))
		{
			const DWORD resSize = SizeofResource(g_hInst, hRes);
			auto hResData = (resSize >= sizeof(uint16_t)) ? LoadResource(g_hInst, hRes) : nullptr;
			const auto* bytes = hResData ? reinterpret_cast<const uint8_t*>(LockResource(hResData)) : nullptr;
			if (bytes)
			{
				const auto* ymo = reinterpret_cast<const YMOData*>(bytes);
				const size_t count = ymo->len;
				const size_t tableEnd = sizeof(uint16_t) + count * sizeof(YMOEntry);
				if (tableEnd <= resSize)
				{
					nextMap.reserve(count);
					for (size_t i = 0; i < count; ++i)
					{
						const auto hash = ymo->table[i].hash;
						const size_t offset = ymo->table[i].offset;
						if (offset < tableEnd || offset + sizeof(wchar_t) > resSize || ((offset - tableEnd) % sizeof(wchar_t)) != 0)
							continue;

						const auto* str = reinterpret_cast<const wchar_t*>(bytes + offset);
						const size_t maxChars = (resSize - offset) / sizeof(wchar_t);
						if (wcsnlen(str, maxChars) < maxChars)
							nextMap.emplace(hash, str);
					}
				}
			}
		}
	}

	AcquireSRWLockExclusive(&g_i18nLock);
	g_hashToStrMap.swap(nextMap);
	ReleaseSRWLockExclusive(&g_i18nLock);
}

// Thread-safe shared-lock lookup; returned pointer lives in immutable PE resource memory.
inline const wchar_t* Translate(const wchar_t* str) noexcept
{
	if (!str)
		return str;

	const auto hash = fnv1a_32(str, wcslen(str) * sizeof(wchar_t));
	AcquireSRWLockShared(&g_i18nLock);
	const wchar_t* result = str;
	if (!g_hashToStrMap.empty())
	{
		const auto it = g_hashToStrMap.find(hash);
		if (it != g_hashToStrMap.end())
			result = it->second;
	}
	ReleaseSRWLockShared(&g_i18nLock);
	return result;
}

inline const wchar_t* TranslateContext(const wchar_t* str, const wchar_t* ctxtStr) noexcept
{
	const auto* translation = Translate(ctxtStr);
	if (translation == ctxtStr)
		return str;
	return translation;
}

#define _(str) Translate(str)
#define C_(ctxt, str) TranslateContext(str, ctxt L"\004" str)

#include "GlassBackdrop.h"
#include "../API/RainmeterAPI.h"

#include <CommCtrl.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cwchar>
#include <cwctype>
#include <mutex>
#include <string>
#include <unordered_map>

using namespace GlassBackdrop;

namespace
{
	// -------------------------------------------------------------------------
	// Undocumented User32 Window Composition Attribute definitions
	// -------------------------------------------------------------------------
	constexpr int kWcaAccentPolicy = 19;

	enum class AccentState : int
	{
		Disabled = 0,
		Gradient = 1,
		TransparentGradient = 2,
		BlurBehind = 3,
		AcrylicBlurBehind = 4
	};

	struct ACCENT_POLICY
	{
		int nAccentState;
		int nFlags;
		unsigned int nColor;
		int nAnimationId;
	};

	struct WINDOWCOMPOSITIONATTRIBDATA
	{
		int Attrib;
		PVOID pvData;
		SIZE_T cbData;
	};

	// -------------------------------------------------------------------------
	// Windows 10/11 DWM attribute constants (SDK-version independent)
	// -------------------------------------------------------------------------
	constexpr DWORD kDwmwaUseImmersiveDarkMode = 20;
	constexpr DWORD kDwmwaWindowCornerPreference = 33;
	constexpr DWORD kDwmwaBorderColor = 34;
	constexpr DWORD kDwmwaSystemBackdropType = 38;

	constexpr DWORD kDwmColorDefault = 0xFFFFFFFFu;
	constexpr DWORD kDwmColorNone = 0xFFFFFFFEu;

	constexpr int kDwmsbtAuto = 0;
	constexpr int kDwmsbtNone = 1;
	constexpr int kDwmsbtMainWindow = 2;       // Mica
	constexpr int kDwmsbtTransientWindow = 3;  // System Acrylic
	constexpr int kDwmsbtTabbedWindow = 4;     // MicaAlt

	constexpr UINT_PTR kSubclassId = 0x474C4153u;    // 'GLAS'
	constexpr UINT_PTR kSettleTimerId = 0x474C4154u; // 'GLAT' (high unique ID to avoid Rainmeter timer collisions)
	constexpr UINT kSettleIntervalMs = 40u;
	constexpr int kSettleStableTicks = 3;
	constexpr ULONGLONG kSettleMaxDurationMs = 1500ull;
	constexpr ULONGLONG kDebugLogRateLimitMs = 250ull;

	using PfnSetWindowCompositionAttribute = BOOL(WINAPI*)(HWND, WINDOWCOMPOSITIONATTRIBDATA*);
	using PfnDwmSetWindowAttribute = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
	using PfnDwmFlush = HRESULT(WINAPI*)();
	using PfnGetDpiForWindow = UINT(WINAPI*)(HWND);

	struct RTL_OSVERSIONINFOEXW_COMPAT
	{
		ULONG dwOSVersionInfoSize;
		ULONG dwMajorVersion;
		ULONG dwMinorVersion;
		ULONG dwBuildNumber;
		ULONG dwPlatformId;
		WCHAR szCSDVersion[128];
		USHORT wServicePackMajor;
		USHORT wServicePackMinor;
		USHORT wSuiteMask;
		UCHAR wProductType;
		UCHAR wReserved;
	};
	using PfnRtlGetVersion = LONG(WINAPI*)(RTL_OSVERSIONINFOEXW_COMPAT*);

	// -------------------------------------------------------------------------
	// Thread-safe dynamic API loader & OS build detection
	// -------------------------------------------------------------------------
	std::mutex g_apiMutex;
	int g_apiRefCount = 0;
	HMODULE g_user32 = nullptr;
	HMODULE g_dwmapi = nullptr;
	PfnSetWindowCompositionAttribute g_setWindowCompositionAttribute = nullptr;
	PfnDwmSetWindowAttribute g_dwmSetWindowAttribute = nullptr;
	PfnDwmFlush g_dwmFlush = nullptr;
	PfnGetDpiForWindow g_getDpiForWindow = nullptr;

	ULONG g_osMajor = 0;
	ULONG g_osBuild = 0;
	std::once_flag g_osVersionOnce;

	void DetectOsVersion()
	{
		std::call_once(g_osVersionOnce, []()
		{
			HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
			if (ntdll)
			{
				auto rtlGetVersion = reinterpret_cast<PfnRtlGetVersion>(
					GetProcAddress(ntdll, "RtlGetVersion"));
				if (rtlGetVersion)
				{
					RTL_OSVERSIONINFOEXW_COMPAT info{};
					info.dwOSVersionInfoSize = sizeof(info);
					if (rtlGetVersion(&info) == 0)
					{
						g_osMajor = info.dwMajorVersion;
						g_osBuild = info.dwBuildNumber;
						return;
					}
				}
			}
		});
	}

	bool IsWin10OrGreater()
	{
		DetectOsVersion();
		return g_osMajor >= 10;
	}

	bool IsBuildAtLeast(ULONG minBuild)
	{
		DetectOsVersion();
		return (g_osMajor > 10) || (g_osMajor == 10 && g_osBuild >= minBuild);
	}

	void AcquireApis()
	{
		std::lock_guard<std::mutex> lock(g_apiMutex);
		if (g_apiRefCount == 0)
		{
			g_user32 = LoadLibraryW(L"user32.dll");
			if (g_user32)
			{
				g_setWindowCompositionAttribute = reinterpret_cast<PfnSetWindowCompositionAttribute>(
					GetProcAddress(g_user32, "SetWindowCompositionAttribute"));
				g_getDpiForWindow = reinterpret_cast<PfnGetDpiForWindow>(
					GetProcAddress(g_user32, "GetDpiForWindow"));
			}

			g_dwmapi = LoadLibraryW(L"dwmapi.dll");
			if (g_dwmapi)
			{
				g_dwmSetWindowAttribute = reinterpret_cast<PfnDwmSetWindowAttribute>(
					GetProcAddress(g_dwmapi, "DwmSetWindowAttribute"));
				g_dwmFlush = reinterpret_cast<PfnDwmFlush>(
					GetProcAddress(g_dwmapi, "DwmFlush"));
			}
		}
		++g_apiRefCount;
	}

	void ReleaseApis()
	{
		std::lock_guard<std::mutex> lock(g_apiMutex);
		if (g_apiRefCount > 0)
		{
			--g_apiRefCount;
		}
		if (g_apiRefCount == 0)
		{
			g_setWindowCompositionAttribute = nullptr;
			g_getDpiForWindow = nullptr;
			g_dwmSetWindowAttribute = nullptr;
			g_dwmFlush = nullptr;

			if (g_dwmapi)
			{
				FreeLibrary(g_dwmapi);
				g_dwmapi = nullptr;
			}
			if (g_user32)
			{
				FreeLibrary(g_user32);
				g_user32 = nullptr;
			}
		}
	}

	UINT GetWindowDpiSafe(HWND hwnd)
	{
		std::lock_guard<std::mutex> lock(g_apiMutex);
		if (g_getDpiForWindow && hwnd && IsWindow(hwnd))
		{
			UINT dpi = g_getDpiForWindow(hwnd);
			if (dpi >= 96)
			{
				return dpi;
			}
		}
		return 96;
	}

	bool SetWcaAccent(HWND hwnd, AccentState state, int flags, uint32_t abgrColor)
	{
		PfnSetWindowCompositionAttribute fn = nullptr;
		{
			std::lock_guard<std::mutex> lock(g_apiMutex);
			fn = g_setWindowCompositionAttribute;
		}
		if (!fn || !hwnd || !IsWindow(hwnd))
		{
			return false;
		}

		ACCENT_POLICY policy{};
		policy.nAccentState = static_cast<int>(state);
		policy.nFlags = (state == AccentState::Disabled) ? 0 : flags;
		policy.nColor = (state == AccentState::Disabled) ? 0x00000000u : abgrColor;
		policy.nAnimationId = 0;

		WINDOWCOMPOSITIONATTRIBDATA data{};
		data.Attrib = kWcaAccentPolicy;
		data.pvData = &policy;
		data.cbData = sizeof(policy);

		return fn(hwnd, &data) != FALSE;
	}

	HRESULT SetDwmAttributeInt(HWND hwnd, DWORD attr, int value)
	{
		PfnDwmSetWindowAttribute fn = nullptr;
		{
			std::lock_guard<std::mutex> lock(g_apiMutex);
			fn = g_dwmSetWindowAttribute;
		}
		if (!fn || !hwnd || !IsWindow(hwnd))
		{
			return E_FAIL;
		}
		return fn(hwnd, attr, &value, sizeof(value));
	}

	HRESULT SetDwmAttributeDword(HWND hwnd, DWORD attr, DWORD value)
	{
		PfnDwmSetWindowAttribute fn = nullptr;
		{
			std::lock_guard<std::mutex> lock(g_apiMutex);
			fn = g_dwmSetWindowAttribute;
		}
		if (!fn || !hwnd || !IsWindow(hwnd))
		{
			return E_FAIL;
		}
		return fn(hwnd, attr, &value, sizeof(value));
	}

	// -------------------------------------------------------------------------
	// Per-HWND ownership & geometry cache (prevents Refresh/Finalize races)
	// -------------------------------------------------------------------------
	struct WindowState
	{
		Measure* owner = nullptr;
		BackdropConfig appliedConfig{};
		bool hasApplied = false;
		bool hasCustomRgn = false;
		bool modifiedDwmCorner = false;
		bool modifiedDwmBorder = false;
		bool modifiedDwmBackdrop = false;
		bool modifiedDwmDarkMode = false;
		bool subclassInstalled = false;
		bool settleTimerActive = false;
		int settleStableCount = 0;
		ULONGLONG settleStartTick = 0;
		ULONGLONG lastDebugLogTick = 0;
		int lastWidth = -1;
		int lastHeight = -1;
		int rgnW = -1;
		int rgnH = -1;
		int rgnRadiusPx = -1;
		int rgnInset = -1;
		UINT lastDpi = 96;
	};

	std::mutex g_windowMutex;
	std::unordered_map<HWND, WindowState> g_windowStates;

	bool ConfigEquals(const BackdropConfig& a, const BackdropConfig& b)
	{
		return a.requestedType == b.requestedType
			&& a.effectiveType == b.effectiveType
			&& a.borderFlags == b.borderFlags
			&& a.accentColorAbgr == b.accentColorAbgr
			&& a.cornerPreference == b.cornerPreference
			&& a.cornerExplicit == b.cornerExplicit
			&& a.cornerRadius == b.cornerRadius
			&& a.regionInset == b.regionInset
			&& a.clipMode == b.clipMode
			&& a.dpiScale == b.dpiScale
			&& a.borderColor == b.borderColor
			&& a.borderColorExplicit == b.borderColorExplicit
			&& a.darkMode == b.darkMode
			&& a.enabled == b.enabled;
	}

	bool ShouldLogDebug(HWND hwnd, const BackdropConfig& cfg, bool bypassRateLimit = false)
	{
		if (!cfg.debugLog)
		{
			return false;
		}
		if (bypassRateLimit)
		{
			return true;
		}
		ULONGLONG now = GetTickCount64();
		std::lock_guard<std::mutex> lock(g_windowMutex);
		auto it = g_windowStates.find(hwnd);
		if (it == g_windowStates.end())
		{
			return true;
		}
		if ((now - it->second.lastDebugLogTick) < kDebugLogRateLimitMs)
		{
			return false;
		}
		it->second.lastDebugLogTick = now;
		return true;
	}

	void LogDebugMsg(Measure* owner, HWND hwnd, const BackdropConfig& cfg, const wchar_t* tag,
		const wchar_t* reason, int w, int h, UINT dpi, const wchar_t* extra = L"", bool bypassRateLimit = false)
	{
		if (!owner || !owner->rm || !ShouldLogDebug(hwnd, cfg, bypassRateLimit))
		{
			return;
		}
		DetectOsVersion();
		RmLogF(owner->rm, LOG_NOTICE,
			L"GlassBackdrop [%s] reason=%s HWND=0x%p build=%lu dpi=%u size=%dx%d %s",
			tag, reason ? reason : L"?", hwnd, g_osBuild, dpi, w, h, extra ? extra : L"");
	}

	void CheckExpectedSize(Measure* owner, HWND hwnd, const BackdropConfig& cfg, int width, int height)
	{
		if (!owner || !owner->rm || owner->warnedExpectedSize)
		{
			return;
		}
		if (cfg.expectedWidth > 0 && cfg.expectedHeight > 0 && width > 0 && height > 0)
		{
			if (width != cfg.expectedWidth || height != cfg.expectedHeight)
			{
				RmLogF(owner->rm, LOG_WARNING,
					L"GlassBackdrop: ExpectedSize mismatch HWND=0x%p expected=%dx%d actual=%dx%d (DynamicWindowSize meter overflow?)",
					hwnd, cfg.expectedWidth, cfg.expectedHeight, width, height);
				owner->warnedExpectedSize = true;
			}
		}
	}

	bool ShouldUseCustomRgn(const BackdropConfig& cfg)
	{
		if (cfg.effectiveType == BackdropType::None || cfg.cornerRadius <= 0)
		{
			return false;
		}
		if (cfg.clipMode == ClipMode::Region)
		{
			return true;
		}
		if (cfg.clipMode == ClipMode::Auto)
		{
			return cfg.cornerRadius > 8;
		}
		return false;
	}

	void ComputeRgnGeometry(HWND hwnd, int width, int height, const BackdropConfig& cfg,
		int& outScaledRadius, int& outInset)
	{
		UINT dpi = GetWindowDpiSafe(hwnd);
		double scale = cfg.dpiScale ? (static_cast<double>(dpi) / 96.0) : 1.0;
		int scaledRadius = static_cast<int>(std::lround(static_cast<double>(cfg.cornerRadius) * scale));
		int maxRadius = std::min(width, height) / 2;
		scaledRadius = std::clamp(scaledRadius, 0, maxRadius);

		int inset = 0;
		if (cfg.regionInset >= 0)
		{
			inset = cfg.regionInset;
		}
		else if (width > 2 && height > 2 && scaledRadius > 1)
		{
			// Auto 1px inset keeps 1-bit GDI edge tucked behind Meter=Shape's AA stroke
			inset = 1;
		}
		inset = std::clamp(inset, 0, std::max(0, maxRadius - 1));
		outScaledRadius = scaledRadius;
		outInset = inset;
	}

	void ResolveRegionDimensions(const BackdropConfig& cfg, int width, int height, int& outW, int& outH)
	{
		if (cfg.expectedWidth > 0 && cfg.expectedHeight > 0
			&& std::abs(width - cfg.expectedWidth) <= 2
			&& std::abs(height - cfg.expectedHeight) <= 2)
		{
			outW = cfg.expectedWidth;
			outH = cfg.expectedHeight;
		}
		else
		{
			outW = width;
			outH = height;
		}
	}

	bool ActualWindowRgnMatches(HWND hwnd, int rgnW, int rgnH, int inset, bool expectRgn, int& outType, RECT& outBox)
	{
		outType = 0;
		outBox = RECT{};
		if (!hwnd || !IsWindow(hwnd))
		{
			return !expectRgn;
		}
		outType = GetWindowRgnBox(hwnd, &outBox);
		if (!expectRgn)
		{
			return (outType == ERROR || outType == NULLREGION || outType == 0);
		}
		if (outType != COMPLEXREGION && outType != SIMPLEREGION)
		{
			return false;
		}
		return (outBox.left == inset && outBox.top == inset
			&& outBox.right == (rgnW - inset) && outBox.bottom == (rgnH - inset));
	}

	void ApplyWindowCornerRgn(HWND hwnd, Measure* owner, int width, int height, const BackdropConfig& cfg,
		const wchar_t* reason, bool& hasCustomRgn, int& rgnW, int& rgnH, int& rgnRadiusPx, int& rgnInset)
	{
		if (!hwnd || !IsWindow(hwnd))
		{
			return;
		}

		int targetW = width;
		int targetH = height;
		ResolveRegionDimensions(cfg, width, height, targetW, targetH);

		if (ShouldUseCustomRgn(cfg) && targetW > 0 && targetH > 0)
		{
			int scaledRadius = 0;
			int inset = 0;
			ComputeRgnGeometry(hwnd, targetW, targetH, cfg, scaledRadius, inset);

			if (scaledRadius > 0)
			{
				int rgnRadius = std::max(1, scaledRadius - inset);
				// +1 on right/bottom compensates for GDI CreateRoundRectRgn exclusive edge quirk
				HRGN rgn = CreateRoundRectRgn(inset, inset, targetW + 1 - inset, targetH + 1 - inset,
					rgnRadius * 2, rgnRadius * 2);
				if (rgn)
				{
					int setRes = SetWindowRgn(hwnd, rgn, TRUE);
					if (setRes == 0)
					{
						DeleteObject(rgn);
					}
					else
					{
						hasCustomRgn = true;
						rgnW = targetW;
						rgnH = targetH;
						rgnRadiusPx = scaledRadius;
						rgnInset = inset;
					}
					RECT box{};
					int boxType = GetWindowRgnBox(hwnd, &box);
					if (cfg.debugLog && owner && owner->rm)
					{
						wchar_t extra[160]{};
						swprintf_s(extra, L"r=%d inset=%d rgn=%dx%d setRes=%d boxType=%d box=%ld,%ld,%ld,%ld",
							scaledRadius, inset, targetW, targetH, setRes, boxType, box.left, box.top, box.right, box.bottom);
						LogDebugMsg(owner, hwnd, cfg, L"ApplyRgn", reason, width, height,
							GetWindowDpiSafe(hwnd), extra, true);
					}
					return;
				}
			}
		}

		if (hasCustomRgn)
		{
			int setRes = SetWindowRgn(hwnd, nullptr, TRUE);
			hasCustomRgn = false;
			rgnW = -1;
			rgnH = -1;
			rgnRadiusPx = -1;
			rgnInset = -1;
			if (cfg.debugLog && owner && owner->rm)
			{
				wchar_t extra[64]{};
				swprintf_s(extra, L"cleared setRes=%d", setRes);
				LogDebugMsg(owner, hwnd, cfg, L"ApplyRgn", reason, width, height,
					GetWindowDpiSafe(hwnd), extra, true);
			}
		}
	}

	bool EnsureRegionInSync(HWND hwnd, const wchar_t* reason)
	{
		if (!hwnd || !IsWindow(hwnd))
		{
			return false;
		}

		RECT rc{};
		if (!GetWindowRect(hwnd, &rc))
		{
			return false;
		}
		const int width = rc.right - rc.left;
		const int height = rc.bottom - rc.top;
		const UINT dpi = GetWindowDpiSafe(hwnd);

		Measure* owner = nullptr;
		BackdropConfig cfg{};
		bool hasCustomRgn = false;
		int rgnW = -1, rgnH = -1, rgnRadiusPx = -1, rgnInset = -1;
		int lastW = -1, lastH = -1;

		{
			std::lock_guard<std::mutex> lock(g_windowMutex);
			auto it = g_windowStates.find(hwnd);
			if (it == g_windowStates.end() || !it->second.hasApplied)
			{
				return false;
			}
			owner = it->second.owner;
			cfg = it->second.appliedConfig;
			hasCustomRgn = it->second.hasCustomRgn;
			rgnW = it->second.rgnW;
			rgnH = it->second.rgnH;
			rgnRadiusPx = it->second.rgnRadiusPx;
			rgnInset = it->second.rgnInset;
			lastW = it->second.lastWidth;
			lastH = it->second.lastHeight;
		}

		if (cfg.effectiveType == BackdropType::None)
		{
			return false;
		}

		CheckExpectedSize(owner, hwnd, cfg, width, height);

		int targetW = width;
		int targetH = height;
		ResolveRegionDimensions(cfg, width, height, targetW, targetH);

		const bool expectRgn = ShouldUseCustomRgn(cfg) && targetW > 0 && targetH > 0;
		int targetRadius = 0;
		int targetInset = 0;
		if (expectRgn)
		{
			ComputeRgnGeometry(hwnd, targetW, targetH, cfg, targetRadius, targetInset);
		}

		int boxType = 0;
		RECT box{};
		const bool actualMatches = ActualWindowRgnMatches(hwnd, targetW, targetH, targetInset, expectRgn, boxType, box);
		const bool cacheMatches = (lastW == width && lastH == height)
			&& (!expectRgn || (hasCustomRgn && rgnW == targetW && rgnH == targetH
				&& rgnRadiusPx == targetRadius && rgnInset == targetInset))
			&& (expectRgn || !hasCustomRgn);

		if (actualMatches && cacheMatches)
		{
			return false;
		}

		wchar_t extra[128]{};
		swprintf_s(extra, L"desync actualOk=%d cacheOk=%d prev=%dx%d boxType=%d",
			actualMatches ? 1 : 0, cacheMatches ? 1 : 0, lastW, lastH, boxType);
		LogDebugMsg(owner, hwnd, cfg, L"Sync", reason, width, height, dpi, extra);

		// Re-apply region and WCA accent without SWP_FRAMECHANGED to prevent recursion
		ApplyWindowCornerRgn(hwnd, owner, width, height, cfg, reason,
			hasCustomRgn, rgnW, rgnH, rgnRadiusPx, rgnInset);

		if (cfg.effectiveType == BackdropType::Blur)
		{
			SetWcaAccent(hwnd, AccentState::BlurBehind, cfg.borderFlags, cfg.accentColorAbgr);
		}

		std::lock_guard<std::mutex> lock(g_windowMutex);
		auto it = g_windowStates.find(hwnd);
		if (it != g_windowStates.end() && it->second.owner == owner)
		{
			it->second.hasCustomRgn = hasCustomRgn;
			it->second.rgnW = rgnW;
			it->second.rgnH = rgnH;
			it->second.rgnRadiusPx = rgnRadiusPx;
			it->second.rgnInset = rgnInset;
			it->second.lastWidth = width;
			it->second.lastHeight = height;
			it->second.lastDpi = dpi;
		}
		return true;
	}

	void StartSettleTimer(HWND hwnd, WindowState& state)
	{
		if (!hwnd || !IsWindow(hwnd))
		{
			return;
		}
		if (SetTimer(hwnd, kSettleTimerId, kSettleIntervalMs, nullptr) != 0)
		{
			state.settleTimerActive = true;
			state.settleStableCount = 0;
			state.settleStartTick = GetTickCount64();
		}
	}

	void StopSettleTimer(HWND hwnd, WindowState& state)
	{
		if (state.settleTimerActive)
		{
			if (hwnd && IsWindow(hwnd))
			{
				KillTimer(hwnd, kSettleTimerId);
			}
			state.settleTimerActive = false;
			state.settleStableCount = 0;
		}
	}

	void ApplyBackdropToWindow(HWND hwnd, Measure* owner, const BackdropConfig& cfg,
		bool allowFrameChanged, const wchar_t* reason);

	LRESULT CALLBACK WindowSubclassProc(
		HWND hwnd,
		UINT uMsg,
		WPARAM wParam,
		LPARAM lParam,
		UINT_PTR uIdSubclass,
		DWORD_PTR /*dwRefData*/)
	{
		switch (uMsg)
		{
		case WM_WINDOWPOSCHANGED:
		{
			const auto* wp = reinterpret_cast<const WINDOWPOS*>(lParam);
			if (wp)
			{
				Measure* owner = nullptr;
				BackdropConfig cfg{};
				{
					std::lock_guard<std::mutex> lock(g_windowMutex);
					auto it = g_windowStates.find(hwnd);
					if (it != g_windowStates.end() && it->second.hasApplied)
					{
						owner = it->second.owner;
						cfg = it->second.appliedConfig;
					}
				}
				if (owner && cfg.debugLog && !(wp->flags & SWP_NOSIZE))
				{
					wchar_t extra[64]{};
					swprintf_s(extra, L"flags=0x%X cx=%d cy=%d", wp->flags, wp->cx, wp->cy);
					LogDebugMsg(owner, hwnd, cfg, L"MSG", L"WM_WINDOWPOSCHANGED", wp->cx, wp->cy,
						GetWindowDpiSafe(hwnd), extra);
				}
				if (!(wp->flags & SWP_NOSIZE))
				{
					EnsureRegionInSync(hwnd, L"WM_WINDOWPOSCHANGED");
				}
			}
			break;
		}
		case WM_SIZE:
		{
			EnsureRegionInSync(hwnd, L"WM_SIZE");
			break;
		}
		case WM_DPICHANGED:
		{
			UINT newDpi = HIWORD(wParam);
			Measure* owner = nullptr;
			BackdropConfig cfg{};
			bool shouldUpdate = false;

			{
				std::lock_guard<std::mutex> lock(g_windowMutex);
				auto it = g_windowStates.find(hwnd);
				if (it != g_windowStates.end() && it->second.hasApplied)
				{
					it->second.lastDpi = (newDpi >= 96) ? newDpi : 96;
					owner = it->second.owner;
					cfg = it->second.appliedConfig;
					shouldUpdate = true;
				}
			}

			if (shouldUpdate && owner)
			{
				wchar_t extra[48]{};
				swprintf_s(extra, L"newDpi=%u", newDpi);
				LogDebugMsg(owner, hwnd, cfg, L"MSG", L"WM_DPICHANGED", 0, 0, newDpi, extra, true);
				ApplyBackdropToWindow(hwnd, owner, cfg, false, L"WM_DPICHANGED");
			}
			break;
		}
		case WM_DISPLAYCHANGE:
		case WM_SHOWWINDOW:
		{
			if (uMsg == WM_DISPLAYCHANGE || wParam != 0)
			{
				EnsureRegionInSync(hwnd, (uMsg == WM_DISPLAYCHANGE) ? L"WM_DISPLAYCHANGE" : L"WM_SHOWWINDOW");
			}
			break;
		}
		case WM_TIMER:
		{
			if (wParam == kSettleTimerId)
			{
				bool updated = EnsureRegionInSync(hwnd, L"SettleTimer");
				std::lock_guard<std::mutex> lock(g_windowMutex);
				auto it = g_windowStates.find(hwnd);
				if (it != g_windowStates.end())
				{
					if (updated)
					{
						it->second.settleStableCount = 0;
					}
					else
					{
						++it->second.settleStableCount;
					}
					ULONGLONG elapsed = GetTickCount64() - it->second.settleStartTick;
					if (it->second.settleStableCount >= kSettleStableTicks || elapsed >= kSettleMaxDurationMs)
					{
						StopSettleTimer(hwnd, it->second);
					}
				}
				return 0;
			}
			break;
		}
		case WM_NCDESTROY:
		{
			RemoveWindowSubclass(hwnd, WindowSubclassProc, uIdSubclass);
			std::lock_guard<std::mutex> lock(g_windowMutex);
			auto it = g_windowStates.find(hwnd);
			if (it != g_windowStates.end())
			{
				StopSettleTimer(hwnd, it->second);
				g_windowStates.erase(it);
			}
			break;
		}
		default:
			break;
		}

		return DefSubclassProc(hwnd, uMsg, wParam, lParam);
	}

	void EnsureSubclass(HWND hwnd, WindowState& state)
	{
		if (!state.subclassInstalled && hwnd && IsWindow(hwnd))
		{
			if (SetWindowSubclass(hwnd, WindowSubclassProc, kSubclassId, 0))
			{
				state.subclassInstalled = true;
			}
		}
	}

	void RemoveSubclassIfInstalled(HWND hwnd, WindowState& state)
	{
		if (state.subclassInstalled)
		{
			if (hwnd && IsWindow(hwnd))
			{
				RemoveWindowSubclass(hwnd, WindowSubclassProc, kSubclassId);
			}
			state.subclassInstalled = false;
		}
	}

	void ApplyBackdropToWindow(HWND hwnd, Measure* owner, const BackdropConfig& cfg,
		bool allowFrameChanged, const wchar_t* reason)
	{
		if (!hwnd || !IsWindow(hwnd))
		{
			return;
		}

		RECT rc{};
		GetWindowRect(hwnd, &rc);
		const int width = rc.right - rc.left;
		const int height = rc.bottom - rc.top;
		const UINT dpi = GetWindowDpiSafe(hwnd);

		CheckExpectedSize(owner, hwnd, cfg, width, height);

		WindowState snapshot{};
		{
			std::lock_guard<std::mutex> lock(g_windowMutex);
			WindowState& st = g_windowStates[hwnd];
			st.owner = owner;
			if (cfg.effectiveType != BackdropType::None)
			{
				EnsureSubclass(hwnd, st);
			}
			snapshot = st;
		}

		const bool configChanged = !snapshot.hasApplied || !ConfigEquals(snapshot.appliedConfig, cfg);
		int targetW = width;
		int targetH = height;
		ResolveRegionDimensions(cfg, width, height, targetW, targetH);
		const bool expectRgn = ShouldUseCustomRgn(cfg) && targetW > 0 && targetH > 0;
		int targetRadius = 0;
		int targetInset = 0;
		if (expectRgn)
		{
			ComputeRgnGeometry(hwnd, targetW, targetH, cfg, targetRadius, targetInset);
		}
		int curBoxType = 0;
		RECT curBox{};
		const bool rgnInSync = (cfg.effectiveType == BackdropType::None)
			? (!snapshot.hasCustomRgn)
			: (ActualWindowRgnMatches(hwnd, targetW, targetH, targetInset, expectRgn, curBoxType, curBox)
				&& snapshot.lastWidth == width && snapshot.lastHeight == height
				&& (!expectRgn || (snapshot.hasCustomRgn && snapshot.rgnW == targetW
					&& snapshot.rgnH == targetH && snapshot.rgnRadiusPx == targetRadius
					&& snapshot.rgnInset == targetInset)));

		// Idempotent fast-path: skip WCA/DWM/HRGN writes if config and applied region are unchanged
		if (!configChanged && rgnInSync && snapshot.lastDpi == dpi)
		{
			LogDebugMsg(owner, hwnd, cfg, L"Skip", reason, width, height, dpi, L"idempotent=1");
			return;
		}

		bool stateChanged = configChanged;

		if (cfg.effectiveType == BackdropType::None)
		{
			// 1. Explicitly clear WCA AccentPolicy (zero flags, zero color, zero anim)
			SetWcaAccent(hwnd, AccentState::Disabled, 0, 0x00000000u);

			// 2. Explicitly clear Win11 DWM System Backdrop (also on first apply in case HWND was reused)
			if (IsBuildAtLeast(22621) && (snapshot.modifiedDwmBackdrop || !snapshot.hasApplied))
			{
				SetDwmAttributeInt(hwnd, kDwmwaSystemBackdropType, kDwmsbtNone);
				snapshot.modifiedDwmBackdrop = false;
			}

			// 3. Reset Win11 Corner Preference, Border Color, and Dark Mode if modified
			if (IsBuildAtLeast(22000))
			{
				if (snapshot.modifiedDwmCorner)
				{
					SetDwmAttributeInt(hwnd, kDwmwaWindowCornerPreference, static_cast<int>(CornerPreference::Default));
					snapshot.modifiedDwmCorner = false;
				}
				if (snapshot.modifiedDwmBorder)
				{
					SetDwmAttributeDword(hwnd, kDwmwaBorderColor, kDwmColorDefault);
					snapshot.modifiedDwmBorder = false;
				}
			}
			if (IsBuildAtLeast(19041) && snapshot.modifiedDwmDarkMode)
			{
				SetDwmAttributeInt(hwnd, kDwmwaUseImmersiveDarkMode, 0);
				snapshot.modifiedDwmDarkMode = false;
			}

			// 4. Clear custom HRGN so hit-testing & bounds return to Rainmeter defaults
			if (snapshot.hasCustomRgn)
			{
				SetWindowRgn(hwnd, nullptr, TRUE);
				snapshot.hasCustomRgn = false;
			}

			snapshot.appliedConfig = cfg;
			snapshot.hasApplied = true;

			{
				std::lock_guard<std::mutex> lock(g_windowMutex);
				auto it = g_windowStates.find(hwnd);
				if (it != g_windowStates.end() && it->second.owner == owner)
				{
					StopSettleTimer(hwnd, it->second);
					it->second.appliedConfig = snapshot.appliedConfig;
					it->second.hasApplied = true;
					it->second.hasCustomRgn = false;
					it->second.rgnW = -1;
					it->second.rgnH = -1;
					it->second.rgnRadiusPx = -1;
					it->second.rgnInset = -1;
					it->second.lastWidth = width;
					it->second.lastHeight = height;
					it->second.lastDpi = dpi;
					it->second.modifiedDwmBackdrop = false;
					it->second.modifiedDwmCorner = false;
					it->second.modifiedDwmBorder = false;
					it->second.modifiedDwmDarkMode = false;
				}
			}

			if (allowFrameChanged && stateChanged)
			{
				SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
					SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
			}
			return;
		}

		// Active backdrop path: pure WCA Blur (ACCENT_ENABLE_BLURBEHIND, TranslucentTB-style)
		if (IsBuildAtLeast(22621) && (snapshot.modifiedDwmBackdrop || !snapshot.hasApplied))
		{
			SetDwmAttributeInt(hwnd, kDwmwaSystemBackdropType, kDwmsbtNone);
			snapshot.modifiedDwmBackdrop = false;
		}

		if (cfg.darkMode >= 0 && IsBuildAtLeast(19041))
		{
			if (SUCCEEDED(SetDwmAttributeInt(hwnd, kDwmwaUseImmersiveDarkMode, cfg.darkMode ? 1 : 0)))
			{
				snapshot.modifiedDwmDarkMode = true;
			}
		}

		// Toggle disabled first only when changing between active WCA states
		if (snapshot.hasApplied && snapshot.appliedConfig.effectiveType != cfg.effectiveType)
		{
			SetWcaAccent(hwnd, AccentState::Disabled, 0, 0x00000000u);
		}
		SetWcaAccent(hwnd, AccentState::BlurBehind, cfg.borderFlags, cfg.accentColorAbgr);

		// Windows 11 corner hygiene: suppress DWM 8px curve & border when custom HRGN is active or radius==0 (F5)
		if (IsBuildAtLeast(22000))
		{
			const bool useRgn = ShouldUseCustomRgn(cfg);
			CornerPreference targetCorner = cfg.cornerPreference;
			if (useRgn)
			{
				targetCorner = CornerPreference::None; // DWMWCP_DONOTROUND prevents double curve & 8px shadow
			}
			else if (!cfg.cornerExplicit)
			{
				// F5: force DWMWCP_DONOTROUND when CornerRadius==0 so NotRound is truly square
				targetCorner = (cfg.cornerRadius > 0) ? CornerPreference::Round : CornerPreference::None;
			}

			if (targetCorner != CornerPreference::Default || snapshot.modifiedDwmCorner)
			{
				if (SUCCEEDED(SetDwmAttributeInt(hwnd, kDwmwaWindowCornerPreference, static_cast<int>(targetCorner))))
				{
					snapshot.modifiedDwmCorner = (targetCorner != CornerPreference::Default);
				}
			}

			const bool suppressBorder = useRgn && !cfg.borderColorExplicit;
			if (cfg.borderColorExplicit || suppressBorder || snapshot.modifiedDwmBorder)
			{
				DWORD targetBorder = cfg.borderColorExplicit
					? cfg.borderColor
					: (suppressBorder ? kDwmColorNone : kDwmColorDefault);
				if (SUCCEEDED(SetDwmAttributeDword(hwnd, kDwmwaBorderColor, targetBorder)))
				{
					snapshot.modifiedDwmBorder = (cfg.borderColorExplicit || suppressBorder);
				}
			}
		}

		ApplyWindowCornerRgn(hwnd, owner, width, height, cfg, reason,
			snapshot.hasCustomRgn, snapshot.rgnW, snapshot.rgnH, snapshot.rgnRadiusPx, snapshot.rgnInset);

		snapshot.appliedConfig = cfg;
		snapshot.hasApplied = true;

		{
			std::lock_guard<std::mutex> lock(g_windowMutex);
			auto it = g_windowStates.find(hwnd);
			if (it != g_windowStates.end() && it->second.owner == owner)
			{
				it->second.appliedConfig = snapshot.appliedConfig;
				it->second.hasApplied = true;
				it->second.hasCustomRgn = snapshot.hasCustomRgn;
				it->second.rgnW = snapshot.rgnW;
				it->second.rgnH = snapshot.rgnH;
				it->second.rgnRadiusPx = snapshot.rgnRadiusPx;
				it->second.rgnInset = snapshot.rgnInset;
				it->second.lastWidth = width;
				it->second.lastHeight = height;
				it->second.lastDpi = dpi;
				it->second.modifiedDwmBackdrop = snapshot.modifiedDwmBackdrop;
				it->second.modifiedDwmCorner = snapshot.modifiedDwmCorner;
				it->second.modifiedDwmBorder = snapshot.modifiedDwmBorder;
				it->second.modifiedDwmDarkMode = snapshot.modifiedDwmDarkMode;
			}
		}

		if (allowFrameChanged && stateChanged)
		{
			SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
				SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
		}
	}

	// -------------------------------------------------------------------------
	// String & Color parsing helpers
	// -------------------------------------------------------------------------
	std::wstring Trim(std::wstring s)
	{
		auto notSpace = [](wchar_t ch) { return !std::iswspace(ch); };
		s.erase(s.begin(), std::find_if(s.begin(), s.end(), notSpace));
		s.erase(std::find_if(s.rbegin(), s.rend(), notSpace).base(), s.end());
		return s;
	}

	bool EqualsIgnoreCase(const std::wstring& a, const wchar_t* b)
	{
		return _wcsicmp(a.c_str(), b) == 0;
	}

	const wchar_t* BackdropTypeToString(BackdropType type)
	{
		switch (type)
		{
		case BackdropType::None: return L"None";
		case BackdropType::Blur: return L"Blur";
		case BackdropType::Acrylic: return L"Acrylic";
		case BackdropType::Mica: return L"Mica";
		case BackdropType::MicaAlt: return L"MicaAlt";
		case BackdropType::SystemAcrylic: return L"SystemAcrylic";
		default: return L"None";
		}
	}

	bool ParseHexByte(const std::wstring& str, size_t offset, uint8_t& out)
	{
		if (offset + 2 > str.size())
		{
			return false;
		}
		wchar_t buf[3] = { str[offset], str[offset + 1], L'\0' };
		wchar_t* endPtr = nullptr;
		unsigned long val = wcstoul(buf, &endPtr, 16);
		if (endPtr != buf + 2 || val > 255)
		{
			return false;
		}
		out = static_cast<uint8_t>(val);
		return true;
	}

	// Parses "R,G,B", "R,G,B,A", "RRGGBB", "RRGGBBAA", "#RRGGBB", "#RRGGBBAA"
	bool ParseColorRgba(const std::wstring& raw, uint8_t& r, uint8_t& g, uint8_t& b, int& aOut)
	{
		std::wstring s = Trim(raw);
		if (s.empty())
		{
			return false;
		}

		// Comma-separated decimal format: R,G,B or R,G,B,A
		if (s.find(L',') != std::wstring::npos)
		{
			int parts[4] = { 0, 0, 0, -1 };
			int count = 0;
			size_t start = 0;

			while (start <= s.size() && count < 4)
			{
				size_t comma = s.find(L',', start);
				std::wstring token = (comma == std::wstring::npos)
					? s.substr(start)
					: s.substr(start, comma - start);
				token = Trim(token);
				if (token.empty())
				{
					return false;
				}
				wchar_t* endPtr = nullptr;
				long val = wcstol(token.c_str(), &endPtr, 10);
				if (*endPtr != L'\0' || val < 0 || val > 255)
				{
					return false;
				}
				parts[count++] = static_cast<int>(val);
				if (comma == std::wstring::npos)
				{
					break;
				}
				start = comma + 1;
			}

			if (count < 3)
			{
				return false;
			}

			r = static_cast<uint8_t>(parts[0]);
			g = static_cast<uint8_t>(parts[1]);
			b = static_cast<uint8_t>(parts[2]);
			aOut = (count == 4) ? parts[3] : -1;
			return true;
		}

		// Hex format: optional '#' + 6 or 8 hex digits (RRGGBB or RRGGBBAA)
		if (s[0] == L'#')
		{
			s.erase(0, 1);
		}
		if (s.size() != 6 && s.size() != 8)
		{
			return false;
		}

		uint8_t rr = 0, gg = 0, bb = 0, aa = 0;
		if (!ParseHexByte(s, 0, rr) || !ParseHexByte(s, 2, gg) || !ParseHexByte(s, 4, bb))
		{
			return false;
		}
		r = rr;
		g = gg;
		b = bb;
		if (s.size() == 8)
		{
			if (!ParseHexByte(s, 6, aa))
			{
				return false;
			}
			aOut = static_cast<int>(aa);
		}
		else
		{
			aOut = -1;
		}
		return true;
	}

	int ParseBorders(const std::wstring& raw, void* rm, bool& warned)
	{
		std::wstring s = Trim(raw);
		if (s.empty())
		{
			return BorderNone;
		}

		int borders = BorderNone;
		size_t start = 0;
		while (start <= s.size())
		{
			size_t pipe = s.find(L'|', start);
			std::wstring token = Trim((pipe == std::wstring::npos)
				? s.substr(start)
				: s.substr(start, pipe - start));

			if (!token.empty())
			{
				if (EqualsIgnoreCase(token, L"TOP")) borders |= BorderTop;
				else if (EqualsIgnoreCase(token, L"LEFT")) borders |= BorderLeft;
				else if (EqualsIgnoreCase(token, L"RIGHT")) borders |= BorderRight;
				else if (EqualsIgnoreCase(token, L"BOTTOM")) borders |= BorderBottom;
				else if (EqualsIgnoreCase(token, L"ALL")) borders |= BorderAll;
				else if (EqualsIgnoreCase(token, L"NONE"))
				{
					borders = BorderNone;
					break;
				}
				else if (!warned)
				{
					RmLogF(rm, LOG_WARNING, L"GlassBackdrop: Unknown Border token '%s'.", token.c_str());
					warned = true;
				}
			}

			if (pipe == std::wstring::npos)
			{
				break;
			}
			start = pipe + 1;
		}
		return borders;
	}

	BackdropType ResolveEffectiveType(BackdropType requested, void* rm, bool& warned)
	{
		if (requested == BackdropType::None)
		{
			return BackdropType::None;
		}

		if (!IsWin10OrGreater())
		{
			if (!warned)
			{
				RmLogF(rm, LOG_WARNING, L"GlassBackdrop: Backdrop effects require Windows 10 or Windows 11.");
				warned = true;
			}
			return BackdropType::None;
		}

		// Pure Blur pipeline: map Acrylic/Mica/MicaAlt/SystemAcrylic to ACCENT_ENABLE_BLURBEHIND
		// so legacy configs never trigger rectangular WCA Acrylic or Win11 DWM backdrop halos.
		if (requested != BackdropType::Blur)
		{
			if (!warned && rm)
			{
				RmLogF(rm, LOG_NOTICE,
					L"GlassBackdrop: '%s' mapped to pure Blur (ACCENT_ENABLE_BLURBEHIND).",
					BackdropTypeToString(requested));
				warned = true;
			}
		}
		return BackdropType::Blur;
	}

	// Helper: read primary key, falling back to Backdrop*-prefixed alias if primary is omitted
	std::wstring ReadStringAlias(void* rm, const wchar_t* primary, const wchar_t* alias, const wchar_t* defVal)
	{
		std::wstring val = Trim(RmReadString(rm, primary, L""));
		if (!val.empty()) return val;
		val = Trim(RmReadString(rm, alias, L""));
		if (!val.empty()) return val;
		return defVal ? defVal : L"";
	}

	int ReadIntAlias(void* rm, const wchar_t* primary, const wchar_t* alias, int defVal)
	{
		std::wstring val = Trim(RmReadString(rm, primary, L""));
		if (val.empty())
		{
			val = Trim(RmReadString(rm, alias, L""));
		}
		if (val.empty())
		{
			return defVal;
		}
		return RmReadInt(rm, primary, RmReadInt(rm, alias, defVal));
	}

	BackdropConfig ReadMeasureConfig(Measure* m, void* rm)
	{
		BackdropConfig cfg{};
		cfg.debugLog = (RmReadInt(rm, L"DebugLog", 0) != 0);

		// 1. Type (supports Type or BackdropType)
		std::wstring typeStr = ReadStringAlias(rm, L"Type", L"BackdropType", L"Blur");
		if (EqualsIgnoreCase(typeStr, L"NONE") || EqualsIgnoreCase(typeStr, L"OFF") || EqualsIgnoreCase(typeStr, L"DISABLED"))
		{
			cfg.requestedType = BackdropType::None;
		}
		else if (EqualsIgnoreCase(typeStr, L"BLUR"))
		{
			cfg.requestedType = BackdropType::Blur;
		}
		else if (EqualsIgnoreCase(typeStr, L"ACRYLIC"))
		{
			cfg.requestedType = BackdropType::Acrylic;
		}
		else if (EqualsIgnoreCase(typeStr, L"MICA"))
		{
			cfg.requestedType = BackdropType::Mica;
		}
		else if (EqualsIgnoreCase(typeStr, L"MICAALT") || EqualsIgnoreCase(typeStr, L"TABBED"))
		{
			cfg.requestedType = BackdropType::MicaAlt;
		}
		else if (EqualsIgnoreCase(typeStr, L"SYSTEMACRYLIC") || EqualsIgnoreCase(typeStr, L"DWMACRYLIC"))
		{
			cfg.requestedType = BackdropType::SystemAcrylic;
		}
		else
		{
			if (!m->warnedParseError)
			{
				RmLogF(rm, LOG_WARNING, L"GlassBackdrop: Unknown Type '%s', defaulting to Blur.", typeStr.c_str());
				m->warnedParseError = true;
			}
			cfg.requestedType = BackdropType::Blur;
		}

		// 2. Enable / legacy BlurEnabled
		const int enabled = RmReadInt(rm, L"Enabled", 1);
		const int legacyEnabled = RmReadInt(rm, L"BlurEnabled", 1);
		cfg.enabled = (enabled != 0) && (legacyEnabled != 0);

		// 3. Strength (0-100) / Opacity (0-255) / Color (RGB or RGBA)
		const int strength = ReadIntAlias(rm, L"Strength", L"BackdropStrength", -1);
		const int opacity = RmReadInt(rm, L"Opacity", -1);
		std::wstring colorStr = ReadStringAlias(rm, L"Color", L"BackdropColor", L"");
		if (colorStr.empty())
		{
			colorStr = Trim(RmReadString(rm, L"Tint", L""));
		}

		uint8_t r = 0, g = 0, b = 0;
		int colorAlpha = -1;
		bool hasColor = false;
		if (!colorStr.empty())
		{
			hasColor = ParseColorRgba(colorStr, r, g, b, colorAlpha);
			if (!hasColor && !m->warnedParseError)
			{
				RmLogF(rm, LOG_WARNING, L"GlassBackdrop: Invalid Color '%s'. Expected R,G,B[,A] or RRGGBB[AA].", colorStr.c_str());
				m->warnedParseError = true;
			}
		}

		// 4. Borders (WCA)
		std::wstring borderStr = RmReadString(rm, L"Border", L"");
		cfg.borderFlags = ParseBorders(borderStr, rm, m->warnedParseError);

		// 5. Win11 Corner Preference & Custom HRGN CornerRadius
		std::wstring cornerStr = Trim(RmReadString(rm, L"Corner", L""));
		if (!cornerStr.empty())
		{
			cfg.cornerExplicit = true;
			if (EqualsIgnoreCase(cornerStr, L"NONE") || EqualsIgnoreCase(cornerStr, L"SQUARE"))
			{
				cfg.cornerPreference = CornerPreference::None;
			}
			else if (EqualsIgnoreCase(cornerStr, L"ROUND"))
			{
				cfg.cornerPreference = CornerPreference::Round;
			}
			else if (EqualsIgnoreCase(cornerStr, L"ROUNDSMALL") || EqualsIgnoreCase(cornerStr, L"SMALL"))
			{
				cfg.cornerPreference = CornerPreference::RoundSmall;
			}
			else
			{
				cfg.cornerPreference = CornerPreference::Default;
			}
		}

		cfg.cornerRadius = std::max(0, ReadIntAlias(rm, L"CornerRadius", L"BackdropCornerRadius", 32));
		cfg.regionInset = RmReadInt(rm, L"RegionInset", -1);
		cfg.dpiScale = (RmReadInt(rm, L"DpiScale", 1) != 0);

		std::wstring expectedStr = Trim(RmReadString(rm, L"ExpectedSize", L""));
		if (!expectedStr.empty())
		{
			int ew = 0, eh = 0;
			if (swscanf_s(expectedStr.c_str(), L"%dx%d", &ew, &eh) == 2
				|| swscanf_s(expectedStr.c_str(), L"%dX%d", &ew, &eh) == 2)
			{
				cfg.expectedWidth = std::max(0, ew);
				cfg.expectedHeight = std::max(0, eh);
			}
		}

		std::wstring clipStr = Trim(RmReadString(rm, L"ClipMode", L"Region"));
		if (EqualsIgnoreCase(clipStr, L"AUTO"))
		{
			cfg.clipMode = ClipMode::Auto;
		}
		else if (EqualsIgnoreCase(clipStr, L"NONE") || EqualsIgnoreCase(clipStr, L"OFF") || EqualsIgnoreCase(clipStr, L"DISABLED"))
		{
			cfg.clipMode = ClipMode::None;
		}
		else
		{
			cfg.clipMode = ClipMode::Region;
		}

		// 6. Win11 BorderColor (Default | None | R,G,B | RRGGBB)
		std::wstring borderColorStr = ReadStringAlias(rm, L"BorderColor", L"BackdropBorderColor", L"");
		if (!borderColorStr.empty())
		{
			if (EqualsIgnoreCase(borderColorStr, L"NONE"))
			{
				cfg.borderColor = kDwmColorNone;
				cfg.borderColorExplicit = true;
			}
			else if (EqualsIgnoreCase(borderColorStr, L"DEFAULT"))
			{
				cfg.borderColor = kDwmColorDefault;
				cfg.borderColorExplicit = false;
			}
			else
			{
				uint8_t br = 0, bg = 0, bb = 0;
				int ba = -1;
				if (ParseColorRgba(borderColorStr, br, bg, bb, ba))
				{
					cfg.borderColor = (static_cast<uint32_t>(bb) << 16)
						| (static_cast<uint32_t>(bg) << 8)
						| static_cast<uint32_t>(br);
					cfg.borderColorExplicit = true;
				}
			}
		}

		// 7. Win10/11 Dark Mode hint (-1 = untouched, 0 = light, 1 = dark)
		cfg.darkMode = RmReadInt(rm, L"DarkMode", -1);

		// 8. True Off / Zero State checks (preserve parsed corner/color metadata for Enable bang)
		bool zeroStrength = (strength == 0) || (opacity == 0) || (hasColor && colorAlpha == 0);
		if (!cfg.enabled || cfg.requestedType == BackdropType::None || zeroStrength)
		{
			cfg.effectiveType = BackdropType::None;
			cfg.accentColorAbgr = (static_cast<uint32_t>(b) << 16)
				| (static_cast<uint32_t>(g) << 8)
				| static_cast<uint32_t>(r);
			cfg.borderFlags = BorderNone;
			return cfg;
		}

		// Resolve straight alpha [1..255]
		int resolvedAlpha = 1;
		if (opacity > 0)
		{
			resolvedAlpha = std::clamp(opacity, 1, 255);
		}
		else if (strength > 0)
		{
			resolvedAlpha = std::clamp(
				static_cast<int>(std::lround(static_cast<double>(strength) * 255.0 / 100.0)),
				1, 255);
		}
		else if (hasColor && colorAlpha > 0)
		{
			resolvedAlpha = std::clamp(colorAlpha, 1, 255);
		}
		else if (hasColor)
		{
			resolvedAlpha = 160;
		}

		cfg.accentColorAbgr = (static_cast<uint32_t>(resolvedAlpha) << 24)
			| (static_cast<uint32_t>(b) << 16)
			| (static_cast<uint32_t>(g) << 8)
			| static_cast<uint32_t>(r);

		// 9. Resolve against OS build
		cfg.effectiveType = ResolveEffectiveType(cfg.requestedType, rm, m->warnedBuildFallback);
		return cfg;
	}
} // namespace

// =============================================================================
// Rainmeter Plugin Exports (exported via GlassBackdrop.def to avoid LNK4197)
// =============================================================================

EXTERN_C void Initialize(void** data, void* rm)
{
	AcquireApis();
	auto* m = new Measure();
	m->skin = RmGetSkinWindow(rm);
	*data = m;
}

EXTERN_C void Reload(void* data, void* rm, double* /*maxValue*/)
{
	auto* m = static_cast<Measure*>(data);
	if (!m)
	{
		return;
	}

	m->rm = rm;
	m->skin = RmGetSkinWindow(rm);
	m->config = ReadMeasureConfig(m, rm);
	m->isActive = (m->config.effectiveType != BackdropType::None);
	m->statusString = BackdropTypeToString(m->config.effectiveType);

	ApplyBackdropToWindow(m->skin, m, m->config, true, L"Reload");
	if (m->isActive)
	{
		EnsureRegionInSync(m->skin, L"ReloadPost");
		std::lock_guard<std::mutex> lock(g_windowMutex);
		auto it = g_windowStates.find(m->skin);
		if (it != g_windowStates.end() && it->second.owner == m)
		{
			StartSettleTimer(m->skin, it->second);
		}
	}

	if (m->config.debugLog)
	{
		RECT rc{};
		if (m->skin && IsWindow(m->skin))
		{
			GetWindowRect(m->skin, &rc);
		}
		wchar_t extra[128]{};
		swprintf_s(extra, L"Type=%s CornerRadius=%d ClipMode=%d Inset=%d",
			m->statusString.c_str(), m->config.cornerRadius,
			static_cast<int>(m->config.clipMode), m->config.regionInset);
		LogDebugMsg(m, m->skin, m->config, L"Reload", L"Reload",
			rc.right - rc.left, rc.bottom - rc.top, GetWindowDpiSafe(m->skin), extra, true);
	}
}

EXTERN_C double Update(void* data)
{
	auto* m = static_cast<Measure*>(data);
	if (!m)
	{
		return 0.0;
	}

	if (m->isActive && m->skin && IsWindow(m->skin))
	{
		EnsureRegionInSync(m->skin, L"Update");
	}

	return m->isActive ? 1.0 : 0.0;
}

EXTERN_C LPCWSTR GetString(void* data)
{
	const auto* m = static_cast<const Measure*>(data);
	return m ? m->statusString.c_str() : L"";
}

EXTERN_C void ExecuteBang(void* data, LPCWSTR args)
{
	auto* m = static_cast<Measure*>(data);
	if (!m || !args)
	{
		return;
	}

	std::wstring cmd = Trim(args);
	if (cmd.empty())
	{
		return;
	}

	if (EqualsIgnoreCase(cmd, L"ENABLE") || EqualsIgnoreCase(cmd, L"ENABLEBLUR"))
	{
		BackdropConfig cfg = m->config;
		if (cfg.requestedType == BackdropType::None)
		{
			cfg.requestedType = BackdropType::Blur;
		}
		if ((cfg.accentColorAbgr & 0xFF000000u) == 0)
		{
			cfg.accentColorAbgr = (cfg.accentColorAbgr & 0x00FFFFFFu) | 0x01000000u;
		}
		bool dummyWarn = m->warnedBuildFallback;
		cfg.effectiveType = ResolveEffectiveType(cfg.requestedType, nullptr, dummyWarn);
		m->isActive = (cfg.effectiveType != BackdropType::None);
		m->statusString = BackdropTypeToString(cfg.effectiveType);
		ApplyBackdropToWindow(m->skin, m, cfg, true, L"BangEnable");
	}
	else if (EqualsIgnoreCase(cmd, L"DISABLE") || EqualsIgnoreCase(cmd, L"DISABLEBLUR"))
	{
		BackdropConfig offCfg = m->config;
		offCfg.effectiveType = BackdropType::None;
		offCfg.accentColorAbgr = 0x00000000u;
		offCfg.borderFlags = BorderNone;
		m->isActive = false;
		m->statusString = L"None";
		ApplyBackdropToWindow(m->skin, m, offCfg, true, L"BangDisable");
	}
	else if (EqualsIgnoreCase(cmd, L"TOGGLE") || EqualsIgnoreCase(cmd, L"TOGGLEBLUR"))
	{
		if (m->isActive)
		{
			ExecuteBang(data, L"Disable");
		}
		else
		{
			ExecuteBang(data, L"Enable");
		}
	}
	else if (EqualsIgnoreCase(cmd, L"REFRESH") || EqualsIgnoreCase(cmd, L"REAPPLY"))
	{
		BackdropConfig cfg = m->config;
		if (!m->isActive)
		{
			cfg.effectiveType = BackdropType::None;
		}
		ApplyBackdropToWindow(m->skin, m, cfg, true, L"BangRefresh");
	}
}

EXTERN_C void Finalize(void* data)
{
	auto* m = static_cast<Measure*>(data);
	if (m)
	{
		HWND hwnd = m->skin;
		bool shouldCleanupWindow = false;
		{
			std::lock_guard<std::mutex> lock(g_windowMutex);
			auto it = g_windowStates.find(hwnd);
			// Only clear the window if a newer measure (e.g., during !Refresh) hasn't claimed it
			if (it != g_windowStates.end() && it->second.owner == m)
			{
				shouldCleanupWindow = true;
			}
			m->rm = nullptr;
		}

		if (shouldCleanupWindow && hwnd && IsWindow(hwnd))
		{
			BackdropConfig offCfg{};
			offCfg.effectiveType = BackdropType::None;
			ApplyBackdropToWindow(hwnd, m, offCfg, false, L"Finalize");

			std::lock_guard<std::mutex> lock(g_windowMutex);
			auto it = g_windowStates.find(hwnd);
			if (it != g_windowStates.end() && it->second.owner == m)
			{
				StopSettleTimer(hwnd, it->second);
				RemoveSubclassIfInstalled(hwnd, it->second);
				g_windowStates.erase(it);
			}
		}

		delete m;
	}

	ReleaseApis();
}

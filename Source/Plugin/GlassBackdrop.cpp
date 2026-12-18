#include "GlassBackdrop.h"
#include "../API/RainmeterAPI.h"

#include <CommCtrl.h>
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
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
	// Windows 10/11 DWM attribute & message constants (SDK-version independent)
	// -------------------------------------------------------------------------
	constexpr DWORD kDwmwaUseImmersiveDarkMode = 20;
	constexpr DWORD kDwmwaWindowCornerPreference = 33;
	constexpr DWORD kDwmwaBorderColor = 34;
	constexpr DWORD kDwmwaSystemBackdropType = 38;

	constexpr DWORD kDwmColorDefault = 0xFFFFFFFFu;
	constexpr DWORD kDwmColorNone = 0xFFFFFFFEu;

	constexpr int kDwmsbtNone = 1;
	constexpr int kDwmsbtMainWindow = 2;       // Mica
	constexpr int kDwmsbtTransientWindow = 3;  // System Acrylic
	constexpr int kDwmsbtTabbedWindow = 4;     // MicaAlt

	constexpr UINT kMsgDwmCompositionChanged = 0x031Eu; // WM_DWMCOMPOSITIONCHANGED

	using PfnSetWindowCompositionAttribute = BOOL(WINAPI*)(HWND, WINDOWCOMPOSITIONATTRIBDATA*);
	using PfnDwmSetWindowAttribute = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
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
	// Gated diagnostic logger (emits LOG_NOTICE only when DebugLog=1)
	// -------------------------------------------------------------------------
	void LogDebug(const Measure* m, const wchar_t* fmt, ...)
	{
		if (!m || !m->config.debugLog || !fmt)
		{
			return;
		}

		wchar_t buf[512]{};
		va_list args;
		va_start(args, fmt);
		_vsnwprintf_s(buf, _TRUNCATE, fmt, args);
		va_end(args);

		if (m->rm)
		{
			RmLog(m->rm, LOG_NOTICE, buf);
		}
		else
		{
			RmLog(LOG_NOTICE, buf);
		}
	}

	// -------------------------------------------------------------------------
	// Thread-safe dynamic API loader & OS build detection
	// -------------------------------------------------------------------------
	std::mutex g_apiMutex;
	int g_apiRefCount = 0;
	HMODULE g_user32 = nullptr;
	HMODULE g_dwmapi = nullptr;
	PfnSetWindowCompositionAttribute g_setWindowCompositionAttribute = nullptr;
	PfnDwmSetWindowAttribute g_dwmSetWindowAttribute = nullptr;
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

	void GetWindowBoundsSafe(HWND hwnd, int& width, int& height)
	{
		width = 0;
		height = 0;
		if (!hwnd || !IsWindow(hwnd))
		{
			return;
		}

		RECT wr{};
		if (GetWindowRect(hwnd, &wr))
		{
			width = std::max(0, static_cast<int>(wr.right - wr.left));
			height = std::max(0, static_cast<int>(wr.bottom - wr.top));
		}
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
	// Per-HWND ownership, reentrancy guard, & geometry cache
	// -------------------------------------------------------------------------
	struct WindowState
	{
		Measure* owner = nullptr;
		BackdropConfig appliedConfig{};
		bool hasApplied = false;
		bool hasCustomRgn = false;
		int appliedRgnRadius = 0;
		bool modifiedDwmCorner = false;
		bool modifiedDwmBorder = false;
		bool modifiedDwmBackdrop = false;
		bool modifiedDwmDarkMode = false;
		bool applying = false;
		int lastWidth = -1;
		int lastHeight = -1;
		UINT lastDpi = 96;
	};

	std::mutex g_windowMutex;
	std::unordered_map<HWND, WindowState> g_windowStates;

	struct ApplyingGuard
	{
		HWND hwnd;
		bool acquired = false;

		explicit ApplyingGuard(HWND h) : hwnd(h) {}
		~ApplyingGuard()
		{
			if (acquired)
			{
				std::lock_guard<std::mutex> lock(g_windowMutex);
				auto it = g_windowStates.find(hwnd);
				if (it != g_windowStates.end())
				{
					it->second.applying = false;
				}
			}
		}
	};

	void ApplyWindowCornerRgn(
		HWND hwnd,
		int width,
		int height,
		const BackdropConfig& cfg,
		const Measure* logMeasure,
		bool& hasCustomRgn,
		int& appliedRgnRadius)
	{
		if (!hwnd || !IsWindow(hwnd))
		{
			return;
		}

		if (cfg.effectiveType != BackdropType::None && cfg.cornerRadius > 0 && width > 0 && height > 0)
		{
			UINT dpi = GetWindowDpiSafe(hwnd);
			double scale = cfg.dpiScale ? (static_cast<double>(dpi) / 96.0) : 1.0;
			int scaledRadius = static_cast<int>(std::lround(static_cast<double>(cfg.cornerRadius) * scale));
			int maxRadius = std::min(width, height) / 2;
			scaledRadius = std::clamp(scaledRadius, 0, maxRadius);

			if (scaledRadius > 0)
			{
				// +1 on right/bottom ensures GDI CreateRoundRectRgn covers [0, width-1] x [0, height-1]
				HRGN rgn = CreateRoundRectRgn(0, 0, width + 1, height + 1, scaledRadius * 2, scaledRadius * 2);
				if (rgn)
				{
					if (SetWindowRgn(hwnd, rgn, TRUE) == 0)
					{
						DeleteObject(rgn);
						LogDebug(logMeasure, L"GlassBackdrop: SetWindowRgn failed (%dx%d, r=%d).", width, height, scaledRadius);
					}
					else
					{
						hasCustomRgn = true;
						appliedRgnRadius = scaledRadius;
						LogDebug(logMeasure, L"GlassBackdrop: SetWindowRgn applied (%dx%d, dpi=%u, r=%d).", width, height, dpi, scaledRadius);
					}
					return;
				}
			}
		}

		if (hasCustomRgn)
		{
			SetWindowRgn(hwnd, nullptr, TRUE);
			hasCustomRgn = false;
			appliedRgnRadius = 0;
			LogDebug(logMeasure, L"GlassBackdrop: SetWindowRgn cleared.");
		}
	}

	void ApplyBackdropToWindow(HWND hwnd, Measure* owner, const BackdropConfig& cfg, bool allowFrameChanged, const wchar_t* reason);

	LRESULT CALLBACK WindowSubclassProc(
		HWND hwnd,
		UINT uMsg,
		WPARAM wParam,
		LPARAM lParam,
		UINT_PTR uIdSubclass,
		DWORD_PTR dwRefData)
	{
		Measure* selfMeasure = reinterpret_cast<Measure*>(dwRefData);

		switch (uMsg)
		{
		case WM_WINDOWPOSCHANGED:
		{
			const auto* wp = reinterpret_cast<const WINDOWPOS*>(lParam);
			if (wp && !(wp->flags & SWP_NOSIZE))
			{
				Measure* owner = nullptr;
				BackdropConfig cfg{};
				bool shouldUpdate = false;

				{
					std::lock_guard<std::mutex> lock(g_windowMutex);
					auto it = g_windowStates.find(hwnd);
					if (it != g_windowStates.end()
						&& it->second.owner == selfMeasure
						&& !it->second.applying
						&& it->second.hasApplied
						&& it->second.appliedConfig.effectiveType != BackdropType::None)
					{
						if (wp->cx != it->second.lastWidth || wp->cy != it->second.lastHeight)
						{
							owner = it->second.owner;
							cfg = it->second.appliedConfig;
							shouldUpdate = true;
						}
					}
				}

				if (shouldUpdate && owner)
				{
					ApplyBackdropToWindow(hwnd, owner, cfg, true, L"WM_WINDOWPOSCHANGED");
				}
			}
			break;
		}
		case WM_SIZE:
		{
			if (wParam != SIZE_MINIMIZED)
			{
				int width = 0;
				int height = 0;
				GetWindowBoundsSafe(hwnd, width, height);

				Measure* owner = nullptr;
				BackdropConfig cfg{};
				bool shouldUpdate = false;

				{
					std::lock_guard<std::mutex> lock(g_windowMutex);
					auto it = g_windowStates.find(hwnd);
					if (it != g_windowStates.end()
						&& it->second.owner == selfMeasure
						&& !it->second.applying
						&& it->second.hasApplied
						&& it->second.appliedConfig.effectiveType != BackdropType::None)
					{
						if (width != it->second.lastWidth || height != it->second.lastHeight)
						{
							owner = it->second.owner;
							cfg = it->second.appliedConfig;
							shouldUpdate = true;
						}
					}
				}

				if (shouldUpdate && owner)
				{
					ApplyBackdropToWindow(hwnd, owner, cfg, true, L"WM_SIZE");
				}
			}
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
				if (it != g_windowStates.end()
					&& it->second.owner == selfMeasure
					&& !it->second.applying
					&& it->second.hasApplied)
				{
					it->second.lastDpi = (newDpi >= 96) ? newDpi : 96;
					owner = it->second.owner;
					cfg = it->second.appliedConfig;
					shouldUpdate = true;
				}
			}

			if (shouldUpdate && owner)
			{
				ApplyBackdropToWindow(hwnd, owner, cfg, true, L"WM_DPICHANGED");
			}
			break;
		}
		case kMsgDwmCompositionChanged:
		{
			Measure* owner = nullptr;
			BackdropConfig cfg{};
			bool shouldUpdate = false;

			{
				std::lock_guard<std::mutex> lock(g_windowMutex);
				auto it = g_windowStates.find(hwnd);
				if (it != g_windowStates.end()
					&& it->second.owner == selfMeasure
					&& !it->second.applying
					&& it->second.hasApplied
					&& it->second.appliedConfig.effectiveType != BackdropType::None)
				{
					owner = it->second.owner;
					cfg = it->second.appliedConfig;
					shouldUpdate = true;
				}
			}

			if (shouldUpdate && owner)
			{
				ApplyBackdropToWindow(hwnd, owner, cfg, true, L"WM_DWMCOMPOSITIONCHANGED");
			}
			break;
		}
		case WM_NCDESTROY:
		{
			RemoveWindowSubclass(hwnd, WindowSubclassProc, uIdSubclass);
			std::lock_guard<std::mutex> lock(g_windowMutex);
			auto it = g_windowStates.find(hwnd);
			if (it != g_windowStates.end() && it->second.owner == selfMeasure)
			{
				g_windowStates.erase(it);
			}
			break;
		}
		default:
			break;
		}

		return DefSubclassProc(hwnd, uMsg, wParam, lParam);
	}

	void EnsureMeasureSubclass(HWND hwnd, Measure* owner)
	{
		if (hwnd && owner && IsWindow(hwnd))
		{
			// Unique subclass ID per Measure* prevents stale Finalize from removing a newer measure's hook
			SetWindowSubclass(
				hwnd,
				WindowSubclassProc,
				reinterpret_cast<UINT_PTR>(owner),
				reinterpret_cast<DWORD_PTR>(owner));
		}
	}

	void RemoveMeasureSubclass(HWND hwnd, Measure* owner)
	{
		if (hwnd && owner && IsWindow(hwnd))
		{
			RemoveWindowSubclass(hwnd, WindowSubclassProc, reinterpret_cast<UINT_PTR>(owner));
		}
	}

	void ApplyBackdropToWindow(HWND hwnd, Measure* owner, const BackdropConfig& cfg, bool allowFrameChanged, const wchar_t* reason)
	{
		if (!hwnd || !IsWindow(hwnd))
		{
			return;
		}

		int width = 0;
		int height = 0;
		GetWindowBoundsSafe(hwnd, width, height);
		const UINT dpi = GetWindowDpiSafe(hwnd);

		ApplyingGuard guard(hwnd);
		WindowState snapshot{};
		{
			std::lock_guard<std::mutex> lock(g_windowMutex);
			WindowState& st = g_windowStates[hwnd];
			if (st.applying)
			{
				return;
			}
			st.applying = true;
			guard.acquired = true;

			st.owner = owner;
			if (cfg.effectiveType != BackdropType::None && owner)
			{
				EnsureMeasureSubclass(hwnd, owner);
			}
			snapshot = st;
		}

		const bool sizeChanged = (snapshot.lastWidth != width || snapshot.lastHeight != height);
		const bool dpiChanged = (snapshot.lastDpi != dpi);
		const bool stateChanged = !snapshot.hasApplied
			|| snapshot.appliedConfig.effectiveType != cfg.effectiveType
			|| snapshot.appliedConfig.borderFlags != cfg.borderFlags
			|| snapshot.appliedConfig.accentColorAbgr != cfg.accentColorAbgr
			|| snapshot.appliedConfig.cornerPreference != cfg.cornerPreference
			|| snapshot.appliedConfig.cornerExplicit != cfg.cornerExplicit
			|| snapshot.appliedConfig.cornerRadius != cfg.cornerRadius
			|| snapshot.appliedConfig.dpiScale != cfg.dpiScale
			|| snapshot.appliedConfig.borderColor != cfg.borderColor
			|| snapshot.appliedConfig.borderColorExplicit != cfg.borderColorExplicit
			|| snapshot.appliedConfig.darkMode != cfg.darkMode;

		if (cfg.effectiveType == BackdropType::None)
		{
			const bool prevCustomRgn = snapshot.hasCustomRgn;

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
				snapshot.appliedRgnRadius = 0;
			}

			{
				std::lock_guard<std::mutex> lock(g_windowMutex);
				auto it = g_windowStates.find(hwnd);
				if (it != g_windowStates.end() && it->second.owner == owner)
				{
					it->second.appliedConfig = cfg;
					it->second.hasApplied = true;
					it->second.hasCustomRgn = false;
					it->second.appliedRgnRadius = 0;
					it->second.modifiedDwmBackdrop = false;
					it->second.modifiedDwmCorner = false;
					it->second.modifiedDwmBorder = false;
					it->second.modifiedDwmDarkMode = false;
					it->second.lastWidth = width;
					it->second.lastHeight = height;
					it->second.lastDpi = dpi;
				}
			}

			if (allowFrameChanged && (stateChanged || prevCustomRgn))
			{
				SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
					SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
			}

			LogDebug(owner, L"GlassBackdrop [%s]: Cleared (True Off), size=%dx%d.", reason, width, height);
			return;
		}

		// Active backdrop path: apply DWM/WCA, DWM corners/borders, and HRGN atomically
		const bool isDwmBackdrop = (cfg.effectiveType == BackdropType::Mica
			|| cfg.effectiveType == BackdropType::MicaAlt
			|| cfg.effectiveType == BackdropType::SystemAcrylic);

		if (isDwmBackdrop && IsBuildAtLeast(22621))
		{
			// Clear any previous WCA layer so it never stacks over DWM Mica/Acrylic
			SetWcaAccent(hwnd, AccentState::Disabled, 0, 0x00000000u);

			if (cfg.darkMode >= 0)
			{
				if (SUCCEEDED(SetDwmAttributeInt(hwnd, kDwmwaUseImmersiveDarkMode, cfg.darkMode ? 1 : 0)))
				{
					snapshot.modifiedDwmDarkMode = true;
				}
			}
			else if (snapshot.modifiedDwmDarkMode)
			{
				SetDwmAttributeInt(hwnd, kDwmwaUseImmersiveDarkMode, 0);
				snapshot.modifiedDwmDarkMode = false;
			}

			int dwmType = kDwmsbtMainWindow;
			if (cfg.effectiveType == BackdropType::MicaAlt)
			{
				dwmType = kDwmsbtTabbedWindow;
			}
			else if (cfg.effectiveType == BackdropType::SystemAcrylic)
			{
				dwmType = kDwmsbtTransientWindow;
			}

			HRESULT hr = SetDwmAttributeInt(hwnd, kDwmwaSystemBackdropType, dwmType);
			snapshot.modifiedDwmBackdrop = SUCCEEDED(hr);
			if (FAILED(hr))
			{
				LogDebug(owner, L"GlassBackdrop [%s]: DWMWA_SYSTEMBACKDROP_TYPE(%d) failed hr=0x%08X.", reason, dwmType, hr);
			}
		}
		else
		{
			// WCA path (Blur or Acrylic)
			if (IsBuildAtLeast(22621) && (snapshot.modifiedDwmBackdrop || !snapshot.hasApplied))
			{
				SetDwmAttributeInt(hwnd, kDwmwaSystemBackdropType, kDwmsbtNone);
				snapshot.modifiedDwmBackdrop = false;
			}

			AccentState wcaState = (cfg.effectiveType == BackdropType::Acrylic)
				? AccentState::AcrylicBlurBehind
				: AccentState::BlurBehind;

			if (cfg.darkMode >= 0 && IsBuildAtLeast(19041))
			{
				if (SUCCEEDED(SetDwmAttributeInt(hwnd, kDwmwaUseImmersiveDarkMode, cfg.darkMode ? 1 : 0)))
				{
					snapshot.modifiedDwmDarkMode = true;
				}
			}
			else if (snapshot.modifiedDwmDarkMode && IsBuildAtLeast(19041))
			{
				SetDwmAttributeInt(hwnd, kDwmwaUseImmersiveDarkMode, 0);
				snapshot.modifiedDwmDarkMode = false;
			}

			// Toggle disabled first only when changing between active WCA states
			if (snapshot.hasApplied && snapshot.appliedConfig.effectiveType != cfg.effectiveType)
			{
				SetWcaAccent(hwnd, AccentState::Disabled, 0, 0x00000000u);
			}
			SetWcaAccent(hwnd, wcaState, cfg.borderFlags, cfg.accentColorAbgr);
		}

		// Windows 11 corner & border coordination (prevents competing outer DWM curve/halo)
		if (IsBuildAtLeast(22000))
		{
			CornerPreference targetCorner = cfg.cornerPreference;
			DWORD targetBorder = cfg.borderColorExplicit ? cfg.borderColor : kDwmColorDefault;

			if (cfg.cornerRadius > 0)
			{
				// Custom HRGN owns rounding: force DWMWCP_DONOTROUND and suppress DWM 1px border unless explicit
				targetCorner = CornerPreference::None;
				if (!cfg.borderColorExplicit)
				{
					targetBorder = kDwmColorNone;
				}
			}

			if (targetCorner != CornerPreference::Default || snapshot.modifiedDwmCorner || !snapshot.hasApplied)
			{
				HRESULT hrCorner = SetDwmAttributeInt(hwnd, kDwmwaWindowCornerPreference, static_cast<int>(targetCorner));
				snapshot.modifiedDwmCorner = SUCCEEDED(hrCorner) && (targetCorner != CornerPreference::Default);
			}

			if (targetBorder != kDwmColorDefault || snapshot.modifiedDwmBorder || !snapshot.hasApplied)
			{
				HRESULT hrBorder = SetDwmAttributeDword(hwnd, kDwmwaBorderColor, targetBorder);
				snapshot.modifiedDwmBorder = SUCCEEDED(hrBorder) && (targetBorder != kDwmColorDefault);
			}
		}

		const bool prevHasRgn = snapshot.hasCustomRgn;
		const int prevRgnRadius = snapshot.appliedRgnRadius;
		ApplyWindowCornerRgn(hwnd, width, height, cfg, owner, snapshot.hasCustomRgn, snapshot.appliedRgnRadius);

		const bool rgnChanged = (prevHasRgn != snapshot.hasCustomRgn)
			|| (snapshot.hasCustomRgn && (sizeChanged || dpiChanged || prevRgnRadius != snapshot.appliedRgnRadius));

		{
			std::lock_guard<std::mutex> lock(g_windowMutex);
			auto it = g_windowStates.find(hwnd);
			if (it != g_windowStates.end() && it->second.owner == owner)
			{
				it->second.appliedConfig = cfg;
				it->second.hasApplied = true;
				it->second.hasCustomRgn = snapshot.hasCustomRgn;
				it->second.appliedRgnRadius = snapshot.appliedRgnRadius;
				it->second.modifiedDwmBackdrop = snapshot.modifiedDwmBackdrop;
				it->second.modifiedDwmCorner = snapshot.modifiedDwmCorner;
				it->second.modifiedDwmBorder = snapshot.modifiedDwmBorder;
				it->second.modifiedDwmDarkMode = snapshot.modifiedDwmDarkMode;
				it->second.lastWidth = width;
				it->second.lastHeight = height;
				it->second.lastDpi = dpi;
			}
		}

		if (allowFrameChanged && (stateChanged || rgnChanged))
		{
			SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
				SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
		}

		LogDebug(owner,
			L"GlassBackdrop [%s]: Applied type=%d size=%dx%d dpi=%u rgn=%d (r=%d) frameSync=%d.",
			reason,
			static_cast<int>(cfg.effectiveType),
			width,
			height,
			dpi,
			snapshot.hasCustomRgn ? 1 : 0,
			snapshot.appliedRgnRadius,
			(allowFrameChanged && (stateChanged || rgnChanged)) ? 1 : 0);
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

		switch (requested)
		{
		case BackdropType::Mica:
		case BackdropType::MicaAlt:
		case BackdropType::SystemAcrylic:
			if (!IsBuildAtLeast(22621))
			{
				if (!warned)
				{
					RmLogF(rm, LOG_WARNING,
						L"GlassBackdrop: '%s' requires Windows 11 22H2 (build 22621+); falling back.",
						BackdropTypeToString(requested));
					warned = true;
				}
				return IsBuildAtLeast(17063) ? BackdropType::Acrylic : BackdropType::Blur;
			}
			return requested;

		case BackdropType::Acrylic:
			if (!IsBuildAtLeast(17063))
			{
				if (!warned)
				{
					RmLogF(rm, LOG_WARNING,
						L"GlassBackdrop: Acrylic requires Windows 10 build 17063+; falling back to Blur.");
					warned = true;
				}
				return BackdropType::Blur;
			}
			return BackdropType::Acrylic;

		case BackdropType::Blur:
		default:
			return BackdropType::Blur;
		}
	}

	BackdropConfig ReadMeasureConfig(Measure* m, void* rm)
	{
		BackdropConfig cfg{};

		// 0. DebugLog
		cfg.debugLog = (RmReadInt(rm, L"DebugLog", 0) != 0);

		// 1. Type
		std::wstring typeStr = Trim(RmReadString(rm, L"Type", L"Blur"));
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

		// 2. Enabled / legacy BlurEnabled
		const int enabled = RmReadInt(rm, L"Enabled", 1);
		const int legacyEnabled = RmReadInt(rm, L"BlurEnabled", 1);
		cfg.enabled = (enabled != 0) && (legacyEnabled != 0);

		// 3. Strength (0-100) / Opacity (0-255) / Color (RGB or RGBA)
		int strength = RmReadInt(rm, L"Strength", -1);
		if (strength < -1 || strength > 100)
		{
			if (!m->warnedParseError)
			{
				RmLogF(rm, LOG_WARNING, L"GlassBackdrop: Strength=%d out of range [0..100]; clamping.", strength);
				m->warnedParseError = true;
			}
			strength = (strength < 0) ? 0 : 100;
		}

		int opacity = RmReadInt(rm, L"Opacity", -1);
		if (opacity < -1 || opacity > 255)
		{
			if (!m->warnedParseError)
			{
				RmLogF(rm, LOG_WARNING, L"GlassBackdrop: Opacity=%d out of range [0..255]; clamping.", opacity);
				m->warnedParseError = true;
			}
			opacity = (opacity < 0) ? 0 : 255;
		}

		std::wstring colorStr = Trim(RmReadString(rm, L"Color", L""));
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
			else if (EqualsIgnoreCase(cornerStr, L"DEFAULT"))
			{
				cfg.cornerPreference = CornerPreference::Default;
			}
			else
			{
				if (!m->warnedParseError)
				{
					RmLogF(rm, LOG_WARNING, L"GlassBackdrop: Unknown Corner '%s' (expected Default|None|Round|RoundSmall).", cornerStr.c_str());
					m->warnedParseError = true;
				}
				cfg.cornerPreference = CornerPreference::Default;
				cfg.cornerExplicit = false;
			}
		}

		int rawRadius = RmReadInt(rm, L"CornerRadius", 0);
		if (rawRadius < 0)
		{
			if (!m->warnedParseError)
			{
				RmLogF(rm, LOG_WARNING, L"GlassBackdrop: CornerRadius=%d cannot be negative; clamping to 0.", rawRadius);
				m->warnedParseError = true;
			}
			rawRadius = 0;
		}
		cfg.cornerRadius = rawRadius;
		cfg.dpiScale = (RmReadInt(rm, L"DpiScale", 1) != 0);

		if (cfg.cornerRadius > 0
			&& cfg.cornerExplicit
			&& (cfg.cornerPreference == CornerPreference::Round || cfg.cornerPreference == CornerPreference::RoundSmall))
		{
			if (!m->warnedParseError)
			{
				RmLogF(rm, LOG_WARNING,
					L"GlassBackdrop: CornerRadius=%d overrides Corner=%s with DWMWCP_DONOTROUND to prevent double corners.",
					cfg.cornerRadius, cornerStr.c_str());
				m->warnedParseError = true;
			}
		}

		// 6. Win11 BorderColor (Default | None | R,G,B | RRGGBB)
		std::wstring borderColorStr = Trim(RmReadString(rm, L"BorderColor", L""));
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
				else if (!m->warnedParseError)
				{
					RmLogF(rm, LOG_WARNING, L"GlassBackdrop: Invalid BorderColor '%s' (expected Default|None|R,G,B|RRGGBB).", borderColorStr.c_str());
					m->warnedParseError = true;
				}
			}
		}

		// 7. Win10/11 Dark Mode hint (-1 = untouched, 0 = light, 1 = dark)
		int darkMode = RmReadInt(rm, L"DarkMode", -1);
		if (darkMode < -1 || darkMode > 1)
		{
			if (!m->warnedParseError)
			{
				RmLogF(rm, LOG_WARNING, L"GlassBackdrop: DarkMode=%d out of range [-1..1]; clamping.", darkMode);
				m->warnedParseError = true;
			}
			darkMode = (darkMode < -1) ? -1 : 1;
		}
		cfg.darkMode = darkMode;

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
	m->rm = rm;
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

	DetectOsVersion();
	LogDebug(m,
		L"GlassBackdrop [Reload]: OS=%lu.%lu req=%s eff=%s cornerR=%d dpiScale=%d borderColor=0x%08X",
		g_osMajor,
		g_osBuild,
		BackdropTypeToString(m->config.requestedType),
		m->statusString.c_str(),
		m->config.cornerRadius,
		m->config.dpiScale ? 1 : 0,
		m->config.borderColor);

	ApplyBackdropToWindow(m->skin, m, m->config, true, L"Reload");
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
		int width = 0;
		int height = 0;
		GetWindowBoundsSafe(m->skin, width, height);

		bool sizeDesynced = false;
		bool needsInitialRgnSync = false;
		{
			std::lock_guard<std::mutex> lock(g_windowMutex);
			auto it = g_windowStates.find(m->skin);
			if (it != g_windowStates.end() && it->second.owner == m && !it->second.applying)
			{
				if (it->second.lastWidth != width || it->second.lastHeight != height)
				{
					sizeDesynced = true;
					needsInitialRgnSync = (it->second.lastWidth <= 0 || it->second.lastHeight <= 0)
						&& (width > 0 && height > 0);
				}
			}
		}

		if (sizeDesynced)
		{
			// Commit SWP_FRAMECHANGED once when transitioning out of 0x0 initial placeholder bounds
			ApplyBackdropToWindow(m->skin, m, m->config, needsInitialRgnSync, L"Update");
		}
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
		cfg.effectiveType = ResolveEffectiveType(cfg.requestedType, m->rm, dummyWarn);
		m->isActive = (cfg.effectiveType != BackdropType::None);
		m->statusString = BackdropTypeToString(cfg.effectiveType);
		ApplyBackdropToWindow(m->skin, m, cfg, true, L"Bang:Enable");
	}
	else if (EqualsIgnoreCase(cmd, L"DISABLE") || EqualsIgnoreCase(cmd, L"DISABLEBLUR"))
	{
		BackdropConfig offCfg = m->config;
		offCfg.effectiveType = BackdropType::None;
		offCfg.accentColorAbgr = 0x00000000u;
		offCfg.borderFlags = BorderNone;
		m->isActive = false;
		m->statusString = L"None";
		ApplyBackdropToWindow(m->skin, m, offCfg, true, L"Bang:Disable");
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
		ApplyBackdropToWindow(m->skin, m, cfg, true, L"Bang:Refresh");
	}
}

EXTERN_C void Finalize(void* data)
{
	auto* m = static_cast<Measure*>(data);
	if (m)
	{
		HWND hwnd = m->skin;
		// Always remove this measure's own subclass ID so no hook is ever orphaned
		RemoveMeasureSubclass(hwnd, m);

		bool isCurrentOwner = false;
		{
			std::lock_guard<std::mutex> lock(g_windowMutex);
			auto it = g_windowStates.find(hwnd);
			if (it != g_windowStates.end() && it->second.owner == m)
			{
				isCurrentOwner = true;
			}
		}

		if (isCurrentOwner && hwnd && IsWindow(hwnd))
		{
			LogDebug(m, L"GlassBackdrop [Finalize]: Clearing HWND 0x%p (owner match).", hwnd);
			BackdropConfig offCfg{};
			offCfg.effectiveType = BackdropType::None;
			offCfg.debugLog = m->config.debugLog;
			ApplyBackdropToWindow(hwnd, m, offCfg, false, L"Finalize");

			std::lock_guard<std::mutex> lock(g_windowMutex);
			auto it = g_windowStates.find(hwnd);
			if (it != g_windowStates.end() && it->second.owner == m)
			{
				g_windowStates.erase(it);
			}
		}
		else
		{
			LogDebug(m, L"GlassBackdrop [Finalize]: Skipping HWND clear (reclaimed by newer measure).");
		}

		delete m;
	}

	ReleaseApis();
}

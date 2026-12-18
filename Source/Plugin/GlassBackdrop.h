#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <Windows.h>
#include <cstdint>
#include <string>

namespace GlassBackdrop
{
	enum class BackdropType : int
	{
		None = 0,
		Blur = 1,          // WCA: ACCENT_ENABLE_BLURBEHIND (3)
		Acrylic = 2,       // WCA: ACCENT_ENABLE_ACRYLICBLURBEHIND (4)
		Mica = 3,          // Win11 22H2+ DWMWA_SYSTEMBACKDROP_TYPE: DWMSBT_MAINWINDOW (2)
		MicaAlt = 4,       // Win11 22H2+ DWMWA_SYSTEMBACKDROP_TYPE: DWMSBT_TABBEDWINDOW (4)
		SystemAcrylic = 5  // Win11 22H2+ DWMWA_SYSTEMBACKDROP_TYPE: DWMSBT_TRANSIENTWINDOW (3)
	};

	enum class CornerPreference : int
	{
		Default = 0,    // DWMWCP_DEFAULT
		None = 1,       // DWMWCP_DONOTROUND
		Round = 2,      // DWMWCP_ROUND
		RoundSmall = 3  // DWMWCP_ROUNDSMALL
	};

	enum AccentBorderFlags : int
	{
		BorderNone   = 0,
		BorderLeft   = 0x20,
		BorderTop    = 0x40,
		BorderRight  = 0x80,
		BorderBottom = 0x100,
		BorderAll    = (BorderLeft | BorderTop | BorderRight | BorderBottom)
	};

	enum class ClipMode : int
	{
		Auto = 0,   // <= 8px: native DWM DWMWCP_ROUND; > 8px: HRGN + DWMWCP_DONOTROUND
		None = 1,   // Never apply GDI SetWindowRgn
		Region = 2  // Always apply GDI SetWindowRgn when CornerRadius > 0
	};

	struct BackdropConfig
	{
		BackdropType requestedType = BackdropType::Blur;
		BackdropType effectiveType = BackdropType::Blur;
		int borderFlags = BorderNone;
		uint32_t accentColorAbgr = 0x01000000; // Straight AABBGGRR for WCA
		CornerPreference cornerPreference = CornerPreference::Default;
		bool cornerExplicit = false;
		int cornerRadius = 32;                 // Logical px (0 = square / DWMWCP_DONOTROUND)
		int regionInset = -1;                  // -1 = auto (1px inset when HRGN active), >= 0 = explicit px
		bool dpiScale = true;
		uint32_t borderColor = 0xFFFFFFFF;     // DWMWA_COLOR_DEFAULT (0xFFFFFFFF) or DWMWA_COLOR_NONE (0xFFFFFFFE) or 0x00BBGGRR
		bool borderColorExplicit = false;
		int darkMode = -1;                     // -1 = untouched, 0 = light, 1 = dark
		ClipMode clipMode = ClipMode::Region;
		int expectedWidth = 0;                 // Optional ExpectedSize=WxH warning check
		int expectedHeight = 0;
		bool enabled = true;
		bool debugLog = false;
	};

	struct Measure
	{
		void* rm = nullptr;
		HWND skin = nullptr;
		BackdropConfig config{};
		bool isActive = false;
		bool warnedBuildFallback = false;
		bool warnedParseError = false;
		bool warnedExpectedSize = false;
		std::wstring statusString = L"None";
	};
}

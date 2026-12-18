# Changelog

## 2.0.1 - 2026-12-18
- **Added `EnsureRegionInSync` + `WindowState` HRGN tracking:** Caches `rgnW`, `rgnH`, `rgnRadiusPx`, `rgnInset`, and verifies the live region via `GetWindowRgnBox` (never calls `SWP_FRAMECHANGED` from sync path).
- **Added settle timer (`kSettleTimerId = 0x474C4154`):** Runs every 40 ms after `Reload` until size/region stabilizes for 3 consecutive ticks or 1.5 s elapses; killed in `WM_NCDESTROY`, `Finalize`, and true-off cleanup.
- **Added `WM_SIZE`, `WM_DISPLAYCHANGE`, and `WM_SHOWWINDOW(TRUE)` sync triggers** alongside `WM_WINDOWPOSCHANGED`, `WM_DPICHANGED`, and `Update()`.
- **Made `Reload` idempotent:** Added `ConfigEquals` fast-path so unchanged config + synced region skips WCA/DWM/HRGN writes.
- **Fixed F3 edge inset:** Added `RegionInset` (default `-1` = auto `1px` inset inside `Meter=Shape`'s AA stroke while preserving the GDI `+1` exclusive right/bottom quirk).
- **Fixed F5 (`NotRound` / `CornerRadius=0`):** Forces `DWMWA_WINDOW_CORNER_PREFERENCE = DWMWCP_DONOTROUND` when `CornerRadius=0` and `Corner` is unset.
- **Added `ExpectedSize=WxH` option:** Logs a one-time `LOG_WARNING` if the live window rect differs from `#Width#x#Height#`, and builds the region from `ExpectedSize` when the live window is within `±2px` of it.
- **Included `<cstdlib>` and `<cwchar>`** explicitly for `std::abs`, `swprintf_s`, and `swscanf_s` under MSVC v143.
- **Enhanced `DebugLog`:** Rate-limited (`250 ms` per HWND) logging with `HWND`, OS build, DPI, size, `reason`, `SetWindowRgn` result, `GetWindowRgnBox`, and window-message flags.
- **Pure `Blur` pipeline documentation:** Confirmed legacy `Acrylic`/`Mica`/`MicaAlt`/`SystemAcrylic` map to `ACCENT_ENABLE_BLURBEHIND` (state 3).

## 2.0.0 - 2026-12-18
- Rebranded from `FrostedGlass` to `GlassBackdrop` with true-off cleanup, per-HWND mutex ownership, `CornerRadius`/`BorderColor` support, and `GlassBackdrop.def` clean exports.

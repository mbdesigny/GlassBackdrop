# GlassBackdrop

**GlassBackdrop** (`GlassBackdrop.dll`) is a modernized, race-free C++ Rainmeter plugin targeting **Windows 11** and **Rainmeter 5.0 (x64)**. It is a clean rebrand and full architectural rebuild of the legacy `FrostedGlass` plugin (`TheAzack9/FrostedGlass`), engineered for `DynamicWindowSize=1`, `Meter=Shape` rounded cards, `ThemeGroup` reloads, and multi-monitor DPI scaling.

---

## What Changed in v2.0.0 (Rebrand & Fixes)

- **Rebranded Identity (`GlassBackdrop`):** Renamed across solution, project, binary (`GlassBackdrop.dll`), resource metadata (`version.h`, `GlassBackdrop.rc`), module definition (`GlassBackdrop.def`), and Rainmeter `Plugin=GlassBackdrop` references.
- **True Off / Zero-State Cleanup:** `Type=None`, `Enabled=0`, `BlurEnabled=0`, `Strength=0`, `Opacity=0`, or a `Color` alpha of `0` explicitly clears `WCA_ACCENT_POLICY` (`ACCENT_DISABLED`, flags `0`, color `0x00000000`, anim `0`), sets `DWMWA_SYSTEMBACKDROP_TYPE` to `DWMSBT_NONE`, resets `DWMWA_WINDOW_CORNER_PREFERENCE` and `DWMWA_BORDER_COLOR`, removes any custom `HRGN`, and forces `SWP_FRAMECHANGED` (including on initial `Reload`). Parsed corner and RGB tint metadata remain intact so `!CommandMeasure ... Enable` restores your configured style.
- **Windows 11 DWM Backdrops + Safe Fallbacks:** Uses un-shimmed `ntdll!RtlGetVersion` build checks to enable `Mica`, `MicaAlt`, and `SystemAcrylic` (`22621+`), `Corner` / `BorderColor` (`22000+`), `DarkMode` (`19041+`), and `WCA` `Acrylic` (`17063+`), falling back gracefully to `Acrylic` or `Blur` on older builds.
- **Corner Radius Parity & `DynamicWindowSize=1` Sync:** Supports DPI-scaled `CornerRadius` (`HRGN` via `CreateRoundRectRgn` with `DWMWCP_DONOTROUND`) and `BorderColor=None` (`DWMWA_COLOR_NONE`) to prevent double inner/outer curves or 1px gray DWM borders alongside `Meter=Shape` cards. Window bounds and DPI changes stay synchronized across `WM_WINDOWPOSCHANGED`, `WM_DPICHANGED`, and an `Update()` `GetClientRect` check.
- **Dragability & Lifecycle Safety:** Never intercepts `WM_NCHITTEST` (preserving `Draggable=1` and `!ClickThrough`). Uses `SetWindowSubclass` (`comctl32.lib`) with `WM_NCDESTROY` cleanup and per-`HWND` `std::mutex` ownership tracking so a stale `Finalize` during `!Refresh` or `ThemeGroup` reloads cannot wipe out a newly refreshed skin.
- **Clean Export Alignment (`LNK4197` Fix):** Exported Rainmeter functions use `EXTERN_C` paired with `GlassBackdrop.def` (`LIBRARY "GlassBackdrop"` + `EXPORTS`), eliminating duplicate-export linker warnings.

---

## Parameter Reference

| Option | Values | Default | Behavior |
|---|---|---|---|
| `Type` | `None` \| `Blur` \| `Acrylic` \| `Mica` \| `MicaAlt` \| `SystemAcrylic` | `Blur` | Selects WCA (`Blur`, `Acrylic`) or Win11 22H2+ DWM backdrop (`Mica`, `MicaAlt`, `SystemAcrylic`) with safe fallback. (`Off`/`Disabled` alias `None`; `Tabbed` aliases `MicaAlt`; `DwmAcrylic` aliases `SystemAcrylic`.) |
| `Enabled` / `BlurEnabled` | `0` \| `1` | `1` | `0` triggers True Off cleanup. |
| `Strength` | `0`–`100` | *(unset)* | Percentage opacity for WCA `Acrylic` tint; `0` triggers True Off for all types. |
| `Opacity` | `0`–`255` | *(unset)* | Raw straight alpha (`0`–`255`); overrides `Strength`. `0` triggers True Off. |
| `Color` / `Tint` | `R,G,B[,A]` or `[#]RRGGBB[AA]` | `0,0,0` | Straight-alpha tint (`AABBGGRR` internally for WCA). Alpha `0` triggers True Off. |
| `Border` | `None` \| `All` \| `Top` \| `Left` \| `Right` \| `Bottom` (pipe-joined) | `None` | WCA accent border flags (`0x20`–`0x100`). |
| `Corner` | `Default` \| `None` \| `Round` \| `RoundSmall` | `Default` | Win11 `DWMWA_WINDOW_CORNER_PREFERENCE` (`None` suppresses Win11's 8px rounding). |
| `CornerRadius` | Integer px (`>= 0`) | `0` | Clips window/backdrop via rounded `HRGN` synced on resize & DPI change; auto-sets `Corner=None` unless `Corner` is explicitly specified. |
| `DpiScale` | `0` \| `1` | `1` | Scales `CornerRadius` by `GetDpiForWindow(hwnd) / 96.0`. |
| `BorderColor` | `Default` \| `None` \| `R,G,B` \| `[#]RRGGBB` | `Default` | Win11 `DWMWA_BORDER_COLOR` (`None` hides the 1px DWM frame border). |
| `DarkMode` | `-1` \| `0` \| `1` | `-1` | Win10 20H1+/Win11 `DWMWA_USE_IMMERSIVE_DARK_MODE` (`-1` leaves untouched). |

### Supported Bangs (`!CommandMeasure`)
- `Enable` / `EnableBlur` — Re-applies the configured backdrop (preserving parsed `CornerRadius`, `BorderColor`, and RGB tint).
- `Disable` / `DisableBlur` — Executes full True Off cleanup.
- `Toggle` / `ToggleBlur` — Toggles between active and True Off states.
- `Refresh` / `Reapply` — Re-applies current backdrop and `HRGN` state to the skin `HWND`.

### Measure Outputs
- **Number (`Update`):** `1` when a backdrop is active, `0` when off.
- **String (`GetString`):** Active effective mode name (`None`, `Blur`, `Acrylic`, `Mica`, `MicaAlt`, or `SystemAcrylic`).

---

## Minimal `FrostedGlass.inc` Example

```ini
; Place GlassBackdrop.dll (x64) in %AppData%\Rainmeter\Plugins\ or @Resources\Plugins\

[Variables]
BackdropType=Acrylic
BackdropStrength=35
BackdropColor=24,24,28
BackdropCornerRadius=12
BackdropBorderColor=None

[MeasureBackdrop]
Measure=Plugin
Plugin=GlassBackdrop
Type=#BackdropType#
Strength=#BackdropStrength#
Color=#BackdropColor#
Border=None
CornerRadius=#BackdropCornerRadius#
BorderColor=#BackdropBorderColor#
DpiScale=1
DynamicVariables=1
```

---

## Building & Deploying `GlassBackdrop.dll`

### Prerequisites
- **Visual Studio 2022** with **Desktop development with C++** (`v143` MSVC x64/x86 build tools)
- **Windows 10/11 SDK** (`10.0`)
- **Rainmeter 5.0 (x64)** for runtime verification

### Build Commands
Open **x64 Native Tools Command Prompt for VS 2022** in the `GlassBackdrop\` directory and run:

- **Release x64 (recommended):**
  ```bat
  msbuild GlassBackdrop.sln /t:Rebuild /p:Configuration=Release /p:Platform=x64
  ```
- **Debug x64:**
  ```bat
  msbuild GlassBackdrop.sln /t:Rebuild /p:Configuration=Debug /p:Platform=x64
  ```
- **Win32 (32-bit, if needed):**
  ```bat
  msbuild GlassBackdrop.sln /t:Rebuild /p:Configuration=Release /p:Platform=Win32
  msbuild GlassBackdrop.sln /t:Rebuild /p:Configuration=Debug /p:Platform=Win32
  ```

Compiled binaries are emitted to:
`Build\GlassBackdrop\<Configuration>\<Platform>\GlassBackdrop.dll` (e.g., `Build\GlassBackdrop\Release\x64\GlassBackdrop.dll`).

### Deployment & Verification
1. Copy `Build\GlassBackdrop\Release\x64\GlassBackdrop.dll` to:
   - `%AppData%\Rainmeter\Plugins\GlassBackdrop.dll` *(global Rainmeter plugins folder)*, **or**
   - Your skin suite's `@Resources\Plugins\GlassBackdrop.dll` *(portable skin bundle)*.
2. Ensure all skin measures reference `Plugin=GlassBackdrop` (remove any legacy `FrostedGlass.dll` references).
3. Refresh Rainmeter (`!RefreshApp`), open **Rainmeter → About → Plugins**, and confirm `GlassBackdrop.dll` (`2.0.0`, 64-bit) is loaded with no errors in the **Log** tab.

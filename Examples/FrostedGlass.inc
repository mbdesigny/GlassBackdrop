; Minimal include snippet for GlassBackdrop.dll (replaces FrostedGlass.dll)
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
; When BackdropStrength=0 or BackdropType=None, AccentPolicy, DWM backdrop, and HRGN are fully cleared.

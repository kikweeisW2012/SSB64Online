# Main Menu Overlay Crash on Entry (Font Added After Atlas Built)

**Status:** Fixed.

## Symptom

Pressing Start on the title screen entered the port's four-corner main menu
(Mode Select scene) and the app closed immediately. The spdlog file ended with
GFX stale-DL diagnostics, but those were present since startup. The real crash
was in `ssb64.log` from the signal handler:

```
*** SIGNAL SIGABRT (22) raised ***
  [ 6] _wassert
  [ 7] ImFontAtlas::AddFontFromFileTTF
  [ 8] ssb64::`anonymous namespace'::EnsureFonts
  [ 9] ssb64::MainMenuOverlay::Draw
```

## Root Cause

`MainMenuOverlay::Draw` called `EnsureFonts()` on the first frame the Mode
Select scene was active. ImGui asserts when `AddFontFromFileTTF` is called
after the font atlas has been built (on the very first frame). The ESC menu
loads its fonts in `InitElement()` (before the first frame) for this reason.

## Fix

`port/gui/MainMenuOverlay.cpp` now calls `EnsureFonts()` from
`MainMenuOverlay::InitElement()` (runs in `Gui::AddGuiWindow` during startup,
before the first frame) and no longer adds fonts in `Draw()`.

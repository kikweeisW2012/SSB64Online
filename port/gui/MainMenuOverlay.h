/*
 * SPDX-License-Identifier: MIT
 *
 * Four-corner main menu overlay for the Mode Select scene.
 *
 * The N64 mode-select sprites are skipped under PORT (see
 * decomp/src/mn/mncommon/mnmodeselect.c). This GuiWindow draws the port main
 * menu on top of the scene's black clear: four full-screen retro panels split
 * by the off-centre white cross lines of the N64 logo, with the ONLINE /
 * LOCAL / SINGLE PLAYER / SETTINGS labels. Layout: Single top-left, Online
 * top-right, Settings bottom-left, Local bottom-right. Controller and
 * keyboard input move the selection; A/START confirms it. Mouse input is not
 * used.
 */

#pragma once

#include <ship/window/gui/GuiWindow.h>

namespace ssb64 {

class MainMenuOverlay : public Ship::GuiWindow {
  public:
    MainMenuOverlay();
    void Draw() override;

  protected:
    void InitElement() override;
    void UpdateElement() override;
    void DrawElement() override;
};

} // namespace ssb64

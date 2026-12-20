#pragma once

#include <ship/window/gui/GuiWindow.h>

namespace ssb64 {

/* Opens the key bindings window. Called from Settings -> Input Mappings. */
void OpenKeybindWindow();

class KeybindWindow : public Ship::GuiWindow {
  public:
    KeybindWindow();
    void Open();
    void Draw() override;

  protected:
    void InitElement() override;
    void UpdateElement() override;
    void DrawElement() override;

  private:
};

} // namespace ssb64

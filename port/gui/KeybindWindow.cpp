#include "KeybindWindow.h"

#include <imgui.h>
#include <ship/Context.h>
#include <ship/window/Window.h>
#include <ship/window/gui/Gui.h>
#include <ship/controller/controldeck/ControlDeck.h>
#include <ship/controller/controldevice/controller/Controller.h>
#include <ship/controller/controldevice/controller/ControllerButton.h>
#include <ship/controller/controldevice/controller/ControllerStick.h>
#include <ship/controller/controldevice/controller/mapping/ControllerButtonMapping.h>
#include <ship/controller/controldevice/controller/mapping/ControllerAxisDirectionMapping.h>
#include <ship/controller/physicaldevice/PhysicalDeviceType.h>
#include <libultraship/libultra/controller.h>

#include <memory>
#include <set>
#include <string>
#include <vector>

namespace ssb64 {
namespace {

constexpr int32_t kKeybindInputBlockId = 0x4B425944; /* "KBYD" */
constexpr const char *kWindowName = "Key Bindings";

enum class CaptureKind { None, Button, StickDirection };

struct BindingRow {
    const char *label;
    CONTROLLERBUTTONS_T bitmask;
    Ship::Direction direction;
    bool is_stick;
};

const BindingRow kRows[] = {
    { "A", BTN_A, Ship::UP, false },
    { "B", BTN_B, Ship::UP, false },
    { "Z", BTN_Z, Ship::UP, false },
    { "R", BTN_R, Ship::UP, false },
    { "L", BTN_L, Ship::UP, false },
    { "START", BTN_START, Ship::UP, false },
    { "C-UP", BTN_CUP, Ship::UP, false },
    { "C-DOWN", BTN_CDOWN, Ship::UP, false },
    { "C-LEFT", BTN_CLEFT, Ship::UP, false },
    { "C-RIGHT", BTN_CRIGHT, Ship::UP, false },
    { "D-UP", BTN_DUP, Ship::UP, false },
    { "D-DOWN", BTN_DDOWN, Ship::UP, false },
    { "D-LEFT", BTN_DLEFT, Ship::UP, false },
    { "D-RIGHT", BTN_DRIGHT, Ship::UP, false },
    { "MOVE UP", 0, Ship::UP, true },
    { "MOVE DOWN", 0, Ship::DOWN, true },
    { "MOVE LEFT", 0, Ship::LEFT, true },
    { "MOVE RIGHT", 0, Ship::RIGHT, true },
};

CaptureKind sCaptureKind = CaptureKind::None;
CONTROLLERBUTTONS_T sCaptureBitmask = 0;
Ship::Direction sCaptureDirection = Ship::UP;
std::set<std::string> sOldIds;
bool sWindowActive = false;
bool sGamepadNavBlocked = false;
KeybindWindow *sWindowInstance = nullptr;

std::shared_ptr<Ship::Controller> GetController() {
    auto context = Ship::Context::GetInstance();
    if (!context) {
        return nullptr;
    }
    auto deck = context->GetControlDeck();
    if (!deck) {
        return nullptr;
    }
    return deck->GetControllerByPort(0);
}

bool IsBindableDevice(Ship::PhysicalDeviceType type) {
    return type == Ship::PhysicalDeviceType::Keyboard || type == Ship::PhysicalDeviceType::SDLGamepad ||
           type == Ship::PhysicalDeviceType::GameCubeAdapter;
}

const char *DevicePrefix(Ship::PhysicalDeviceType type) {
    switch (type) {
        case Ship::PhysicalDeviceType::Keyboard:
            return "";
        case Ship::PhysicalDeviceType::SDLGamepad:
            return "Pad ";
        case Ship::PhysicalDeviceType::GameCubeAdapter:
            return "GC ";
        default:
            return "";
    }
}

/* Short label: one name per device type, for example "A" or "A / Pad B". */
template <typename MappingMap>
std::string FormatMappings(const MappingMap &mappings) {
    static const Ship::PhysicalDeviceType kOrder[] = {
        Ship::PhysicalDeviceType::Keyboard,
        Ship::PhysicalDeviceType::SDLGamepad,
        Ship::PhysicalDeviceType::GameCubeAdapter,
    };

    std::string text;
    for (const Ship::PhysicalDeviceType type : kOrder) {
        if (!IsBindableDevice(type)) {
            continue;
        }
        for (const auto &[id, mapping] : mappings) {
            if (!mapping || mapping->GetPhysicalDeviceType() != type) {
                continue;
            }
            const std::string name = mapping->GetPhysicalInputName();
            if (name.empty()) {
                continue;
            }
            if (!text.empty()) {
                text += " / ";
            }
            text += DevicePrefix(type);
            text += name;
            break;
        }
    }
    return text.empty() ? "-" : text;
}

std::string ButtonBindingName(const std::shared_ptr<Ship::Controller> &controller, CONTROLLERBUTTONS_T bitmask) {
    if (!controller) {
        return "-";
    }
    auto button = controller->GetButton(bitmask);
    if (!button) {
        return "-";
    }
    return FormatMappings(button->GetAllButtonMappings());
}

std::string StickBindingName(const std::shared_ptr<Ship::Controller> &controller, Ship::Direction direction) {
    if (!controller) {
        return "-";
    }
    auto stick = controller->GetLeftStick();
    if (!stick) {
        return "-";
    }
    return FormatMappings(stick->GetAllAxisDirectionMappingByDirection(direction));
}

void FinishButtonCapture(const std::shared_ptr<Ship::ControllerButton> &button,
                         const std::shared_ptr<Ship::ControllerButtonMapping> &newMapping, const std::string &newId) {
    if (!button || !newMapping) {
        return;
    }
    const Ship::PhysicalDeviceType newType = newMapping->GetPhysicalDeviceType();
    std::vector<std::string> removeIds;
    for (const auto &[id, mapping] : button->GetAllButtonMappings()) {
        if (id != newId && mapping && mapping->GetPhysicalDeviceType() == newType) {
            removeIds.push_back(id);
        }
    }
    for (const std::string &id : removeIds) {
        button->ClearButtonMapping(id);
    }
    newMapping->SaveToConfig();
    button->SaveButtonMappingIdsToConfig();
}

void FinishStickCapture(const std::shared_ptr<Ship::ControllerStick> &stick, Ship::Direction direction,
                        const std::shared_ptr<Ship::ControllerAxisDirectionMapping> &newMapping,
                        const std::string &newId) {
    if (!stick || !newMapping) {
        return;
    }
    const Ship::PhysicalDeviceType newType = newMapping->GetPhysicalDeviceType();
    std::vector<std::string> removeIds;
    for (const auto &[id, mapping] : stick->GetAllAxisDirectionMappingByDirection(direction)) {
        if (id != newId && mapping && mapping->GetPhysicalDeviceType() == newType) {
            removeIds.push_back(id);
        }
    }
    for (const std::string &id : removeIds) {
        stick->ClearAxisDirectionMapping(direction, id);
    }
    newMapping->SaveToConfig();
    stick->SaveAxisDirectionMappingIdsToConfig();
}

void ProcessCapture() {
    auto controller = GetController();
    if (!controller) {
        sCaptureKind = CaptureKind::None;
        return;
    }

    if (sCaptureKind == CaptureKind::Button) {
        auto button = controller->GetButton(sCaptureBitmask);
        if (!button) {
            sCaptureKind = CaptureKind::None;
            return;
        }
        if (!button->AddOrEditButtonMappingFromRawPress(sCaptureBitmask, "")) {
            return;
        }
        std::shared_ptr<Ship::ControllerButtonMapping> newMapping;
        std::string newId;
        for (const auto &[id, mapping] : button->GetAllButtonMappings()) {
            if (!sOldIds.contains(id)) {
                newMapping = mapping;
                newId = id;
                break;
            }
        }
        FinishButtonCapture(button, newMapping, newId);
        sCaptureKind = CaptureKind::None;
        return;
    }

    if (sCaptureKind == CaptureKind::StickDirection) {
        auto stick = controller->GetLeftStick();
        if (!stick) {
            sCaptureKind = CaptureKind::None;
            return;
        }
        if (!stick->AddOrEditAxisDirectionMappingFromRawPress(sCaptureDirection, "")) {
            return;
        }
        std::shared_ptr<Ship::ControllerAxisDirectionMapping> newMapping;
        std::string newId;
        for (const auto &[id, mapping] : stick->GetAllAxisDirectionMappingByDirection(sCaptureDirection)) {
            if (!sOldIds.contains(id)) {
                newMapping = mapping;
                newId = id;
                break;
            }
        }
        FinishStickCapture(stick, sCaptureDirection, newMapping, newId);
        sCaptureKind = CaptureKind::None;
    }
}

} // namespace

void OpenKeybindWindow() {
    if (sWindowInstance != nullptr) {
        sWindowInstance->Open();
    }
}

KeybindWindow::KeybindWindow() : Ship::GuiWindow("gKeybindMenuOpen", kWindowName) {
    sWindowInstance = this;
}

void KeybindWindow::InitElement() {
}

void KeybindWindow::Open() {
    sCaptureKind = CaptureKind::None;
    SetVisibility(true);
}

void KeybindWindow::UpdateElement() {
    auto context = Ship::Context::GetInstance();
    if (!context) {
        return;
    }
    auto window = context->GetWindow();
    if (!window) {
        return;
    }
    auto gui = window->GetGui();

    if (IsVisible()) {
        if (!sWindowActive) {
            sWindowActive = true;
            if (auto deck = context->GetControlDeck()) {
                deck->BlockGameInput(kKeybindInputBlockId);
            }
        }
        window->SetMouseCapture(false);
        window->SetCursorVisibility(true);
        if (sCaptureKind != CaptureKind::None) {
            if (gui) {
                gui->BlockGamepadNavigation();
                sGamepadNavBlocked = true;
            }
            ProcessCapture();
        } else if (sGamepadNavBlocked && gui) {
            gui->UnblockGamepadNavigation();
            sGamepadNavBlocked = false;
        }
    } else if (sWindowActive) {
        sWindowActive = false;
        sCaptureKind = CaptureKind::None;
        if (sGamepadNavBlocked && gui) {
            gui->UnblockGamepadNavigation();
            sGamepadNavBlocked = false;
        }
        if (auto deck = context->GetControlDeck()) {
            deck->UnblockGameInput(kKeybindInputBlockId);
        }
        if (auto mouse = window->GetMouseStateManager()) {
            mouse->UpdateMouseCapture();
        }
    }
}

void KeybindWindow::DrawElement() {
    auto controller = GetController();
    if (!controller) {
        ImGui::TextUnformatted("Controller is not ready.");
        return;
    }

    ImGui::TextUnformatted("Click a binding, then press a key or controller button.");
    ImGui::Separator();

    const bool anyCapture = (sCaptureKind != CaptureKind::None);
    const int rowCount = static_cast<int>(sizeof(kRows) / sizeof(kRows[0]));
    const float keyWidth = 240.0f;
    const float keyX = ImGui::GetWindowSize().x - keyWidth - ImGui::GetStyle().WindowPadding.x;

    for (int i = 0; i < rowCount; i++) {
        const BindingRow &row = kRows[i];
        const bool capturing =
            (sCaptureKind == CaptureKind::Button && !row.is_stick && row.bitmask == sCaptureBitmask) ||
            (sCaptureKind == CaptureKind::StickDirection && row.is_stick && row.direction == sCaptureDirection);
        const bool rowClickable = !anyCapture || capturing;

        ImGui::PushID(i);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(row.label);
        ImGui::SameLine(keyX);

        const std::string keyText = capturing ? "Press..."
                                              : (row.is_stick ? StickBindingName(controller, row.direction)
                                                              : ButtonBindingName(controller, row.bitmask));
        if (!rowClickable) {
            ImGui::BeginDisabled();
        }
        if (ImGui::Button(keyText.c_str(), ImVec2(keyWidth, 0.0f))) {
            sCaptureKind = row.is_stick ? CaptureKind::StickDirection : CaptureKind::Button;
            sCaptureBitmask = row.bitmask;
            sCaptureDirection = row.direction;
            sOldIds.clear();
            if (row.is_stick) {
                auto stick = controller->GetLeftStick();
                if (stick) {
                    for (const auto &[id, mapping] : stick->GetAllAxisDirectionMappingByDirection(row.direction)) {
                        sOldIds.insert(id);
                    }
                }
            } else {
                auto button = controller->GetButton(row.bitmask);
                if (button) {
                    for (const auto &[id, mapping] : button->GetAllButtonMappings()) {
                        sOldIds.insert(id);
                    }
                }
            }
        }
        if (!rowClickable) {
            ImGui::EndDisabled();
        }
        ImGui::PopID();
    }

    ImGui::Separator();
    if (ImGui::Button("Close", ImVec2(120.0f, 0.0f))) {
        sCaptureKind = CaptureKind::None;
        SetVisibility(false);
    }
}

void KeybindWindow::Draw() {
    if (!IsVisible()) {
        return;
    }

    if (ImGui::Begin(kWindowName, nullptr, ImGuiWindowFlags_NoCollapse)) {
        DrawElement();
    }
    ImGui::End();
}

} // namespace ssb64

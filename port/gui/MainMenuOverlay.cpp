/*
 * SPDX-License-Identifier: MIT
 *
 * Four-corner main menu overlay. See MainMenuOverlay.h.
 */

#include "MainMenuOverlay.h"

#include "../app_paths.h"

#include <imgui.h>
#include <ship/Context.h>
#include <ship/window/Window.h>
#include <ship/window/gui/Fonts.h>
#include <ship/window/gui/Gui.h>
#include <ship/window/gui/IconsFontAwesome4.h>
#include <spdlog/spdlog.h>

#include <cfloat>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

extern "C" {
unsigned char port_diag_get_scene_curr(void);
int port_mainmenu_get_selection(void);
}

namespace ssb64 {
namespace {

/* nSCKindModeSelect (decomp/src/sc/scdef.h). */
constexpr unsigned char kModeSelectScene = 7;

/* One entry per selection index, matching port_mainmenu_get_selection():
 * 0 = top-right, 1 = bottom-right, 2 = top-left, 3 = bottom-left. */
struct PanelDef {
    ImU32 base;
    const char* lines[2];
    int lineCount;
    const char* icon;
};

const PanelDef kPanels[4] = {
    { IM_COL32(214, 36, 40, 255), { "ONLINE", nullptr }, 1, ICON_FA_GLOBE },
    { IM_COL32(22, 96, 200, 255), { "LOCAL", nullptr }, 1, ICON_FA_USERS },
    { IM_COL32(32, 148, 68, 255), { "SINGLE", "PLAYER" }, 2, ICON_FA_USER },
    { IM_COL32(228, 132, 16, 255), { "SETTINGS", nullptr }, 1, ICON_FA_COG },
};

ImFont* sLabelFont = nullptr;
bool sFontsTried = false;
bool sInMenu = false;
int sLastSelection = -1;
double sSelectionTime = 0.0;

/* ── N64-logo cross geometry ────────────────────────────────────────────── */
/*
 * The four buttons fill the whole screen. The gaps between them form the
 * off-centre vertical and horizontal lines of the N64 logo cross. A white
 * backdrop shows through the gaps.
 */
constexpr float kCrossOffsetX = -0.193f; /* of min(W, H), left of centre */
constexpr float kCrossOffsetY = 0.1185f; /* of min(W, H), below centre */
constexpr float kCrossHalfV = 0.0425f;   /* half width of the vertical line */
constexpr float kCrossHalfH = 0.026f;    /* half height of the horizontal line */

struct PanelRect {
    ImVec2 min;
    ImVec2 max;
};

bool PanelIsRight(int idx) {
    return idx < 2;
}

bool PanelIsBottom(int idx) {
    return (idx & 1) != 0;
}

PanelRect BuildPanelRect(int idx, float W, float H) {
    const float m = ImMin(W, H);
    const float x0 = W * 0.5f + kCrossOffsetX * m;
    const float y0 = H * 0.5f + kCrossOffsetY * m;
    const float gv = kCrossHalfV * m;
    const float gh = kCrossHalfH * m;
    const bool right = PanelIsRight(idx);
    const bool bottom = PanelIsBottom(idx);

    PanelRect r;
    r.min.x = right ? (x0 + gv) : 0.0f;
    r.min.y = bottom ? (y0 + gh) : 0.0f;
    r.max.x = right ? W : (x0 - gv);
    r.max.y = bottom ? H : (y0 - gh);
    return r;
}

ImU32 Shade(ImU32 color, float mul, float alpha) {
    const float a = ((color >> IM_COL32_A_SHIFT) & 0xFF) * alpha;
    const int r = static_cast<int>(ImMin(255.0f, ((color >> IM_COL32_R_SHIFT) & 0xFF) * mul));
    const int g = static_cast<int>(ImMin(255.0f, ((color >> IM_COL32_G_SHIFT) & 0xFF) * mul));
    const int b = static_cast<int>(ImMin(255.0f, ((color >> IM_COL32_B_SHIFT) & 0xFF) * mul));
    return IM_COL32(r, g, b, static_cast<int>(ImClamp(a, 0.0f, 255.0f)));
}

std::string FindAsset(const std::string& relative_path) {
    std::vector<std::filesystem::path> roots = {
        std::filesystem::path(ssb64::RealAppBundlePath()),
        std::filesystem::current_path(),
    };
    for (const auto& root : roots) {
        auto dir = root;
        while (!dir.empty()) {
            const auto candidate = dir / relative_path;
            std::error_code ec;
            if (std::filesystem::exists(candidate, ec)) {
                return candidate.string();
            }
            const auto parent = dir.parent_path();
            if (parent.empty() || parent == dir) {
                break;
            }
            dir = parent;
        }
    }
    return {};
}

/* ── fonts ──────────────────────────────────────────────────────────────── */

void EnsureFonts() {
    if (sFontsTried) {
        return;
    }
    sFontsTried = true;

    const std::string path = FindAsset("assets/custom/fonts/Montserrat-Regular.ttf");
    if (path.empty()) {
        SPDLOG_WARN("MainMenuOverlay: Montserrat-Regular.ttf not found, using default font");
        return;
    }

    ImGuiIO& io = ImGui::GetIO();
    ImFontConfig textCfg;
    textCfg.OversampleH = 1;
    textCfg.OversampleV = 1;
    textCfg.PixelSnapH = true;
    constexpr float kBakePx = 64.0f;
    sLabelFont = io.Fonts->AddFontFromFileTTF(path.c_str(), kBakePx, &textCfg);

    /* Merge the FontAwesome glyphs already bundled with libultraship so the
     * panels can show an icon above each label. */
    static const ImWchar kIconsRanges[] = { ICON_MIN_FA, ICON_MAX_16_FA, 0 };
    ImFontConfig iconCfg;
    iconCfg.MergeMode = true;
    iconCfg.PixelSnapH = true;
    iconCfg.GlyphMinAdvanceX = kBakePx * 0.75f;
    io.Fonts->AddFontFromMemoryCompressedBase85TTF(fontawesome_compressed_data_base85, kBakePx * 0.75f, &iconCfg,
                                                   kIconsRanges);
}

/* ── retro text ─────────────────────────────────────────────────────────── */

float SpacedTextWidth(ImFont* font, float size, const char* text, float tracking) {
    float w = 0.0f;
    for (const char* p = text; *p; ++p) {
        const char buf[2] = { *p, '\0' };
        w += font->CalcTextSizeA(size, FLT_MAX, 0.0f, buf).x + tracking;
    }
    return w > 0.0f ? (w - tracking) : 0.0f;
}

/* Arcade-style lettering: spaced characters with a thick black outline and
 * hard drop shadow (no blur). */
void DrawRetroText(ImDrawList* dl, ImFont* font, float size, ImVec2 pos, ImU32 fill, const char* text,
                   float tracking, float outline, float alpha) {
    const ImU32 ink = IM_COL32(0, 0, 0, static_cast<int>(255 * alpha));
    static const float kOffsets[8][2] = {
        { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 }, { -1, -1 }, { 1, -1 }, { -1, 1 }, { 1, 1 },
    };
    for (int pass = 0; pass < 2; pass++) {
        float x = pos.x;
        for (const char* p = text; *p; ++p) {
            const char buf[2] = { *p, '\0' };
            if (*p != ' ') {
                if (pass == 0) {
                    for (const auto& o : kOffsets) {
                        dl->AddText(font, size, ImVec2(x + o[0] * outline, pos.y + o[1] * outline), ink, buf);
                    }
                    dl->AddText(font, size, ImVec2(x + outline, pos.y + outline * 1.5f), ink, buf);
                } else {
                    dl->AddText(font, size, ImVec2(x, pos.y), fill, buf);
                }
            }
            x += font->CalcTextSizeA(size, FLT_MAX, 0.0f, buf).x + tracking;
        }
    }
}

void DrawRetroGlyph(ImDrawList* dl, ImFont* font, float size, ImVec2 pos, ImU32 fill, const char* glyph,
                    float outline, float alpha) {
    const ImU32 ink = IM_COL32(0, 0, 0, static_cast<int>(255 * alpha));
    static const float kOffsets[8][2] = {
        { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 }, { -1, -1 }, { 1, -1 }, { -1, 1 }, { 1, 1 },
    };
    for (const auto& o : kOffsets) {
        dl->AddText(font, size, ImVec2(pos.x + o[0] * outline, pos.y + o[1] * outline), ink, glyph);
    }
    dl->AddText(font, size, ImVec2(pos.x + outline, pos.y + outline * 1.5f), ink, glyph);
    dl->AddText(font, size, pos, fill, glyph);
}

/* ── panel drawing ──────────────────────────────────────────────────────── */

void DrawPanel(ImDrawList* dl, int idx, const PanelRect& rect, float W, float H, bool selected, float selT,
               float alpha) {
    const PanelDef& def = kPanels[idx];

    /* Flat retro fills: dimmed until selected, bright when active. */
    const float fillMul = selected ? 1.14f : 0.70f;
    dl->AddRectFilled(rect.min, rect.max, Shade(def.base, fillMul, alpha));

    /* Hard-edged bevel bands (no gradients): light top/left, dark bottom/right. */
    const float bev = ImMax(6.0f, ImMin(rect.max.x - rect.min.x, rect.max.y - rect.min.y) * 0.015f);
    dl->AddRectFilled(rect.min, ImVec2(rect.max.x, rect.min.y + bev), Shade(def.base, fillMul + 0.28f, alpha));
    dl->AddRectFilled(rect.min, ImVec2(rect.min.x + bev, rect.max.y), Shade(def.base, fillMul + 0.28f, alpha));
    dl->AddRectFilled(ImVec2(rect.min.x, rect.max.y - bev), rect.max, Shade(def.base, fillMul - 0.30f, alpha));
    dl->AddRectFilled(ImVec2(rect.max.x - bev, rect.min.y), rect.max, Shade(def.base, fillMul - 0.30f, alpha));

    /* Chunky black keyline around each panel. Selected = thicker black frame. */
    const ImU32 keyline = IM_COL32(0, 0, 0, static_cast<int>(255 * alpha));
    const float border = selected ? 8.0f : 5.0f;
    dl->AddRect(rect.min, rect.max, keyline, 0.0f, 0, border);
    if (selected) {
        /* Second black inner line: hard retro double frame. */
        const ImVec2 a(rect.min.x + border + 3.0f, rect.min.y + border + 3.0f);
        const ImVec2 b(rect.max.x - border - 3.0f, rect.max.y - border - 3.0f);
        dl->AddRect(a, b, keyline, 0.0f, 0, 3.0f);
    }

    /* Label block: icon above one or two lines of spaced uppercase text. */
    ImFont* font = sLabelFont ? sLabelFont : ImGui::GetFont();
    const float bw = rect.max.x - rect.min.x;
    const float bh = rect.max.y - rect.min.y;
    const float centerX = 0.5f * (rect.min.x + rect.max.x);
    const float centerY = 0.5f * (rect.min.y + rect.max.y);
    const float maxW = 0.60f * bw;
    const float maxH = 0.62f * bh;

    auto blockDims = [&](float size, float& outW, float& outH) {
        const float tracking = size * 0.07f;
        const ImVec2 iconSz = font->CalcTextSizeA(size * 0.60f, FLT_MAX, 0.0f, def.icon);
        const float lineH = font->CalcTextSizeA(size, FLT_MAX, 0.0f, "AG").y;
        outW = iconSz.x;
        for (int i = 0; i < def.lineCount; i++) {
            outW = ImMax(outW, SpacedTextWidth(font, size, def.lines[i], tracking));
        }
        outH = iconSz.y + size * 0.14f + lineH * def.lineCount * 0.96f;
    };

    float px = ImMin(0.11f * H, 0.16f * ImMin(bw, bh));
    px = ImMax(px, 10.0f);
    float blockW = 0.0f;
    float blockH = 0.0f;
    blockDims(px, blockW, blockH);
    const float fitW = blockW > 0.0f ? maxW / blockW : 1.0f;
    const float fitH = blockH > 0.0f ? maxH / blockH : 1.0f;
    px *= ImMin(1.0f, ImMin(fitW, fitH));
    blockDims(px, blockW, blockH);

    const float tracking = px * 0.07f;
    const float outline = ImMax(1.5f, px * 0.045f);
    const ImU32 textFill = IM_COL32(255, 255, 255, static_cast<int>((selected ? 255 : 215) * alpha));
    const ImVec2 iconSz = font->CalcTextSizeA(px * 0.60f, FLT_MAX, 0.0f, def.icon);
    const float lineH = font->CalcTextSizeA(px, FLT_MAX, 0.0f, "AG").y;

    const float blockTop = centerY - blockH * 0.5f;
    DrawRetroGlyph(dl, font, px * 0.60f, ImVec2(centerX - iconSz.x * 0.5f, blockTop), textFill, def.icon, outline,
                   alpha);

    float lineY = blockTop + iconSz.y + px * 0.14f;
    for (int i = 0; i < def.lineCount; i++) {
        const float lineW = SpacedTextWidth(font, px, def.lines[i], tracking);
        DrawRetroText(dl, font, px, ImVec2(centerX - lineW * 0.5f, lineY), textFill, def.lines[i], tracking, outline,
                      alpha);
        lineY += lineH * 0.96f;
    }

    if (selected) {
        /* Chunky white underline grows in when the selection changes. */
        const float lineW = blockW * (0.30f + 0.70f * selT);
        const float barH = ImMax(4.0f, px * 0.12f);
        const float barY = blockTop + blockH + px * 0.10f;
        const float barX = centerX - lineW * 0.5f;
        dl->AddRectFilled(ImVec2(barX - 2.0f, barY - 2.0f), ImVec2(barX + lineW + 2.0f, barY + barH + 2.0f),
                          IM_COL32(0, 0, 0, static_cast<int>(255 * alpha)));
        dl->AddRectFilled(ImVec2(barX, barY), ImVec2(barX + lineW, barY + barH),
                          IM_COL32(255, 255, 255, static_cast<int>(255 * alpha)));
    }
}

} // namespace

MainMenuOverlay::MainMenuOverlay() : Ship::GuiWindow("gOpenMainMenuOverlay", "MainMenuOverlay") {
}

void MainMenuOverlay::InitElement() {
    /* Must run before the first ImGui frame: AddFontFromFileTTF asserts once
     * the font atlas is built (the previous Draw-time call aborted the app
     * when entering the main menu). */
    EnsureFonts();
}

void MainMenuOverlay::UpdateElement() {
}

void MainMenuOverlay::DrawElement() {
}

void MainMenuOverlay::Draw() {
    auto context = Ship::Context::GetInstance();
    if (!context) {
        return;
    }
    auto window = context->GetWindow();
    if (!window) {
        return;
    }
    auto gui = window->GetGui();
    if (!gui) {
        return;
    }

    if (port_diag_get_scene_curr() != kModeSelectScene) {
        if (sInMenu) {
            sInMenu = false;
            sLastSelection = -1;
        }
        return;
    }

    /* Never draw on top of the port's ESC menu. */
    if (auto menu = gui->GetMenu(); menu && menu->IsVisible()) {
        return;
    }

    const double now = ImGui::GetTime();
    if (!sInMenu) {
        sInMenu = true;
        sLastSelection = -1;
    }

    const ImVec2 display = ImGui::GetIO().DisplaySize;
    const float W = display.x;
    const float H = display.y;
    if (W < 64.0f || H < 64.0f) {
        return;
    }

    const int selection = port_mainmenu_get_selection();
    if (selection != sLastSelection) {
        sLastSelection = selection;
        sSelectionTime = now;
    }
    const float selT = static_cast<float>(ImClamp((now - sSelectionTime) / 0.16, 0.0, 1.0));
    const float alpha = 1.0f;

    ImDrawList* dl = ImGui::GetForegroundDrawList();

    /* Black backdrop shows through the cross-shaped gaps between the four
     * full-screen panels. */
    dl->AddRectFilled(ImVec2(0.0f, 0.0f), ImVec2(W, H), IM_COL32(0, 0, 0, static_cast<int>(255 * alpha)));

    for (int i = 0; i < 4; i++) {
        const PanelRect rect = BuildPanelRect(i, W, H);
        DrawPanel(dl, i, rect, W, H, (i == selection), selT, alpha);
    }
}

} // namespace ssb64

#include "cockpit_menu.hpp"
#include "../render/font.hpp"
#include "../config/app_config.hpp"

#include <imgui.h>
#include <imgui_impl_sdl2.h>
#include <imgui_impl_sdlrenderer2.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <vector>

namespace haxball {

namespace {

static const char* kQuickEmojiList[14] = {
    "⚫", "🌑", "🔴", "🔵", "🟢", "🟣", "⚡", "⚔️", "🛸", "🚀", "🌌", "⛰️", "🤖", "💀"
};

static bool fileExists(const std::string& p) {
    if (FILE* f = std::fopen(p.c_str(), "rb")) {
        std::fclose(f);
        return true;
    }
    return false;
}

static std::string resolveFont(const std::string& rel) {
    if (fileExists(rel)) return rel;
    std::string up = "../" + rel;
    if (fileExists(up)) return up;
    return "";
}

static inline ImU32 rgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) {
    return IM_COL32(r, g, b, a);
}

static inline ImU32 withAlpha(ImU32 col, uint8_t a) {
    return (col & 0x00FFFFFFu) | (static_cast<ImU32>(a) << 24);
}

static constexpr ImU32 kAccentPalette[5] = {
    IM_COL32(16, 185, 129, 255),  // 0: Emerald
    IM_COL32(14, 165, 233, 255),  // 1: Sky
    IM_COL32(139, 92, 246, 255),  // 2: Violet
    IM_COL32(245, 158, 11, 255),  // 3: Amber
    IM_COL32(244, 63, 94, 255)    // 4: Rose
};

// Dynamic Light/Dark Theme Palette
struct MenuTheme {
    bool light = false;
    ImU32 accent = kAccentPalette[0];
    ImU32 accentSoft = 0;
    ImU32 windowBg = 0;
    ImU32 headerBg = 0;
    ImU32 cardBg = 0;
    ImU32 cardHover = 0;
    ImU32 border = 0;
    ImU32 borderStrong = 0;
    ImU32 text = 0;
    ImU32 textMuted = 0;
    ImU32 textDim = 0;
    ImU32 trackBg = 0;
    ImU32 pillOffBg = 0;
    ImU32 knobCol = 0;
    ImU32 badgeBg = 0;
};

static MenuTheme buildTheme(bool lightMode, int accentIdx, float opacity) {
    MenuTheme th;
    th.light = lightMode;
    th.accent = kAccentPalette[std::clamp(accentIdx, 0, 4)];
    th.accentSoft = (th.accent & 0x00FFFFFFu) | (static_cast<ImU32>(lightMode ? 48 : 56) << 24);
    uint8_t winA = static_cast<uint8_t>(std::clamp(opacity, 0.65f, 1.0f) * 255.0f);

    if (!lightMode) {
        // Authentic HaxBall matte dark-slate palette
        th.windowBg     = rgba(26, 33, 37, winA);
        th.headerBg     = rgba(19, 25, 28, winA);
        th.cardBg       = rgba(20, 26, 29, 245);
        th.cardHover    = rgba(33, 43, 48, 255);
        th.border       = rgba(42, 54, 61, 255);
        th.borderStrong = rgba(64, 82, 92, 255);
        th.text         = rgba(235, 241, 245, 255);
        th.textMuted    = rgba(154, 169, 178, 255);
        th.textDim      = rgba(104, 120, 130, 255);
        th.trackBg      = rgba(13, 18, 20, 255);
        th.pillOffBg    = rgba(48, 60, 68, 255);
        th.knobCol      = rgba(255, 255, 255, 255);
        th.badgeBg      = rgba(28, 37, 42, 255);
    } else {
        th.windowBg     = rgba(242, 245, 248, winA);
        th.headerBg     = rgba(255, 255, 255, winA);
        th.cardBg       = rgba(255, 255, 255, 255);
        th.cardHover    = rgba(235, 240, 246, 255);
        th.border       = rgba(212, 220, 230, 255);
        th.borderStrong = rgba(174, 188, 204, 255);
        th.text         = rgba(20, 28, 36, 255);
        th.textMuted    = rgba(82, 96, 112, 255);
        th.textDim      = rgba(124, 138, 154, 255);
        th.trackBg      = rgba(220, 228, 236, 255);
        th.pillOffBg    = rgba(194, 204, 216, 255);
        th.knobCol      = rgba(255, 255, 255, 255);
        th.badgeBg      = rgba(236, 241, 246, 255);
    }
    return th;
}

static MenuTheme gTheme;

// ----------------------------------------------------------------------------
// HaxBall-Simple Borderless Flat UI Primitives (Zero Box Clutter!)
// ----------------------------------------------------------------------------

static void uiPanelBg(ImVec2 p0, float w, float h) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p0, ImVec2(p0.x + w, p0.y + h), gTheme.cardBg, 5.0f);
    dl->AddRect(p0, ImVec2(p0.x + w, p0.y + h), gTheme.border, 5.0f, 0, 1.0f);
}

static void uiGroupLabel(const char* title, float width) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImVec2 tsz = ImGui::CalcTextSize(title);
    dl->AddText(ImVec2(p.x + 2.0f, p.y), gTheme.textDim, title);
    ImGui::Dummy(ImVec2(width, tsz.y + 3.0f));
}

// Clean borderless HaxBall-style toggle item (hover tint + text + minimal switch)
static bool uiFlatToggle(const char* id, const char* label, const char* hotkey, bool& value, float width, float height = 24.0f) {
    ImVec2 p = ImGui::GetCursorScreenPos();
    bool clicked = ImGui::InvisibleButton(id, ImVec2(width, height));
    bool hovered = ImGui::IsItemHovered();
    if (clicked) value = !value;

    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 pMax(p.x + width, p.y + height);

    if (hovered) {
        dl->AddRectFilled(p, pMax, gTheme.cardHover, 4.0f);
    }

    // Compact sleek switch pill on the right
    const float swW = 28.0f;
    const float swH = 14.0f;
    ImVec2 sw0(pMax.x - swW - 6.0f, p.y + (height - swH) * 0.5f);
    ImVec2 sw1(sw0.x + swW, sw0.y + swH);
    dl->AddRectFilled(sw0, sw1, value ? gTheme.accent : gTheme.pillOffBg, swH * 0.5f);

    float knobR = 5.0f;
    float knobX = value ? (sw1.x - knobR - 2.0f) : (sw0.x + knobR + 2.0f);
    dl->AddCircleFilled(ImVec2(knobX, (sw0.y + sw1.y) * 0.5f), knobR, gTheme.knobCol, 14);

    // Label + quiet shortcut hint
    ImVec2 lsz = ImGui::CalcTextSize(label);
    float ly = p.y + (height - lsz.y) * 0.5f;
    dl->AddText(ImVec2(p.x + 7.0f, ly), value ? gTheme.text : gTheme.textMuted, label);

    if (hotkey && hotkey[0]) {
        char kbuf[12];
        std::snprintf(kbuf, sizeof(kbuf), "[%s]", hotkey);
        ImVec2 ksz = ImGui::CalcTextSize(kbuf);
        float kx = p.x + 7.0f + lsz.x + 4.0f;
        if (kx + ksz.x < sw0.x - 4.0f) {
            dl->AddText(ImVec2(kx, ly), gTheme.textDim, kbuf);
        }
    }

    return clicked;
}

// Clean single-line borderless HaxBall-style slider: [Label]  [---o---]  [Value]
static bool uiFlatSlider(const char* id, const char* label, const char* valText, float normVal, float width, float& outNewNorm, float labelW = 104.0f, float valW = 66.0f, ImU32 customAccent = 0) {
    const float h = 23.0f;
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton(id, ImVec2(width, h));
    bool hovered = ImGui::IsItemHovered();
    bool active = ImGui::IsItemActive();

    outNewNorm = std::clamp(normVal, 0.0f, 1.0f);
    bool changed = false;

    const float trackX0 = p.x + labelW + 6.0f;
    const float trackX1 = p.x + width - valW - 6.0f;
    const float trackW = std::max(20.0f, trackX1 - trackX0);

    if (active) {
        float mx = ImGui::GetIO().MousePos.x;
        float t = std::clamp((mx - trackX0) / trackW, 0.0f, 1.0f);
        if (std::abs(t - outNewNorm) > 1e-4f) {
            outNewNorm = t;
            changed = true;
        }
    }

    ImU32 acc = (customAccent != 0) ? customAccent : gTheme.accent;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 pMax(p.x + width, p.y + h);

    if (hovered || active) {
        dl->AddRectFilled(p, pMax, gTheme.cardHover, 4.0f);
    }

    ImVec2 lsz = ImGui::CalcTextSize(label);
    ImVec2 vsz = ImGui::CalcTextSize(valText);
    float ty = p.y + (h - lsz.y) * 0.5f;
    dl->AddText(ImVec2(p.x + 7.0f, ty), hovered || active ? gTheme.text : gTheme.textMuted, label);
    dl->AddText(ImVec2(pMax.x - vsz.x - 7.0f, ty), acc, valText);

    // Sleek 4px track + crisp thumb
    float cy = p.y + h * 0.5f;
    dl->AddRectFilled(ImVec2(trackX0, cy - 2.0f), ImVec2(trackX1, cy + 2.0f), gTheme.trackBg, 2.0f);
    float fillX = trackX0 + outNewNorm * trackW;
    if (fillX > trackX0 + 1.0f) {
        dl->AddRectFilled(ImVec2(trackX0, cy - 2.0f), ImVec2(fillX, cy + 2.0f), acc, 2.0f);
    }
    float knobR = active ? 5.8f : (hovered ? 5.2f : 4.6f);
    dl->AddCircleFilled(ImVec2(fillX, cy), knobR, acc, 16);
    dl->AddCircleFilled(ImVec2(fillX, cy), knobR - 1.6f, gTheme.knobCol, 16);

    return changed;
}

static bool uiSegmented(const char* idPrefix, const char* label, const char* const* opts, int count, int& current, float width) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p = ImGui::GetCursorScreenPos();
    bool hasLabel = (label && label[0]);
    float labelW = hasLabel ? 116.0f : 0.0f;
    float barH = 24.0f;

    if (hasLabel) {
        ImVec2 lsz = ImGui::CalcTextSize(label);
        dl->AddText(ImVec2(p.x + 6.0f, p.y + (barH - lsz.y) * 0.5f), gTheme.textMuted, label);
    }

    ImVec2 b0(p.x + labelW, p.y);
    ImVec2 b1(p.x + width, p.y + barH);
    float barW = b1.x - b0.x;
    dl->AddRectFilled(b0, b1, gTheme.trackBg, 4.0f);

    float btnW = barW / static_cast<float>(count);
    bool changed = false;

    for (int i = 0; i < count; ++i) {
        ImVec2 s0(b0.x + i * btnW, b0.y);
        ImVec2 s1(b0.x + (i + 1) * btnW, b1.y);
        ImGui::SetCursorScreenPos(s0);
        char bid[64];
        std::snprintf(bid, sizeof(bid), "%s_%d", idPrefix, i);
        bool clk = ImGui::InvisibleButton(bid, ImVec2(btnW, barH));
        bool hov = ImGui::IsItemHovered();
        if (clk && current != i) {
            current = i;
            changed = true;
        }

        bool sel = (current == i);
        if (sel) {
            dl->AddRectFilled(ImVec2(s0.x + 1.5f, s0.y + 1.5f), ImVec2(s1.x - 1.5f, s1.y - 1.5f), gTheme.accent, 3.0f);
        } else if (hov) {
            dl->AddRectFilled(ImVec2(s0.x + 1.5f, s0.y + 1.5f), ImVec2(s1.x - 1.5f, s1.y - 1.5f), gTheme.cardHover, 3.0f);
        }

        ImVec2 tsz = ImGui::CalcTextSize(opts[i]);
        ImU32 txtCol = sel ? rgba(255, 255, 255, 255) : (hov ? gTheme.text : gTheme.textMuted);
        dl->AddText(ImVec2(s0.x + (btnW - tsz.x) * 0.5f, s0.y + (barH - tsz.y) * 0.5f), txtCol, opts[i]);
    }

    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + barH + 5.0f));
    return changed;
}

static bool uiMiniBtn(const char* id, const char* label, float w, float h, bool active = false) {
    ImVec2 p = ImGui::GetCursorScreenPos();
    bool clicked = ImGui::InvisibleButton(id, ImVec2(w, h));
    bool hovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p1(p.x + w, p.y + h);

    dl->AddRectFilled(p, p1, active ? gTheme.accent : (hovered ? gTheme.cardHover : gTheme.trackBg), 4.0f);
    if (!active && hovered) {
        dl->AddRect(p, p1, gTheme.borderStrong, 4.0f, 0, 1.0f);
    }

    ImVec2 tsz = ImGui::CalcTextSize(label);
    ImU32 tc = active ? rgba(255, 255, 255, 255) : (hovered ? gTheme.text : gTheme.textMuted);
    dl->AddText(ImVec2(p.x + (w - tsz.x) * 0.5f, p.y + (h - tsz.y) * 0.5f), tc, label);
    return clicked;
}

} // namespace

// ============================================================================
// Lifecycle
// ============================================================================

CockpitMenu::CockpitMenu() {
    x88ItemMask = AppConfig::kDefaultX88Mask;
}

CockpitMenu::~CockpitMenu() {
    shutdown();
}

bool CockpitMenu::init(SDL_Window* window, SDL_Renderer* renderer) {
    if (initialized) return true;
    if (!window || !renderer) return false;

    sdlWindow = window;
    sdlRenderer = renderer;

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;

    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowPadding = ImVec2(0.0f, 0.0f);
    style.FramePadding = ImVec2(6.0f, 4.0f);
    style.ItemSpacing = ImVec2(6.0f, 6.0f);
    style.WindowRounding = 10.0f;
    style.WindowBorderSize = 1.0f;

    ImFontConfig cfg;
    cfg.OversampleH = 2;
    cfg.OversampleV = 2;
    cfg.PixelSnapH = true;

    std::string regPath = resolveFont("assets/fonts/Lato-Medium.ttf");
    std::string boldPath = resolveFont("assets/fonts/Lato-Bold.ttf");
    std::string fallbackPath = resolveFont("assets/fonts/font.ttf");

    if (!regPath.empty()) {
        fontRegular = io.Fonts->AddFontFromFileTTF(regPath.c_str(), 14.0f, &cfg);
    } else if (!fallbackPath.empty()) {
        fontRegular = io.Fonts->AddFontFromFileTTF(fallbackPath.c_str(), 14.0f, &cfg);
    }
    if (!boldPath.empty()) {
        fontBold = io.Fonts->AddFontFromFileTTF(boldPath.c_str(), 14.0f, &cfg);
        fontSmall = io.Fonts->AddFontFromFileTTF(boldPath.c_str(), 13.0f, &cfg);
    }
    if (!fontRegular) fontRegular = io.Fonts->AddFontDefault();
    if (!fontBold) fontBold = fontRegular;
    if (!fontSmall) fontSmall = fontBold;

    if (!ImGui_ImplSDL2_InitForSDLRenderer(window, renderer)) {
        ImGui::DestroyContext();
        return false;
    }
    if (!ImGui_ImplSDLRenderer2_Init(renderer)) {
        ImGui_ImplSDL2_Shutdown();
        ImGui::DestroyContext();
        return false;
    }

    loadEmojiTextures();
    initialized = true;
    return true;
}

void CockpitMenu::shutdown() {
    if (!initialized) return;
    destroyEmojiTextures();
    ImGui_ImplSDLRenderer2_Shutdown();
    ImGui_ImplSDL2_Shutdown();
    ImGui::DestroyContext();
    sdlWindow = nullptr;
    sdlRenderer = nullptr;
    initialized = false;
}

void CockpitMenu::loadEmojiTextures() {
    if (!sdlRenderer) return;
    for (int i = 0; i < 14; ++i) {
        auto cps = FontRenderer::decodeNormalizedUTF8(kQuickEmojiList[i]);
        if (cps.empty()) continue;
        int w = 0, h = 0;
        std::vector<uint32_t> rgbaPx;
        if (FontRenderer::decodeColorEmojiRGBA(cps[0], w, h, rgbaPx) && w > 0 && h > 0) {
            SDL_Texture* tex = SDL_CreateTexture(sdlRenderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, w, h);
            if (tex) {
                SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
                SDL_SetTextureScaleMode(tex, SDL_ScaleModeLinear);
                SDL_UpdateTexture(tex, nullptr, rgbaPx.data(), w * static_cast<int>(sizeof(uint32_t)));
                emojiTextures[i] = tex;
            }
        }
    }
}

void CockpitMenu::destroyEmojiTextures() {
    for (auto*& tex : emojiTextures) {
        if (tex) {
            SDL_DestroyTexture(tex);
            tex = nullptr;
        }
    }
}

bool CockpitMenu::wantsTextInput() const {
    return initialized && ImGui::GetIO().WantTextInput;
}

bool CockpitMenu::processEvent(const SDL_Event& rawEvent, bool menuOpen) {
    if (!initialized || !menuOpen) return false;

    // Live hotkey capture in the Keys tab intercepts keyboard events before anything else
    if (capturingKeyPtr != nullptr) {
        if (rawEvent.type == SDL_KEYDOWN) {
            if (rawEvent.key.repeat == 0) {
                SDL_Keycode sym = AppConfig::resolveKeycode(rawEvent.key.keysym);
                if (sym == SDLK_ESCAPE) {
                    capturingKeyPtr = nullptr;
                    capturingKeyName.clear();
                } else if (sym == SDLK_BACKSPACE || sym == SDLK_DELETE) {
                    *capturingKeyPtr = 0;
                    capturingKeyPtr = nullptr;
                    capturingKeyName.clear();
                    AppConfig::get().save();
                } else {
                    *capturingKeyPtr = static_cast<int>(sym);
                    capturingKeyPtr = nullptr;
                    capturingKeyName.clear();
                    AppConfig::get().save();
                }
            }
            return true;
        }
        if (rawEvent.type == SDL_KEYUP || rawEvent.type == SDL_TEXTINPUT) {
            return true;
        }
    }

    ImGui_ImplSDL2_ProcessEvent(&rawEvent);

    if (rawEvent.type == SDL_MOUSEBUTTONDOWN ||
        rawEvent.type == SDL_MOUSEBUTTONUP ||
        rawEvent.type == SDL_MOUSEMOTION ||
        rawEvent.type == SDL_MOUSEWHEEL) {
        return true;
    }
    if ((rawEvent.type == SDL_KEYDOWN || rawEvent.type == SDL_KEYUP || rawEvent.type == SDL_TEXTINPUT) &&
        ImGui::GetIO().WantTextInput) {
        return true;
    }
    return false;
}

// ============================================================================
// Classic CS:GO x88 Plain-Text Status HUD + Inline Ctrl/Alt + Arrow Editing
// ============================================================================

bool CockpitMenu::handleX88KeyDown(
    SDL_Keycode sym,
    SDL_Keymod mods,
    bool isRepeat,
    GameRenderer& gr,
    HaxballClient& client,
    const World* world,
    bool isMultiplayer,
    OverlayAction& outAction
) {
    outAction = OverlayAction::None;
    if (!showX88Hud) return false;

    auto& a = gr.assistant;
    auto& st = gr.settings;
    const auto& cfg = AppConfig::get();

    auto isBoundToCore = [&](SDL_Keycode k) -> bool {
        return AppConfig::keyMatchesAny(k, cfg.keyMoveUp, cfg.keyMoveUpAlt, cfg.keyMoveDown, cfg.keyMoveDownAlt) ||
               AppConfig::keyMatchesAny(k, cfg.keyMoveLeft, cfg.keyMoveLeftAlt, cfg.keyMoveRight, cfg.keyMoveRightAlt) ||
               AppConfig::keyMatchesAny(k, cfg.keyKick, cfg.keyKickAlt1, cfg.keyKickAlt2, cfg.keyKickAlt3);
    };

    // 1. Ctrl or Alt + feature shortcut selects (or deselects) that row on x88 (uses live AppConfig keybinds!)
    if ((mods & (KMOD_CTRL | KMOD_ALT)) != 0 && !isBoundToCore(sym)) {
        X88Item hit = X88Item::None;
        if (AppConfig::keyMatches(sym, cfg.keyAutoGoal)) {
            hit = X88Item::AutoGoal;
        } else if (AppConfig::keyMatches(sym, cfg.keyAnyGoal)) {
            hit = X88Item::AnyGoal;
        } else if (AppConfig::keyMatches(sym, cfg.keyAutoSave)) {
            hit = X88Item::AutoSave;
        } else if (AppConfig::keyMatches(sym, cfg.keySmartGk)) {
            hit = X88Item::SmartGk;
        } else if (AppConfig::keyMatches(sym, cfg.keyPenaltyGk)) {
            hit = X88Item::PenaltyGk;
        } else if (AppConfig::keyMatches(sym, cfg.keyAntiOpMode)) {
            hit = X88Item::AntiOpMode;
        } else if (AppConfig::keyMatches(sym, cfg.keyAntiFakeShot)) {
            hit = X88Item::AntiFakeShot;
        } else if (AppConfig::keyMatches(sym, cfg.keyFirstTouchSoft)) {
            hit = X88Item::FirstTouchSoft;
        } else if (AppConfig::keyMatches(sym, cfg.keyFakeToggle)) {
            hit = X88Item::FakeShot;
        } else if (AppConfig::keyMatches(sym, cfg.keyExtendFake)) {
            hit = X88Item::ExtendFake;
        } else if (AppConfig::keyMatchesAny(sym, cfg.keyFastFake, cfg.keyFastFakeAlt)) {
            hit = X88Item::FastFake;
        } else if (AppConfig::keyMatches(sym, cfg.keyRealShot)) {
            hit = X88Item::AutoClick;
        } else if (AppConfig::keyMatches(sym, cfg.keyAutoShake)) {
            hit = X88Item::AutoShaker;
        } else if (AppConfig::keyMatches(sym, cfg.keyBallOrbit)) {
            hit = X88Item::MoonOrbit;
        } else if (AppConfig::keyMatches(sym, cfg.keyPlayerBlock)) {
            hit = X88Item::PlayerBlock;
        } else if (AppConfig::keyMatches(sym, cfg.keySlowMove)) {
            hit = X88Item::SlowMove;
        } else if (AppConfig::keyMatches(sym, cfg.keyAxisAlign)) {
            hit = X88Item::AxisAlign;
        } else if (AppConfig::keyMatches(sym, cfg.keySlide)) {
            hit = X88Item::RsHelper;
        } else if (AppConfig::keyMatches(sym, cfg.keyFakeTyping)) {
            hit = X88Item::FakeTyping;
        } else if (AppConfig::keyMatches(sym, cfg.keyTypingSpam)) {
            hit = X88Item::TypeStrobe;
        } else if (AppConfig::keyMatchesAny(sym, cfg.keyExtrapDown, cfg.keyExtrapDownAlt, cfg.keyExtrapUp, cfg.keyExtrapUpAlt) || sym == SDLK_e) {
            hit = X88Item::Extrap;
        } else if (AppConfig::keyMatchesAny(sym, cfg.keyZoomIn, cfg.keyZoomOut)) {
            hit = X88Item::CameraZoom;
        } else if (AppConfig::keyMatches(sym, cfg.keyFieldRotation)) {
            hit = X88Item::FieldRotation;
        }

        if (hit != X88Item::None && isX88ItemEnabled(hit)) {
            if (!isRepeat) {
                x88SelectedItem = (x88SelectedItem == hit) ? X88Item::None : hit;
            }
            return true;
        }
    }

    // 2. Escape closes active x88 edit selection without opening the room lobby
    if (sym == SDLK_ESCAPE && x88SelectedItem != X88Item::None) {
        if (!isRepeat) {
            x88SelectedItem = X88Item::None;
        }
        return true;
    }

    // Helper: ordered list of visible x88 rows for Up/Down navigation
    auto getVisibleItems = [&]() -> std::vector<X88Item> {
        std::vector<X88Item> items;
        items.reserve(static_cast<size_t>(X88Item::Count));
        auto pushIf = [&](X88Item id, bool active) {
            if (!isX88ItemEnabled(id)) return;
            if (!x88ActiveOnly || active || x88SelectedItem == id) {
                items.push_back(id);
            }
        };
        pushIf(X88Item::AutoGoal,       a.autoGoalEnabled);
        pushIf(X88Item::AssistAutoGoal, a.assistAutoGoalEnabled);
        pushIf(X88Item::AnyGoal,        a.autoGoalAnyGoal);
        pushIf(X88Item::AutoSave,       a.autoSaveEnabled);
        pushIf(X88Item::SmartGk,        a.smartGkEnabled);
        pushIf(X88Item::PenaltyGk,      a.penaltyGkEnabled);
        pushIf(X88Item::AntiOpMode,     a.antiOpMode);
        pushIf(X88Item::AntiFakeShot,   a.antiFakeShotFilter);
        pushIf(X88Item::FirstTouchSoft, a.firstTouchCushionEnabled);
        pushIf(X88Item::AssistedTurn,   a.assistedTurnEnabled);
        pushIf(X88Item::FakeShot,       a.fakeShotEnabled);
        pushIf(X88Item::ExtendFake,     a.fakeShotExtendEnabled);
        pushIf(X88Item::FastFake,       a.holdingFastFakeKey);
        pushIf(X88Item::AutoClick,      a.holdingRealShotKey);
        pushIf(X88Item::AutoShaker,     a.holdingShakeKey);
        pushIf(X88Item::MoonOrbit,      a.holdingOrbitKey);
        pushIf(X88Item::PlayerBlock,    a.holdingPlayerBlockKey);
        pushIf(X88Item::SlowMove,       a.holdingSlowKey);
        pushIf(X88Item::AxisAlign,      a.holdingAxisAlignKey);
        pushIf(X88Item::RsHelper,       a.rsHelperEnabled);
        pushIf(X88Item::FakeTyping,     a.fakeTypingActive);
        pushIf(X88Item::TypeStrobe,     a.typingSpamEnabled);
        pushIf(X88Item::LiveAimLine,    a.showLiveAimTrajectory);
        pushIf(X88Item::BallRollLine,   a.showBallRollTrajectory);
        if (isX88ItemEnabled(X88Item::GambleBot) && gr.gambleBot.enabled) items.push_back(X88Item::GambleBot);
        if (isX88ItemEnabled(X88Item::Extrap))        items.push_back(X88Item::Extrap);
        if (isX88ItemEnabled(X88Item::PingDelay))     items.push_back(X88Item::PingDelay);
        if (isX88ItemEnabled(X88Item::AimDistance))   items.push_back(X88Item::AimDistance);
        if (isX88ItemEnabled(X88Item::LineOpacity))   items.push_back(X88Item::LineOpacity);
        if (isX88ItemEnabled(X88Item::Lookahead))     items.push_back(X88Item::Lookahead);
        if (isX88ItemEnabled(X88Item::CameraZoom))    items.push_back(X88Item::CameraZoom);
        if (isX88ItemEnabled(X88Item::FieldRotation)) items.push_back(X88Item::FieldRotation);
        return items;
    };

    // 3. Configurable x88 Up / Down keys navigate x88 rows (never steal keys bound to movement/kick unless Ctrl/Alt held!)
    bool isX88Up   = AppConfig::keyMatches(sym, cfg.keyX88Up);
    bool isX88Down = AppConfig::keyMatches(sym, cfg.keyX88Down);
    if (isX88Up || isX88Down) {
        if (isBoundToCore(sym) && (mods & (KMOD_CTRL | KMOD_ALT)) == 0) {
            return false;
        }
        auto items = getVisibleItems();
        if (items.empty()) return false;

        if (x88SelectedItem == X88Item::None) {
            if (!isRepeat) {
                x88SelectedItem = isX88Down ? items.front() : items.back();
            }
            return true;
        }

        int idx = -1;
        for (int i = 0; i < static_cast<int>(items.size()); ++i) {
            if (items[i] == x88SelectedItem) {
                idx = i;
                break;
            }
        }
        int n = static_cast<int>(items.size());
        if (idx < 0) {
            x88SelectedItem = items.front();
        } else {
            int nextIdx = (idx + (isX88Down ? 1 : -1) + n) % n;
            x88SelectedItem = items[nextIdx];
        }
        return true;
    }

    // 4. Configurable x88 Left / Right keys adjust the selected row's slider value (or toggle boolean)
    //    Never steal keys bound to movement/kick unless Ctrl/Alt is held!
    bool isX88Left  = AppConfig::keyMatches(sym, cfg.keyX88Left);
    bool isX88Right = AppConfig::keyMatches(sym, cfg.keyX88Right);
    if ((isX88Left || isX88Right) && x88SelectedItem != X88Item::None) {
        if (isBoundToCore(sym) && (mods & (KMOD_CTRL | KMOD_ALT)) == 0) {
            return false;
        }
        int dir = isX88Right ? 1 : -1;
        bool fast = (mods & KMOD_SHIFT) != 0;

        switch (x88SelectedItem) {
            case X88Item::AutoGoal:
                a.autoGoalAccuracy = std::clamp(a.autoGoalAccuracy + dir * (fast ? 5 : 1), 30, 100);
                outAction = OverlayAction::AssistanceChanged;
                break;

            case X88Item::AssistAutoGoal:
                if (!isRepeat) {
                    a.assistAutoGoalEnabled = !a.assistAutoGoalEnabled;
                    outAction = OverlayAction::AssistanceChanged;
                }
                break;

            case X88Item::AnyGoal:
                if (!isRepeat) {
                    std::vector<uint32_t> colors;
                    if (world && world->stadium) {
                        colors = TacticalAssistant::getAvailableGoalColors(*world->stadium);
                    }
                    if (!colors.empty()) {
                        // Cycle across: -1 (All) -> colors[0] -> colors[1] -> ...
                        int cur = 0;
                        if (a.autoGoalExcludeColor >= 0) {
                            uint32_t curC = static_cast<uint32_t>(a.autoGoalExcludeColor) & 0xFFFFFFu;
                            for (size_t i = 0; i < colors.size(); ++i) {
                                if ((colors[i] & 0xFFFFFFu) == curC) {
                                    cur = static_cast<int>(i) + 1;
                                    break;
                                }
                            }
                        }
                        int total = static_cast<int>(colors.size()) + 1;
                        int next = (cur + dir + total) % total;
                        if (next == 0) {
                            a.autoGoalExcludeColor = -1;
                        } else {
                            a.autoGoalExcludeColor = static_cast<int32_t>(colors[next - 1] & 0xFFFFFFu);
                            a.autoGoalAnyGoal = true;
                        }
                    } else {
                        a.autoGoalAnyGoal = !a.autoGoalAnyGoal;
                    }
                    outAction = OverlayAction::AssistanceChanged;
                }
                break;

            case X88Item::AutoSave:
                if (!isRepeat) {
                    a.autoSaveEnabled = !a.autoSaveEnabled;
                    outAction = OverlayAction::AssistanceChanged;
                }
                break;

            case X88Item::SmartGk:
                if (!isRepeat) {
                    a.smartGkEnabled = !a.smartGkEnabled;
                    if (a.smartGkEnabled) a.penaltyGkEnabled = false;
                    outAction = OverlayAction::AssistanceChanged;
                }
                break;

            case X88Item::PenaltyGk:
                if (!isRepeat) {
                    a.penaltyGkEnabled = !a.penaltyGkEnabled;
                    if (a.penaltyGkEnabled) a.smartGkEnabled = false;
                    outAction = OverlayAction::AssistanceChanged;
                }
                break;

            case X88Item::AntiOpMode:
                if (!isRepeat) {
                    a.antiOpMode = !a.antiOpMode;
                    outAction = OverlayAction::AssistanceChanged;
                }
                break;

            case X88Item::AntiFakeShot:
                if (!isRepeat) {
                    a.antiFakeShotFilter = !a.antiFakeShotFilter;
                    outAction = OverlayAction::AssistanceChanged;
                }
                break;

            case X88Item::FirstTouchSoft:
                if (!isRepeat) {
                    a.firstTouchCushionEnabled = !a.firstTouchCushionEnabled;
                    outAction = OverlayAction::AssistanceChanged;
                }
                break;

            case X88Item::AssistedTurn:
                if (!isRepeat) {
                    a.assistedTurnEnabled = !a.assistedTurnEnabled;
                    if (!a.assistedTurnEnabled) a.assistedTurnDir = 0;
                    outAction = OverlayAction::AssistanceChanged;
                }
                break;

            case X88Item::FakeShot:
                a.fakeShotIntervalMs = std::clamp(a.fakeShotIntervalMs + dir * (fast ? 50 : 10), 50, 1000);
                outAction = OverlayAction::AssistanceChanged;
                break;

            case X88Item::ExtendFake:
                a.fakeShotExtendTicks = std::clamp(a.fakeShotExtendTicks + dir, 0, 15);
                outAction = OverlayAction::AssistanceChanged;
                break;

            case X88Item::FastFake:
                a.fastFakeSpeedTicks = std::clamp(a.fastFakeSpeedTicks + dir, 1, 10);
                outAction = OverlayAction::AssistanceChanged;
                break;

            case X88Item::AutoClick:
                a.realShotIntervalMs = std::clamp(a.realShotIntervalMs + dir * (fast ? 25 : 5), 0, 1000);
                outAction = OverlayAction::AssistanceChanged;
                break;

            case X88Item::AutoShaker:
                a.autoShakeFrequencyTicks = std::clamp(a.autoShakeFrequencyTicks + dir, 1, 12);
                outAction = OverlayAction::AssistanceChanged;
                break;

            case X88Item::MoonOrbit:
                a.ballOrbitDistance = std::clamp(a.ballOrbitDistance + dir, 0, 15);
                outAction = OverlayAction::AssistanceChanged;
                break;

            case X88Item::PlayerBlock:
                if (!isRepeat) {
                    a.playerBlockToggleMode = !a.playerBlockToggleMode;
                    if (!a.playerBlockToggleMode) a.holdingPlayerBlockKey = false;
                    outAction = OverlayAction::AssistanceChanged;
                }
                break;

            case X88Item::SlowMove:
                a.slowSpeedPercent = std::clamp(a.slowSpeedPercent + dir * (fast ? 10 : 5), 10, 90);
                outAction = OverlayAction::AssistanceChanged;
                break;

            case X88Item::RsHelper:
                if (!isRepeat) {
                    a.rsHelperEnabled = !a.rsHelperEnabled;
                    outAction = OverlayAction::AssistanceChanged;
                }
                break;

            case X88Item::FakeTyping:
                if (!isRepeat) {
                    a.fakeTypingActive = !a.fakeTypingActive;
                    if (isMultiplayer) {
                        client.sendChatIndicator(a.fakeTypingActive);
                    }
                    outAction = OverlayAction::AssistanceChanged;
                }
                break;

            case X88Item::TypeStrobe:
                a.typingSpamSpeedMs = std::clamp(a.typingSpamSpeedMs + dir * (fast ? 25 : 5), 5, 500);
                outAction = OverlayAction::AssistanceChanged;
                break;

            case X88Item::LiveAimLine:
                if (!isRepeat) {
                    a.showLiveAimTrajectory = !a.showLiveAimTrajectory;
                    outAction = OverlayAction::AssistanceChanged;
                }
                break;

            case X88Item::BallRollLine:
                if (!isRepeat) {
                    a.showBallRollTrajectory = !a.showBallRollTrajectory;
                    outAction = OverlayAction::AssistanceChanged;
                }
                break;

            case X88Item::Extrap:
                st.extrapolationMs = std::clamp(st.extrapolationMs + dir * (fast ? 25 : 5), -200, 500);
                outAction = OverlayAction::ExtrapolationChanged;
                break;

            case X88Item::PingDelay:
                st.handicapMs = std::clamp(st.handicapMs + dir * (fast ? 25 : 5), 0, 250);
                outAction = OverlayAction::ExtrapolationChanged;
                break;

            case X88Item::AimDistance:
                a.aimLineDistance = std::clamp(a.aimLineDistance + dir * (fast ? 20 : 5), 20, 300);
                outAction = OverlayAction::AssistanceChanged;
                break;

            case X88Item::LineOpacity:
                a.lineOpacity = std::clamp(a.lineOpacity + dir * (fast ? 0.10f : 0.05f), 0.10f, 1.0f);
                outAction = OverlayAction::AssistanceChanged;
                break;

            case X88Item::Lookahead:
                a.trajectoryPreviewTicks = std::clamp(a.trajectoryPreviewTicks + dir * (fast ? 15 : 5), 30, 180);
                outAction = OverlayAction::AssistanceChanged;
                break;

            case X88Item::CameraZoom:
                gr.setZoom(std::clamp(gr.getZoom() + dir * (fast ? 0.20f : 0.05f), 0.50f, 2.50f));
                outAction = OverlayAction::AssistanceChanged;
                break;

            case X88Item::FieldRotation:
                if (!isRepeat) {
                    st.fieldRotation = (st.fieldRotation + dir + 5) % 5;
                    outAction = OverlayAction::AssistanceChanged;
                }
                break;

            default:
                break;
        }
        return true;
    }

    return false;
}

void CockpitMenu::drawX88Overlay(
    const GameRenderer& gr,
    const World* world,
    int pingMs,
    int fps,
    bool isSandbox,
    float dispW,
    float dispH
) {
    if (!showX88Hud) return;

    const auto& a = gr.assistant;
    const auto& st = gr.settings;
    const auto& cfg = AppConfig::get();

    uint8_t A = static_cast<uint8_t>(std::clamp(x88Opacity, 0.30f, 1.0f) * 255.0f);
    ImU32 colShadow = rgba(0, 0, 0, static_cast<uint8_t>(std::min(255, int(A) + 20)));
    ImU32 colHeader = rgba(125, 211, 252, A);
    ImU32 colName   = rgba(236, 242, 250, A);
    ImU32 colKey    = rgba(148, 163, 184, A);
    ImU32 colOn     = rgba(74, 222, 128, A);
    ImU32 colOff    = rgba(248, 113, 113, A);
    ImU32 colWarn   = rgba(250, 204, 21, A);
    ImU32 colDanger = rgba(251, 113, 133, A);
    ImU32 colInfo   = rgba(186, 230, 253, A);
    ImU32 colSel    = rgba(56, 189, 248, A);

    struct X88Row {
        X88Item id;
        const char* label;
        char key[16];
        char value[76];
        ImU32 valCol;
        bool isActive;
        int32_t swatchRgb = -1; // optional goal color chip
    };

    thread_local std::vector<X88Row> rows;
    rows.clear();
    if (rows.capacity() < 36) rows.reserve(36);

    auto pushRow = [&](X88Item id, const char* lbl, int keycode, const char* val, ImU32 col, bool active, int32_t swatch = -1) {
        X88Row r{};
        r.id = id;
        r.label = lbl;
        std::string ks = AppConfig::keyLabel(keycode);
        std::snprintf(r.key, sizeof(r.key), "%s", ks.c_str());
        std::snprintf(r.value, sizeof(r.value), "%s", val ? val : "");
        r.valCol = col;
        r.isActive = active;
        r.swatchRgb = swatch;
        rows.push_back(r);
    };

    auto addBool = [&](X88Item id, const char* lbl, int keycode, bool on, const char* extra = "", bool showExtraWhenOn = true) {
        if (!isX88ItemEnabled(id)) return;
        bool sel = (x88SelectedItem == id);
        if (x88ActiveOnly && !on && !sel) return;
        char valBuf[76];
        bool hasExtra = (extra && extra[0] != '\0');
        if (on) {
            bool showEx = hasExtra && x88ShowValues && (showExtraWhenOn || x88AlwaysShowValues || sel);
            if (showEx) std::snprintf(valBuf, sizeof(valBuf), "ON %s", extra);
            else std::snprintf(valBuf, sizeof(valBuf), "ON");
        } else {
            bool showEx = hasExtra && x88ShowValues && (x88AlwaysShowValues || sel);
            if (showEx) std::snprintf(valBuf, sizeof(valBuf), "OFF %s", extra);
            else std::snprintf(valBuf, sizeof(valBuf), "OFF");
        }
        pushRow(id, lbl, keycode, valBuf, on ? colOn : colOff, on, -1);
    };

    // Auto-Goal + Assist Autogoal + Any Goal + Exclude Goal Color
    {
        char agBuf[32];
        std::snprintf(agBuf, sizeof(agBuf), "(%d%%)", std::clamp(a.autoGoalAccuracy, 30, 100));
        addBool(X88Item::AutoGoal, "Auto-Goal", cfg.keyAutoGoal, a.autoGoalEnabled, agBuf);
    }
    addBool(X88Item::AssistAutoGoal, "Assist Autogoal", 0, a.assistAutoGoalEnabled);
    if (isX88ItemEnabled(X88Item::AnyGoal)) {
        bool sel = (x88SelectedItem == X88Item::AnyGoal);
        if (a.autoGoalAnyGoal || !x88ActiveOnly || sel) {
            if (a.autoGoalExcludeColor >= 0 && (a.autoGoalAnyGoal || sel)) {
                pushRow(
                    X88Item::AnyGoal, "Any Goal (10man)", cfg.keyAnyGoal,
                    a.autoGoalAnyGoal ? "ON (Excl)" : "OFF (Excl)",
                    a.autoGoalAnyGoal ? colOn : colOff,
                    a.autoGoalAnyGoal,
                    a.autoGoalExcludeColor & 0xFFFFFF
                );
            } else {
                addBool(X88Item::AnyGoal, "Any Goal (10man)", cfg.keyAnyGoal, a.autoGoalAnyGoal, "(All)", false);
            }
        }
    }

    addBool(X88Item::AutoSave,       "Auto-Save",      cfg.keyAutoSave,      a.autoSaveEnabled);
    addBool(X88Item::SmartGk,        "Smart GK",       cfg.keySmartGk,       a.smartGkEnabled);
    addBool(X88Item::PenaltyGk,      "Penalty GK",     cfg.keyPenaltyGk,     a.penaltyGkEnabled);
    addBool(X88Item::AntiOpMode,     "Anti-OPMode",    cfg.keyAntiOpMode,    a.antiOpMode);
    addBool(X88Item::AntiFakeShot,   "Anti-FakeShot",  cfg.keyAntiFakeShot,  a.antiFakeShotFilter);
    addBool(X88Item::FirstTouchSoft, "1st-Touch Soft", cfg.keyFirstTouchSoft,a.firstTouchCushionEnabled);
    addBool(X88Item::AssistedTurn,   "Assisted Turn",  0,                    a.assistedTurnEnabled);

    {
        char fsBuf[24];
        std::snprintf(fsBuf, sizeof(fsBuf), "(%d ms)", a.fakeShotIntervalMs);
        addBool(X88Item::FakeShot, "Fake Shot", cfg.keyFakeToggle, a.fakeShotEnabled, fsBuf, false);
    }

    // Extend Fake with exact +Ticks & safe/unsafe color!
    if (isX88ItemEnabled(X88Item::ExtendFake)) {
        bool sel = (x88SelectedItem == X88Item::ExtendFake);
        if (a.fakeShotExtendEnabled || !x88ActiveOnly || sel) {
            int extT = std::clamp(a.fakeShotExtendTicks, 0, 15);
            char eb[40];
            ImU32 ec = colOff;
            bool showVal = x88ShowValues && (a.fakeShotExtendEnabled || x88AlwaysShowValues || sel);
            if (!a.fakeShotExtendEnabled) {
                if (showVal) {
                    if (extT == 0) std::snprintf(eb, sizeof(eb), "OFF (Auto)");
                    else if (extT <= 5) std::snprintf(eb, sizeof(eb), "OFF (+%d %s)", extT, (extT == 1 ? "Tick" : "Ticks"));
                    else std::snprintf(eb, sizeof(eb), "OFF (+%d Ticks!)", extT);
                } else {
                    std::snprintf(eb, sizeof(eb), "OFF");
                }
            } else {
                if (!showVal) {
                    std::snprintf(eb, sizeof(eb), "ON");
                    ec = colOn;
                } else if (extT == 0) {
                    std::snprintf(eb, sizeof(eb), "ON (Auto)");
                    ec = colOn;
                } else if (extT <= 5) {
                    std::snprintf(eb, sizeof(eb), "ON (+%d %s)", extT, (extT == 1 ? "Tick" : "Ticks"));
                    ec = colWarn;
                } else {
                    std::snprintf(eb, sizeof(eb), "ON (+%d Ticks!)", extT);
                    ec = colDanger;
                }
            }
            pushRow(X88Item::ExtendFake, "Extend Fake", cfg.keyExtendFake, eb, ec, a.fakeShotExtendEnabled, -1);
        }
    }

    {
        int ffT = std::clamp(a.fastFakeSpeedTicks, 1, 10);
        char ffBuf[28];
        std::snprintf(ffBuf, sizeof(ffBuf), "(%d %s)", ffT, (ffT == 1 ? "Tick" : "Ticks"));
        addBool(X88Item::FastFake, "Fast-Fake", cfg.keyFastFake, a.holdingFastFakeKey, ffBuf);
    }
    {
        char acBuf[24];
        std::snprintf(acBuf, sizeof(acBuf), "(%d ms)", std::max(0, a.realShotIntervalMs));
        addBool(X88Item::AutoClick, "Auto-Click", cfg.keyRealShot, a.holdingRealShotKey, acBuf);
    }
    {
        int shT = std::clamp(a.autoShakeFrequencyTicks, 1, 12);
        char shBuf[28];
        std::snprintf(shBuf, sizeof(shBuf), "(%d %s)", shT, (shT == 1 ? "Tick" : "Ticks"));
        addBool(X88Item::AutoShaker, "Auto-Shaker", cfg.keyAutoShake, a.holdingShakeKey, shBuf, false);
    }
    {
        char obBuf[28];
        if (a.ballOrbitDistance <= 0) std::snprintf(obBuf, sizeof(obBuf), "(Surface)");
        else std::snprintf(obBuf, sizeof(obBuf), "(+%d Gap)", a.ballOrbitDistance);
        addBool(X88Item::MoonOrbit, "Moon Orbit", cfg.keyBallOrbit, a.holdingOrbitKey, obBuf, false);
    }
    if (isX88ItemEnabled(X88Item::PlayerBlock)) {
        bool sel = (x88SelectedItem == X88Item::PlayerBlock);
        if (a.holdingPlayerBlockKey || !x88ActiveOnly || sel) {
            const char* sideTag = a.playerBlockToggleMode ? "ON" : "HOLD";
            if (a.isPlayerBlocking) {
                if (a.playerBlockSide == 0) sideTag = "LEFT |";
                else if (a.playerBlockSide == 1) sideTag = "| RIGHT";
                else if (a.playerBlockSide == 2) sideTag = "ABOVE -";
                else if (a.playerBlockSide == 3) sideTag = "BELOW -";
            }
            const char* modeHint = a.playerBlockToggleMode ? " (Toggle)" : " (Hold)";
            std::string valStr = a.holdingPlayerBlockKey
                ? std::string(sideTag)
                : (std::string("OFF") + ((sel || x88AlwaysShowValues) ? modeHint : ""));
            pushRow(X88Item::PlayerBlock, "Player Block", cfg.keyPlayerBlock,
                    valStr.c_str(),
                    a.holdingPlayerBlockKey ? colOn : colOff,
                    a.holdingPlayerBlockKey, -1);
        }
    }
    {
        char slwBuf[24];
        std::snprintf(slwBuf, sizeof(slwBuf), "(%d%%)", std::clamp(a.slowSpeedPercent, 10, 90));
        addBool(X88Item::SlowMove, "Slow Move", cfg.keySlowMove, a.holdingSlowKey, slwBuf);
    }
    addBool(X88Item::AxisAlign,   "Axis Align",     cfg.keyAxisAlign,  a.holdingAxisAlignKey);
    addBool(X88Item::RsHelper,    "Real Soccer",    cfg.keySlide,      a.rsHelperEnabled);
    addBool(X88Item::FakeTyping,  "Fake Typing",    cfg.keyFakeTyping, a.fakeTypingActive);
    {
        char tsBuf[24];
        std::snprintf(tsBuf, sizeof(tsBuf), "(%d ms)", a.typingSpamSpeedMs);
        addBool(X88Item::TypeStrobe, "Type Strobe", cfg.keyTypingSpam, a.typingSpamEnabled, tsBuf, false);
    }
    addBool(X88Item::LiveAimLine,  "Live Aim Line",  0, a.showLiveAimTrajectory);
    addBool(X88Item::BallRollLine, "Ball Roll Line", 0, a.showBallRollTrajectory);

    // Auto-Gamble / Auto-Spin Bot live readout (shown when enabled & active)
    if (isX88ItemEnabled(X88Item::GambleBot) && gr.gambleBot.enabled) {
        const auto& gb = gr.gambleBot;
        char gbBuf[72];
        const char* modeTag = (gb.strategy == AutoGambleBot::Strategy::Optimal) ? "OPT "
                            : (gb.strategy == AutoGambleBot::Strategy::ReverseMartingale) ? "REV " : "";
        std::string actCol = gb.getActiveBetColor();
        const char* colTag = (gb.gameType == AutoGambleBot::GameType::Spin)
            ? "SPIN"
            : ((gb.color == "auto")
                ? (actCol == "black" ? "A:BLK" : "A:RED")
                : (actCol == "black" ? "BLK" : "RED"));
        if (gb.state == AutoGambleBot::State::WaitingResult) {
            std::snprintf(gbBuf, sizeof(gbBuf), "%s%s %lld | %+lld | SPIN...",
                          modeTag, colTag, (long long)gb.currentBet, (long long)gb.netProfit);
        } else {
            std::snprintf(gbBuf, sizeof(gbBuf), "%s%s %lld | %+lld | %.1fs",
                          modeTag, colTag, (long long)gb.currentBet, (long long)gb.netProfit, std::max(0.0f, gb.timerSec));
        }
        pushRow(X88Item::GambleBot, gb.gameType == AutoGambleBot::GameType::Spin ? "Spin Bot" : "Gamble Bot", 0, gbBuf, colWarn, true, -1);
    }

    // Standalone Sliders & Live Readouts (all inline-editable with Left/Right arrows!)
    if (isX88ItemEnabled(X88Item::Extrap)) {
        char netBuf[32];
        std::snprintf(netBuf, sizeof(netBuf), "%+d ms", st.extrapolationMs);
        pushRow(X88Item::Extrap, "Extrap", 0, netBuf, colInfo, true, -1);
    }
    if (isX88ItemEnabled(X88Item::PingDelay)) {
        char hdBuf[32];
        std::snprintf(hdBuf, sizeof(hdBuf), "%d ms", st.handicapMs);
        pushRow(X88Item::PingDelay, "Ping Delay", 0, hdBuf, st.handicapMs > 0 ? colWarn : colInfo, true, -1);
    }
    if (isX88ItemEnabled(X88Item::AimDistance)) {
        char adBuf[32];
        std::snprintf(adBuf, sizeof(adBuf), "%d u", std::clamp(a.aimLineDistance, 20, 300));
        pushRow(X88Item::AimDistance, "Aim Distance", 0, adBuf, colInfo, true, -1);
    }
    if (isX88ItemEnabled(X88Item::LineOpacity)) {
        char loBuf[32];
        std::snprintf(loBuf, sizeof(loBuf), "%d%%", static_cast<int>(std::round(a.lineOpacity * 100.0f)));
        pushRow(X88Item::LineOpacity, "Line Opacity", 0, loBuf, colInfo, true, -1);
    }
    if (isX88ItemEnabled(X88Item::Lookahead)) {
        char lkBuf[32];
        std::snprintf(lkBuf, sizeof(lkBuf), "%d ticks", std::clamp(a.trajectoryPreviewTicks, 30, 180));
        pushRow(X88Item::Lookahead, "Roll Lookahead", 0, lkBuf, colInfo, true, -1);
    }
    if (isX88ItemEnabled(X88Item::CameraZoom)) {
        char zmBuf[32];
        std::snprintf(zmBuf, sizeof(zmBuf), "%.2fx", gr.getZoom());
        pushRow(X88Item::CameraZoom, "Camera Zoom", cfg.keyZoomIn, zmBuf, colInfo, true, -1);
    }
    if (isX88ItemEnabled(X88Item::FieldRotation)) {
        static const char* kRotShort[5] = {"0°", "90° Up", "180°", "270° Dn", "Auto Up"};
        pushRow(X88Item::FieldRotation, "Rotation", cfg.keyFieldRotation, kRotShort[st.fieldRotation % 5], colInfo, true, -1);
    }

    if (!x88ShowHeader && rows.empty()) return;

    ImGui::PushFont(fontSmall);
    ImDrawList* dl = ImGui::GetForegroundDrawList();

    const float sc = std::clamp(x88Scale, 0.70f, 1.60f);
    const float fontSize = 13.0f * sc;
    const float lineH = 16.0f * sc;
    const float labelColW = 195.0f * sc;
    const float totalW = 315.0f * sc;
    const float headerH = x88ShowHeader ? (lineH + 3.0f * sc) : 0.0f;
    const float extraFooterH = (x88SelectedItem != X88Item::None) ? (lineH + 4.0f * sc) : 0.0f;
    const float totalH = headerH + static_cast<float>(rows.size()) * lineH + extraFooterH;

    // Position in chosen corner cleanly avoiding existing HUD elements
    float x0 = 16.0f;
    float y0 = 54.0f;
    switch (x88Position % 4) {
        case 0: // Top-Left (below [Tab] Lobby bar)
            x0 = 16.0f;
            y0 = 54.0f;
            break;
        case 1: // Top-Right
            x0 = std::max(16.0f, dispW - totalW - 14.0f);
            y0 = 20.0f;
            break;
        case 2: // Bottom-Left (above chat box)
            x0 = 16.0f;
            y0 = std::max(54.0f, dispH - totalH - 165.0f);
            break;
        case 3: // Bottom-Right
            x0 = std::max(16.0f, dispW - totalW - 14.0f);
            y0 = std::max(54.0f, dispH - totalH - 16.0f);
            break;
    }

    auto measureTxt = [&](const char* txt) -> ImVec2 {
        return fontSmall->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, txt);
    };

    auto drawShadowText = [&](float x, float y, ImU32 col, const char* txt) {
        dl->AddText(fontSmall, fontSize, ImVec2(x + 1.0f, y + 1.0f), colShadow, txt);
        dl->AddText(fontSmall, fontSize, ImVec2(x, y), col, txt);
    };

    float y = y0;
    if (x88ShowHeader) {
        // Classic x88 header line: x88 haxball | Room Name | Active FPS | Ping
        std::string roomLabel = (world && !world->roomName.empty())
            ? world->roomName
            : (isSandbox ? "Sandbox" : "Lobby");
        if (roomLabel.size() > 28) roomLabel = roomLabel.substr(0, 27) + "...";

        char hdrLeft[96];
        std::snprintf(hdrLeft, sizeof(hdrLeft), "x88 haxball  |  %s  |  ", roomLabel.c_str());
        drawShadowText(x0, y0, colHeader, hdrLeft);

        ImVec2 hlSz = measureTxt(hdrLeft);
        char fpsStr[24];
        std::snprintf(fpsStr, sizeof(fpsStr), "%d FPS  ", fps);
        drawShadowText(x0 + hlSz.x, y0, colName, fpsStr);

        ImVec2 fSz = measureTxt(fpsStr);
        char pingStr[24];
        std::snprintf(pingStr, sizeof(pingStr), "%d ms", pingMs);
        ImU32 pingCol = (pingMs < 50) ? colOn : ((pingMs < 100) ? colWarn : colOff);
        drawShadowText(x0 + hlSz.x + fSz.x, y0, pingCol, pingStr);

        y = y0 + lineH + 3.0f * sc;
    }

    for (const auto& r : rows) {
        bool sel = (r.id == x88SelectedItem);
        float lblX = x0;
        if (sel) {
            drawShadowText(x0, y, colSel, ">");
            lblX = x0 + 10.0f * sc;
        }

        drawShadowText(lblX, y, sel ? colSel : colName, r.label);
        if (x88ShowHotkeys && r.key[0] != '\0') {
            ImVec2 lsz = measureTxt(r.label);
            char kTag[24];
            std::snprintf(kTag, sizeof(kTag), "[%s]", r.key);
            drawShadowText(lblX + lsz.x + 4.0f * sc, y, sel ? colHeader : colKey, kTag);
        }
        drawShadowText(x0 + labelColW - 10.0f * sc, y, sel ? colSel : colKey, ":");
        drawShadowText(x0 + labelColW, y, r.valCol, r.value);

        float endX = x0 + labelColW + measureTxt(r.value).x;
        if (r.swatchRgb >= 0) {
            float swSz = 9.0f * sc;
            float sx = endX + 5.0f * sc;
            float sy = y + 3.0f * sc;
            ImU32 scCol = IM_COL32((r.swatchRgb >> 16) & 0xFF, (r.swatchRgb >> 8) & 0xFF, r.swatchRgb & 0xFF, A);
            dl->AddRectFilled(ImVec2(sx, sy), ImVec2(sx + swSz, sy + swSz), scCol, 2.0f);
            dl->AddRect(ImVec2(sx, sy), ImVec2(sx + swSz, sy + swSz), colShadow, 2.0f);
            endX = sx + swSz;
        }
        if (sel) {
            drawShadowText(endX + 6.0f * sc, y, colSel, "< >");
        }
        y += lineH;
    }

    if (x88SelectedItem != X88Item::None) {
        std::string kL = cfg.keyX88Left  ? AppConfig::keyLabel(cfg.keyX88Left)  : "-";
        std::string kR = cfg.keyX88Right ? AppConfig::keyLabel(cfg.keyX88Right) : "-";
        std::string kU = cfg.keyX88Up    ? AppConfig::keyLabel(cfg.keyX88Up)    : "-";
        std::string kD = cfg.keyX88Down  ? AppConfig::keyLabel(cfg.keyX88Down)  : "-";
        char foot[96];
        std::snprintf(foot, sizeof(foot), "[%s/%s] Adjust   [%s/%s] Select   [Esc] Done",
                      kL.c_str(), kR.c_str(), kU.c_str(), kD.c_str());
        drawShadowText(x0, y + 3.0f * sc, colKey, foot);
    }

    ImGui::PopFont();
}

// ============================================================================
// Main Frame Render (x88 Overlay + 5-Tab Clean Menu)
// ============================================================================

OverlayAction CockpitMenu::render(
    GameRenderer& gr,
    HaxballClient& client,
    const World* world,
    int pingMs,
    int fps,
    bool isSandbox,
    int screenW,
    int screenH
) {
    OverlayAction action = OverlayAction::None;
    if (!initialized) return action;
    if (!gr.showSettingsPanel && !showX88Hud && !gr.showCornerPopup && !gr.showChatCopyModal) {
        wasOpenLastFrame = false;
        return action;
    }

    ImGui_ImplSDLRenderer2_NewFrame();
    ImGui_ImplSDL2_NewFrame();
    ImGui::NewFrame();

    ImGuiIO& io = ImGui::GetIO();
    ImVec2 disp = io.DisplaySize;
    if (disp.x < 100.0f || disp.y < 100.0f) {
        disp = ImVec2(static_cast<float>(screenW), static_cast<float>(screenH));
    }

    // 1. Always render classic x88 plain-text overlay when enabled (even with menu closed!)
    drawX88Overlay(gr, world, pingMs, fps, isSandbox, disp.x, disp.y);

    if (!gr.showSettingsPanel) {
        cancelKeybindCapture();
    }

    // 2. Render clean 7-tab settings menu when open (Network | Assist | Camera | Kits | Menu | Admin | Keys)
    if (gr.showSettingsPanel) {
        gTheme = buildTheme(lightMode, accentIdx, menuOpacity);

        int tab = std::clamp(gr.activeMenuTab, 0, 6);
        const float tabWidths[7]  = {580.0f, 650.0f, 580.0f, 580.0f, 600.0f, 640.0f, 650.0f};
        const float tabHeights[7] = {400.0f, 584.0f, 695.0f, 560.0f, 700.0f, 580.0f, 620.0f};
        float panelW = std::min(tabWidths[tab], std::max(360.0f, disp.x - 24.0f));
        float panelH = std::min(tabHeights[tab], std::max(300.0f, disp.y - 24.0f));
        bool needsScroll = (panelH < tabHeights[tab] - 1.0f);

        // Subtle dim scrim behind menu
        ImGui::GetBackgroundDrawList()->AddRectFilled(
            ImVec2(0.0f, 0.0f),
            disp,
            lightMode ? rgba(15, 23, 42, 65) : rgba(0, 0, 0, 115)
        );

        ImGuiCond posCond = !wasOpenLastFrame ? ImGuiCond_Always : ImGuiCond_FirstUseEver;
        ImGui::SetNextWindowPos(ImVec2((disp.x - panelW) * 0.5f, (disp.y - panelH) * 0.5f), posCond);
        ImGui::SetNextWindowSize(ImVec2(panelW, panelH), ImGuiCond_Always);

        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 6.0f);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImGui::ColorConvertU32ToFloat4(gTheme.windowBg));
        ImGui::PushStyleColor(ImGuiCol_Border, ImGui::ColorConvertU32ToFloat4(gTheme.border));
        ImGui::PushFont(fontRegular);

        ImGuiWindowFlags flags =
            ImGuiWindowFlags_NoTitleBar |
            ImGuiWindowFlags_NoResize |
            ImGuiWindowFlags_NoCollapse;
        if (!needsScroll) {
            flags |= ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
        }

        if (ImGui::Begin("##HaxballSimpleMenu", nullptr, flags)) {
            ImVec2 winPos = ImGui::GetWindowPos();
            ImVec2 winSize = ImGui::GetWindowSize();

            float clampedX = std::clamp(winPos.x, 8.0f, std::max(8.0f, disp.x - winSize.x - 8.0f));
            float clampedY = std::clamp(winPos.y, 8.0f, std::max(8.0f, disp.y - winSize.y - 8.0f));
            if (clampedX != winPos.x || clampedY != winPos.y) {
                ImGui::SetWindowPos(ImVec2(clampedX, clampedY));
                winPos = ImVec2(clampedX, clampedY);
            }

            // Clicking outside closes cleanly
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
                !ImGui::IsMouseHoveringRect(winPos, ImVec2(winPos.x + winSize.x, winPos.y + winSize.y), false)) {
                gr.showSettingsPanel = false;
            }

            ImDrawList* dl = ImGui::GetWindowDrawList();
            const float headerH = 40.0f;

            // Classic HaxBall flat top tab bar with clean active bottom underline
            dl->AddRectFilled(winPos, ImVec2(winPos.x + winSize.x, winPos.y + headerH), gTheme.headerBg, 6.0f, ImDrawFlags_RoundCornersTop);
            dl->AddLine(ImVec2(winPos.x, winPos.y + headerH), ImVec2(winPos.x + winSize.x, winPos.y + headerH), gTheme.border, 1.0f);

            const auto& cfg = AppConfig::get();
            std::string tNet = "Network" + (cfg.keyTabNetwork ? (" [" + AppConfig::keyLabel(cfg.keyTabNetwork) + "]") : "");
            std::string tAst = "Assist"  + (cfg.keyTabAssist  ? (" [" + AppConfig::keyLabel(cfg.keyTabAssist)  + "]") : "");
            std::string tCam = "Camera"  + (cfg.keyTabCamera  ? (" [" + AppConfig::keyLabel(cfg.keyTabCamera)  + "]") : "");
            const char* tabNames[7] = {tNet.c_str(), tAst.c_str(), tCam.c_str(), "Kits", "Menu", "Admin", "Keys"};
            const float padX = 12.0f;
            const float closeW = 26.0f;
            float tabsW = winSize.x - padX * 2.0f - closeW - 8.0f;
            float tabW = tabsW / 7.0f;

            ImGui::PushFont(fontBold);
            for (int i = 0; i < 7; ++i) {
                ImVec2 tp0(winPos.x + padX + i * tabW, winPos.y);
                ImVec2 tp1(tp0.x + tabW, winPos.y + headerH);
                ImGui::SetCursorScreenPos(tp0);
                char tid[24];
                std::snprintf(tid, sizeof(tid), "##htab_%d", i);
                bool clk = ImGui::InvisibleButton(tid, ImVec2(tabW, headerH));
                bool hov = ImGui::IsItemHovered();
                if (clk) {
                    if (tab != i) cancelKeybindCapture();
                    gr.activeMenuTab = i;
                    tab = i;
                }
                bool sel = (tab == i);
                if (hov && !sel) {
                    dl->AddRectFilled(ImVec2(tp0.x + 2.0f, tp0.y + 4.0f), ImVec2(tp1.x - 2.0f, tp1.y - 4.0f), gTheme.cardHover, 4.0f);
                }
                if (sel) {
                    dl->AddRectFilled(ImVec2(tp0.x + 6.0f, tp1.y - 2.5f), ImVec2(tp1.x - 6.0f, tp1.y), gTheme.accent, 1.0f);
                }
                ImVec2 tsz = ImGui::CalcTextSize(tabNames[i]);
                ImU32 tc = sel ? gTheme.text : (hov ? gTheme.text : gTheme.textMuted);
                dl->AddText(ImVec2(tp0.x + (tabW - tsz.x) * 0.5f, tp0.y + (headerH - tsz.y) * 0.5f), tc, tabNames[i]);
            }
            ImGui::PopFont();

            // Close button
            ImGui::SetCursorScreenPos(ImVec2(winPos.x + winSize.x - padX - closeW, winPos.y + 7.0f));
            if (uiMiniBtn("##btn_close_menu", "X", closeW, 26.0f, false)) {
                cancelKeybindCapture();
                gr.showSettingsPanel = false;
            }

            // Content body
            const float bodyW = winSize.x - padX * 2.0f;
            ImGui::SetCursorScreenPos(ImVec2(winPos.x + padX, winPos.y + headerH + 10.0f));
            ImGui::BeginGroup();

            switch (tab) {
                case 0: renderNetworkTab(gr, client, action, bodyW); break;
                case 1: renderAssistTab(gr, world, action, bodyW); break;
                case 2: renderCameraTab(gr, action, bodyW); break;
                case 3: renderKitsTab(gr, client, bodyW); break;
                case 4: renderMenuTab(gr, action, bodyW); break;
                case 5: renderAdminTab(gr, client, world, bodyW); break;
                case 6: renderKeysTab(action, bodyW); break;
            }

            ImGui::EndGroup();
        }
        ImGui::End();
        ImGui::PopFont();
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar();
    }

    // 3. Render sleek ImGui Selectable Chat Log (highlight & Cmd+C any individual word/line!)
    if (gr.showChatCopyModal) {
        gTheme = buildTheme(lightMode, accentIdx, menuOpacity);
        float modalW = std::min(620.0f, disp.x - 40.0f);
        float modalH = std::min(400.0f, disp.y - 60.0f);
        ImGui::SetNextWindowPos(ImVec2((disp.x - modalW) * 0.5f, (disp.y - modalH) * 0.5f), ImGuiCond_Appearing);
        ImGui::SetNextWindowSize(ImVec2(modalW, modalH), ImGuiCond_Appearing);

        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 8.0f);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImGui::ColorConvertU32ToFloat4(gTheme.windowBg));
        ImGui::PushStyleColor(ImGuiCol_Border, ImGui::ColorConvertU32ToFloat4(gTheme.accent));
        ImGui::PushFont(fontRegular);

        bool open = true;
        if (ImGui::Begin("Chat Log — Select & Copy (Cmd+C)", &open, ImGuiWindowFlags_NoCollapse)) {
            static std::string chatCopyBuf;
            chatCopyBuf = gr.getFullChatLogText();
            if (chatCopyBuf.empty()) chatCopyBuf = "(Chat is empty)";
            ImGui::TextDisabled("Drag to highlight any text and press Cmd+C / Ctrl+C to copy.");
            ImVec2 avail = ImGui::GetContentRegionAvail();
            ImGui::InputTextMultiline(
                "##chat_copy_box",
                const_cast<char*>(chatCopyBuf.c_str()),
                chatCopyBuf.size() + 1,
                ImVec2(avail.x, std::max(120.0f, avail.y - 36.0f)),
                ImGuiInputTextFlags_ReadOnly
            );
            if (ImGui::Button("Copy All", ImVec2(110.0f, 26.0f))) {
                SDL_SetClipboardText(chatCopyBuf.c_str());
            }
            ImGui::SameLine();
            if (ImGui::Button("Close", ImVec2(90.0f, 26.0f))) {
                open = false;
            }
        }
        ImGui::End();
        if (!open) gr.showChatCopyModal = false;

        ImGui::PopFont();
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar();
    }

    // 4. Render sleek context-aware ImGui Set-Piece Popup when [G] is pressed (Corner / Goal Kick / Throw-In / Free Kick)
    if (gr.showCornerPopup) {
        gTheme = buildTheme(lightMode, accentIdx, menuOpacity);
        uint32_t myId = isSandbox ? 1u : client.getPlayerId();
        const Player* me = world ? world->getPlayer(myId) : nullptr;
        int myTeam = me ? me->team : 1;
        auto spType = world ? TacticalAssistant::detectSetPieceType(*world, myTeam)
                            : TacticalAssistant::SetPieceType::FreeKick;
        std::vector<TacticalAssistant::SetPieceTarget> ranked;
        if (world) {
            ranked = TacticalAssistant::getRankedSetPieceTeammates(*world, myId, myTeam, spType);
        }

        // Build context-aware action rows
        struct SpOption {
            std::string label;
            int mode;          // 0: Curve Shoot/Clear, 1: Direct Shoot, 2: Pass Teammate
            uint32_t targetId;
            bool useCurve;
            bool primary;
        };
        std::vector<SpOption> opts;
        if (spType == TacticalAssistant::SetPieceType::Corner) {
            opts.push_back({"Shoot (Curve)", 0, 0, true, true});
        } else if (spType == TacticalAssistant::SetPieceType::FreeKick) {
            opts.push_back({"Shoot (Curve)", 0, 0, true, true});
            opts.push_back({"Shoot (Direct)", 1, 0, false, false});
        } else if (spType == TacticalAssistant::SetPieceType::GoalKick) {
            opts.push_back({"Clear (Curve)", 0, 0, true, true});
        }
        bool passCurves = (spType == TacticalAssistant::SetPieceType::Corner);
        int maxPassOpts = (spType == TacticalAssistant::SetPieceType::ThrowIn) ? 5 : 4;
        for (size_t i = 0; i < ranked.size() && (int)i < maxPassOpts; ++i) {
            const auto& tm = ranked[i];
            std::string nm = FontRenderer::clipUTF8Codepoints(tm.name, 13);
            std::string lbl = "Pass: " + nm + "  (" + std::to_string(tm.opennessPct) + "% open)";
            opts.push_back({lbl, 2, tm.playerId, passCurves, (opts.empty())});
        }

        float popW = 330.0f;
        float rowH = 32.0f;
        float popH = 44.0f + static_cast<float>(opts.size()) * (rowH + 5.0f) + 28.0f;
        ImGui::SetNextWindowPos(ImVec2((disp.x - popW) * 0.5f, (disp.y - popH) * 0.5f), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(popW, popH), ImGuiCond_Always);

        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 8.0f);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImGui::ColorConvertU32ToFloat4(gTheme.windowBg));
        ImGui::PushStyleColor(ImGuiCol_Border, ImGui::ColorConvertU32ToFloat4(gTheme.accent));
        ImGui::PushFont(fontRegular);

        ImGuiWindowFlags pFlags =
            ImGuiWindowFlags_NoTitleBar |
            ImGuiWindowFlags_NoResize |
            ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoCollapse |
            ImGuiWindowFlags_NoScrollbar;

        if (ImGui::Begin("##SetPiecePopup", nullptr, pFlags)) {
            ImVec2 wp = ImGui::GetWindowPos();
            ImDrawList* dl = ImGui::GetWindowDrawList();
            std::string title = std::string(TacticalAssistant::getSetPieceLabel(spType)) + "  [G]";
            dl->AddText(ImVec2(wp.x + 14.0f, wp.y + 10.0f), gTheme.text, title.c_str());
            dl->AddText(ImVec2(wp.x + popW - 72.0f, wp.y + 11.0f), gTheme.textMuted, "[1-6 / Esc]");
            dl->AddLine(ImVec2(wp.x + 10.0f, wp.y + 32.0f), ImVec2(wp.x + popW - 10.0f, wp.y + 32.0f), gTheme.border, 1.0f);

            auto startSetPiece = [&](const SpOption& o) {
                auto& a = gr.assistant;
                a.activeSetPieceType = spType;
                a.autoCornerMode = o.mode;
                a.autoCornerTargetId = o.targetId;
                a.autoCornerUseCurve = o.useCurve;
                if (world && !world->discs.empty()) {
                    const auto& bPos = world->discs[0].pos;
                    a.autoCornerGoalSignX = (bPos.x >= 0.0) ? 1 : -1;
                    a.autoCornerSideSignY = (bPos.y >= 0.0) ? 1 : -1;
                    a.autoCornerSpinSign  = (bPos.y >= 0.0) ? 1 : -1;
                    a.autoCornerStage = 1;
                    a.autoCornerTicks = 0;
                    a.autoCornerChargeTicks = 0;
                }
                gr.showCornerPopup = false;
                gr.addAnnouncement(std::string("🎯 ") + TacticalAssistant::getSetPieceLabel(spType) + ": " + o.label, 0x34D399, 1);
            };

            float btnW = popW - 28.0f;
            float ry = wp.y + 40.0f;
            for (size_t i = 0; i < opts.size(); ++i) {
                char bid[32];
                std::snprintf(bid, sizeof(bid), "##sp_opt_%zu", i);
                std::string btnTxt = "[" + std::to_string(i + 1) + "]  " + opts[i].label;
                ImGui::SetCursorScreenPos(ImVec2(wp.x + 14.0f, ry));
                if (uiMiniBtn(bid, btnTxt.c_str(), btnW, rowH, opts[i].primary)) {
                    startSetPiece(opts[i]);
                }
                ry += rowH + 5.0f;
            }

            ImGui::SetCursorScreenPos(ImVec2(wp.x + 14.0f, ry + 2.0f));
            if (uiMiniBtn("##sp_cancel", "Cancel [Esc]", btnW, 20.0f, false)) {
                gr.showCornerPopup = false;
            }
        }
        ImGui::End();
        ImGui::PopFont();
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar();
    }

    ImGui::Render();
    ImGui_ImplSDLRenderer2_RenderDrawData(ImGui::GetDrawData(), sdlRenderer);

    SDL_SetRenderDrawBlendMode(sdlRenderer, SDL_BLENDMODE_BLEND);
    SDL_RenderSetClipRect(sdlRenderer, nullptr);

    wasOpenLastFrame = gr.showSettingsPanel;
    return action;
}

// ============================================================================
// TAB 0: NETWORK [F1] — Simple HaxBall-Flat Netcode & Fake Ping
// ============================================================================

void CockpitMenu::renderNetworkTab(GameRenderer& gr, HaxballClient& client, OverlayAction& action, float W) {
    auto& st = gr.settings;
    float t = 0.0f;
    char buf[40];

    // Panel 1: Latency, FPS & Sync
    ImVec2 p1 = ImGui::GetCursorScreenPos();
    uiPanelBg(p1, W, 206.0f);
    float innerW = W - 16.0f;
    float ix = p1.x + 8.0f;
    float iy = p1.y + 8.0f;

    ImGui::SetCursorScreenPos(ImVec2(ix, iy));
    std::snprintf(buf, sizeof(buf), "%d ms", st.extrapolationMs);
    if (uiFlatSlider("##sl_extrap", "Extrapolation", buf, (st.extrapolationMs + 200.0f) / 700.0f, innerW, t, 118.0f, 64.0f)) {
        st.extrapolationMs = std::clamp((static_cast<int>(std::round(-200.0f + t * 700.0f)) / 5) * 5, -200, 500);
        action = OverlayAction::ExtrapolationChanged;
    }

    // Extrap preset strip
    iy += 28.0f;
    const char* pLbl[7] = {"-25", "-5", "0 ms", "+5", "+25", "+60", "+120"};
    const int pVal[7] = {-25, -5, 0, 5, 25, 60, 120};
    const bool pDelta[7] = {true, true, false, true, true, false, false};
    float pbW = (innerW - 6.0f * 4.0f) / 7.0f;
    for (int i = 0; i < 7; ++i) {
        ImGui::SetCursorScreenPos(ImVec2(ix + i * (pbW + 4.0f), iy));
        char id[24];
        std::snprintf(id, sizeof(id), "##exp_%d", i);
        bool act = (!pDelta[i] && st.extrapolationMs == pVal[i]);
        if (uiMiniBtn(id, pLbl[i], pbW, 22.0f, act)) {
            st.extrapolationMs = std::clamp(pDelta[i] ? (st.extrapolationMs + pVal[i]) : pVal[i], -200, 500);
            action = OverlayAction::ExtrapolationChanged;
        }
    }

    iy += 29.0f;
    ImGui::SetCursorScreenPos(ImVec2(ix, iy));
    std::snprintf(buf, sizeof(buf), "%d ms", st.handicapMs);
    if (uiFlatSlider("##sl_hcap", "Ping Delay", buf, st.handicapMs / 250.0f, innerW, t, 118.0f, 64.0f)) {
        st.handicapMs = std::clamp((static_cast<int>(std::round(t * 250.0f)) / 5) * 5, 0, 250);
        action = OverlayAction::ExtrapolationChanged;
    }

    iy += 27.0f;
    ImGui::SetCursorScreenPos(ImVec2(ix, iy));
    float fpsNorm = (st.fpsCap <= 0 || st.fpsCap >= 500) ? 1.0f : ((st.fpsCap - 60.0f) / 440.0f);
    std::string fpsTxt = (st.fpsCap <= 0 || st.fpsCap >= 500) ? "Uncapped" : (std::to_string(st.fpsCap) + " FPS");
    if (uiFlatSlider("##sl_fps", "FPS Limit", fpsTxt.c_str(), fpsNorm, innerW, t, 118.0f, 64.0f)) {
        int raw = static_cast<int>(std::round(60.0f + t * 440.0f));
        st.fpsCap = (raw >= 495) ? 0 : (raw / 10) * 10;
        action = OverlayAction::AssistanceChanged;
    }

    iy += 31.0f;
    ImGui::GetWindowDrawList()->AddLine(ImVec2(ix, iy - 4.0f), ImVec2(ix + innerW, iy - 4.0f), gTheme.border, 1.0f);
    float col3 = (innerW - 8.0f) / 3.0f;
    ImGui::SetCursorScreenPos(ImVec2(ix, iy));
    if (uiFlatToggle("##tg_vs", "VSync", "", st.vsync, col3)) action = OverlayAction::ToggleVSync;
    ImGui::SetCursorScreenPos(ImVec2(ix + col3 + 4.0f, iy));
    if (uiFlatToggle("##tg_ng", "NetGraph", "F8", st.showNetGraph, col3)) action = OverlayAction::AssistanceChanged;
    ImGui::SetCursorScreenPos(ImVec2(ix + (col3 + 4.0f) * 2.0f, iy));
    if (uiFlatToggle("##tg_gh", "Desync Ghost", "", st.showDesyncGhost, col3)) action = OverlayAction::AssistanceChanged;

    iy += 30.0f;
    ImGui::SetCursorScreenPos(ImVec2(ix, iy));
    if (uiFlatToggle("##tg_spex", "Split Extrap", "", st.splitExtrapEnabled, col3)) {
        client.setSplitExtrap(st.splitExtrapEnabled);
        action = OverlayAction::AssistanceChanged;
    }
    ImGui::SetCursorScreenPos(ImVec2(ix + col3 + 4.0f, iy));
    if (uiFlatToggle("##tg_vsmo", "Smooth Snap", "", st.visualErrorSmoothEnabled, col3)) {
        client.setVisualErrorSmooth(st.visualErrorSmoothEnabled);
        action = OverlayAction::AssistanceChanged;
    }
    ImGui::SetCursorScreenPos(ImVec2(ix + (col3 + 4.0f) * 2.0f, iy));
    if (uiFlatToggle("##tg_tclk", "Clock Sync", "", st.tightClockSyncEnabled, col3)) {
        client.setTightClockSync(st.tightClockSyncEnabled);
        action = OverlayAction::AssistanceChanged;
    }

    // Panel 2: Fake Ping (/fakeping)
    ImVec2 p2(p1.x, p1.y + 216.0f);
    uiPanelBg(p2, W, 128.0f);
    float iy2 = p2.y + 8.0f;

    ImGui::SetCursorScreenPos(ImVec2(ix, iy2));
    uiGroupLabel("Fake Ping (/fakeping)", innerW);
    iy2 += 20.0f;

    ImGui::SetCursorScreenPos(ImVec2(ix, iy2));
    const char* fpOpts[6] = {"Off", "Static", "Flash", "Random", "Wave", "Count"};
    auto applyFakePing = [&]() {
        switch (fakePingModeIdx) {
            case 0: client.setFakePingMs(std::nullopt); break;
            case 1: client.setFakePingMs(static_cast<uint32_t>(fakePingStaticMs)); break;
            case 2: client.setFakePingFlash({9999, 666, 420, 69}); break;
            case 3: client.setFakePingRange(HaxballClient::FakePingMode::Random, 10, 999); break;
            case 4: client.setFakePingRange(HaxballClient::FakePingMode::Wave, 10, 500); break;
            case 5: client.setFakePingRange(HaxballClient::FakePingMode::Count, 10, 999); break;
        }
        client.setFakePingIntervalMs(fakePingIntervalMs);
    };
    if (uiSegmented("##seg_fp", nullptr, fpOpts, 6, fakePingModeIdx, innerW)) {
        applyFakePing();
    }

    iy2 += 32.0f;
    ImGui::SetCursorScreenPos(ImVec2(ix, iy2));
    std::snprintf(buf, sizeof(buf), "%d ms", fakePingStaticMs);
    if (uiFlatSlider("##sl_fpms", "Static Ping", buf, fakePingStaticMs / 999.0f, innerW, t, 118.0f, 64.0f)) {
        fakePingStaticMs = std::clamp(static_cast<int>(std::round(t * 999.0f)), 0, 999);
        if (fakePingModeIdx != 1) fakePingModeIdx = 1;
        applyFakePing();
    }

    iy2 += 27.0f;
    ImGui::SetCursorScreenPos(ImVec2(ix, iy2));
    std::snprintf(buf, sizeof(buf), "%d ms", fakePingIntervalMs);
    if (uiFlatSlider("##sl_fpint", "Cycle Speed", buf, (fakePingIntervalMs - 150.0f) / 1850.0f, innerW, t, 118.0f, 64.0f)) {
        fakePingIntervalMs = std::clamp((static_cast<int>(std::round(150.0f + t * 1850.0f)) / 50) * 50, 150, 2000);
        client.setFakePingIntervalMs(fakePingIntervalMs);
    }
}

// ============================================================================
// TAB 1: ASSIST [F2] — ALL Toggles Together + Goal Color + ALL Sliders!
// ============================================================================

void CockpitMenu::renderAssistTab(GameRenderer& gr, const World* world, OverlayAction& action, float W) {
    auto& a = gr.assistant;
    float t = 0.0f;
    char buf[40];

    // ------------------------------------------------------------------------
    // Panel 1: ALL 21 Toggles in ONE Clean 3-Column HaxBall-Flat Checklist
    // ------------------------------------------------------------------------
    ImVec2 p1 = ImGui::GetCursorScreenPos();
    const float p1H = 250.0f;
    uiPanelBg(p1, W, p1H);

    const float pad = 8.0f;
    const float innerW = W - pad * 2.0f;
    const float colGap = 10.0f;
    const float colW = (innerW - colGap * 2.0f) / 3.0f;
    const float rowStep = 24.5f;

    ImDrawList* dl = ImGui::GetWindowDrawList();
    // Subtle vertical column dividers
    dl->AddLine(ImVec2(p1.x + pad + colW + colGap * 0.5f, p1.y + 8.0f),
                ImVec2(p1.x + pad + colW + colGap * 0.5f, p1.y + p1H - 8.0f), gTheme.border, 1.0f);
    dl->AddLine(ImVec2(p1.x + pad + colW * 2.0f + colGap * 1.5f, p1.y + 8.0f),
                ImVec2(p1.x + pad + colW * 2.0f + colGap * 1.5f, p1.y + p1H - 8.0f), gTheme.border, 1.0f);

    const float c0x = p1.x + pad;
    const float c1x = c0x + colW + colGap;
    const float c2x = c1x + colW + colGap;
    const float hdrY = p1.y + 6.0f;
    const float r0y = p1.y + 24.0f;

    dl->AddText(ImVec2(c0x + 7.0f, hdrY), gTheme.textDim, "Goal & GK");
    dl->AddText(ImVec2(c1x + 7.0f, hdrY), gTheme.textDim, "Feints & Filters");
    dl->AddText(ImVec2(c2x + 7.0f, hdrY), gTheme.textDim, "Lines & Tech");

    const auto& cfg = AppConfig::get();
    auto kl = [](int k) -> std::string { return AppConfig::keyLabel(k); };
    auto klTag = [](const char* base, int k) -> std::string {
        std::string s = AppConfig::keyLabel(k);
        return s.empty() ? std::string(base) : (std::string(base) + " [" + s + "]");
    };

    // Column 0: Goal & GK (9 toggles)
    ImGui::SetCursorScreenPos(ImVec2(c0x, r0y + rowStep * 0));
    if (uiFlatToggle("##tg_ag",  "Auto-Goal",       kl(cfg.keyAutoGoal).c_str(),       a.autoGoalEnabled,       colW)) action = OverlayAction::AssistanceChanged;
    ImGui::SetCursorScreenPos(ImVec2(c0x, r0y + rowStep * 1));
    if (uiFlatToggle("##tg_mt",  "Manual Trigger",  "",                                a.manualTriggerEnabled,  colW)) {
        if (!a.manualTriggerEnabled) { a.manualTriggerHasPoint = false; a.manualTriggerAligned = false; }
        action = OverlayAction::AssistanceChanged;
    }
    ImGui::SetCursorScreenPos(ImVec2(c0x, r0y + rowStep * 2));
    if (uiFlatToggle("##tg_aag", "Assist Autogoal", "",                                a.assistAutoGoalEnabled, colW)) action = OverlayAction::AssistanceChanged;
    ImGui::SetCursorScreenPos(ImVec2(c0x, r0y + rowStep * 3));
    if (uiFlatToggle("##tg_any", "Any Goal (10man)",kl(cfg.keyAnyGoal).c_str(),        a.autoGoalAnyGoal,       colW)) action = OverlayAction::AssistanceChanged;
    ImGui::SetCursorScreenPos(ImVec2(c0x, r0y + rowStep * 4));
    if (uiFlatToggle("##tg_as",  "Auto-Save",       kl(cfg.keyAutoSave).c_str(),       a.autoSaveEnabled,       colW)) action = OverlayAction::AssistanceChanged;
    ImGui::SetCursorScreenPos(ImVec2(c0x, r0y + rowStep * 5));
    bool prevSmart = a.smartGkEnabled;
    if (uiFlatToggle("##tg_sgk", "Smart GK",        kl(cfg.keySmartGk).c_str(),        a.smartGkEnabled,        colW)) {
        if (a.smartGkEnabled && !prevSmart) {
            a.penaltyGkEnabled = false;
        }
        action = OverlayAction::AssistanceChanged;
    }
    ImGui::SetCursorScreenPos(ImVec2(c0x, r0y + rowStep * 6));
    bool prevPen = a.penaltyGkEnabled;
    if (uiFlatToggle("##tg_pgk", "Penalty GK",      kl(cfg.keyPenaltyGk).c_str(),      a.penaltyGkEnabled,      colW)) {
        if (a.penaltyGkEnabled && !prevPen) {
            a.smartGkEnabled = false;
        }
        action = OverlayAction::AssistanceChanged;
    }
    ImGui::SetCursorScreenPos(ImVec2(c0x, r0y + rowStep * 7));
    if (uiFlatToggle("##tg_gkc", "GK Danger Cone",  "",                                a.showGkDangerCone,      colW)) action = OverlayAction::AssistanceChanged;
    ImGui::SetCursorScreenPos(ImVec2(c0x, r0y + rowStep * 8));
    if (uiFlatToggle("##tg_ogc", "Other Cones",     "",                                a.showOtherGoalsCone,    colW)) action = OverlayAction::AssistanceChanged;

    // Column 1: Feints & Filters
    ImGui::SetCursorScreenPos(ImVec2(c1x, r0y + rowStep * 0));
    if (uiFlatToggle("##tg_fk",  "Fake Shot",       kl(cfg.keyFakeToggle).c_str(),     a.fakeShotEnabled,          colW)) action = OverlayAction::AssistanceChanged;
    ImGui::SetCursorScreenPos(ImVec2(c1x, r0y + rowStep * 1));
    if (uiFlatToggle("##tg_fke", "Extend Fake",     kl(cfg.keyExtendFake).c_str(),     a.fakeShotExtendEnabled,    colW)) action = OverlayAction::AssistanceChanged;
    ImGui::SetCursorScreenPos(ImVec2(c1x, r0y + rowStep * 2));
    if (uiFlatToggle("##tg_aop", "Anti-OPMode",     kl(cfg.keyAntiOpMode).c_str(),     a.antiOpMode,               colW)) action = OverlayAction::AssistanceChanged;
    ImGui::SetCursorScreenPos(ImVec2(c1x, r0y + rowStep * 3));
    if (uiFlatToggle("##tg_af",  "Anti-FakeShot",   kl(cfg.keyAntiFakeShot).c_str(),   a.antiFakeShotFilter,       colW)) action = OverlayAction::AssistanceChanged;
    ImGui::SetCursorScreenPos(ImVec2(c1x, r0y + rowStep * 4));
    if (uiFlatToggle("##tg_ftc", "1st-Touch Soft",  kl(cfg.keyFirstTouchSoft).c_str(), a.firstTouchCushionEnabled, colW)) action = OverlayAction::AssistanceChanged;
    ImGui::SetCursorScreenPos(ImVec2(c1x, r0y + rowStep * 5));
    if (uiFlatToggle("##tg_atn", "Assisted Turn",   "",                                a.assistedTurnEnabled,      colW)) {
        if (!a.assistedTurnEnabled) a.assistedTurnDir = 0;
        action = OverlayAction::AssistanceChanged;
    }

    // Player Block Mode selector (Hold vs Toggle) in Column 1's open space
    dl->AddText(ImVec2(c1x + 7.0f, r0y + rowStep * 6 + 6.0f), gTheme.textDim,
                klTag("Player Block", cfg.keyPlayerBlock).c_str());
    ImGui::SetCursorScreenPos(ImVec2(c1x, r0y + rowStep * 7));
    const char* pblkModeOpts[2] = {"Hold", "Toggle"};
    int pblkModeIdx = a.playerBlockToggleMode ? 1 : 0;
    if (uiSegmented("##seg_pblk_mode", nullptr, pblkModeOpts, 2, pblkModeIdx, colW)) {
        a.playerBlockToggleMode = (pblkModeIdx == 1);
        if (!a.playerBlockToggleMode) a.holdingPlayerBlockKey = false;
        action = OverlayAction::AssistanceChanged;
    }

    // Column 2: Lines & Tech
    ImGui::SetCursorScreenPos(ImVec2(c2x, r0y + rowStep * 0));
    if (uiFlatToggle("##tg_aim", "Live Aim Line",   "",                                a.showLiveAimTrajectory,  colW)) action = OverlayAction::AssistanceChanged;
    ImGui::SetCursorScreenPos(ImVec2(c2x, r0y + rowStep * 1));
    if (uiFlatToggle("##tg_aai", "Accurate Aim",    "",                                a.accurateAimLine,        colW)) action = OverlayAction::AssistanceChanged;
    ImGui::SetCursorScreenPos(ImVec2(c2x, r0y + rowStep * 2));
    if (uiFlatToggle("##tg_rol", "Ball Roll Line",  "",                                a.showBallRollTrajectory, colW)) action = OverlayAction::AssistanceChanged;
    ImGui::SetCursorScreenPos(ImVec2(c2x, r0y + rowStep * 3));
    if (uiFlatToggle("##tg_rs",  "Real Soccer",     "",                                a.rsHelperEnabled,        colW)) action = OverlayAction::AssistanceChanged;
    ImGui::SetCursorScreenPos(ImVec2(c2x, r0y + rowStep * 4));
    bool prevDblSlide = a.rsSlideChainEnabled;
    if (uiFlatToggle("##tg_rsc", "Double Slide",    kl(cfg.keySlide).c_str(),          a.rsSlideChainEnabled,    colW)) {
        if (a.rsSlideChainEnabled && !prevDblSlide) a.rsSlideShotEnabled = false;
        action = OverlayAction::AssistanceChanged;
    }
    ImGui::SetCursorScreenPos(ImVec2(c2x, r0y + rowStep * 5));
    bool prevSlideShot = a.rsSlideShotEnabled;
    if (uiFlatToggle("##tg_rss", "Slide Shot",      "",                                a.rsSlideShotEnabled,     colW)) {
        if (a.rsSlideShotEnabled && !prevSlideShot) a.rsSlideChainEnabled = false;
        action = OverlayAction::AssistanceChanged;
    }
    ImGui::SetCursorScreenPos(ImVec2(c2x, r0y + rowStep * 6));
    if (uiFlatToggle("##tg_asg", "Assist SlideGoal","",                                a.assistAutoGoalSlideEnabled, colW)) {
        action = OverlayAction::AssistanceChanged;
    }
    ImGui::SetCursorScreenPos(ImVec2(c2x, r0y + rowStep * 7));
    if (uiFlatToggle("##tg_ftt", "Fake Typing",     kl(cfg.keyFakeTyping).c_str(),     a.fakeTypingActive,       colW)) action = OverlayAction::AssistanceChanged;
    ImGui::SetCursorScreenPos(ImVec2(c2x, r0y + rowStep * 8));
    if (uiFlatToggle("##tg_ts",  "Type Strobe",     kl(cfg.keyTypingSpam).c_str(),     a.typingSpamEnabled,      colW)) action = OverlayAction::AssistanceChanged;

    // ------------------------------------------------------------------------
    // Middle Strip: My Goal (Exclude) Color Swatches
    // ------------------------------------------------------------------------
    ImVec2 pEx(p1.x, p1.y + p1H + 8.0f);
    const float exH = 32.0f;
    uiPanelBg(pEx, W, exH);
    {
        const char* lbl = "My Goal (Exclude):";
        ImVec2 lsz = ImGui::CalcTextSize(lbl);
        dl->AddText(ImVec2(pEx.x + 12.0f, pEx.y + (exH - lsz.y) * 0.5f), gTheme.textMuted, lbl);

        float cx = pEx.x + 132.0f;
        float cy = pEx.y + 6.0f;
        float ch = 20.0f;

        ImGui::SetCursorScreenPos(ImVec2(cx, cy));
        if (uiMiniBtn("##ex_none", "All", 36.0f, ch, a.autoGoalExcludeColor < 0)) {
            a.autoGoalExcludeColor = -1;
            action = OverlayAction::AssistanceChanged;
        }
        cx += 42.0f;

        std::vector<uint32_t> goalColors;
        if (world && world->stadium) {
            goalColors = TacticalAssistant::getAvailableGoalColors(*world->stadium);
        }

        if (goalColors.empty()) {
            dl->AddText(ImVec2(cx, pEx.y + (exH - lsz.y) * 0.5f), gTheme.textDim, "Join match to detect goals");
        } else {
            for (size_t i = 0; i < goalColors.size(); ++i) {
                uint32_t c = goalColors[i] & 0xFFFFFFu;
                bool sel = (a.autoGoalExcludeColor == static_cast<int32_t>(c));
                float swW = 28.0f;
                if (cx + swW > pEx.x + W - 70.0f) break;

                ImGui::SetCursorScreenPos(ImVec2(cx, cy));
                char sid[32];
                std::snprintf(sid, sizeof(sid), "##gsw_%u", static_cast<unsigned>(i));
                bool clk = ImGui::InvisibleButton(sid, ImVec2(swW, ch));
                bool hov = ImGui::IsItemHovered();
                if (clk) {
                    if (sel) {
                        a.autoGoalExcludeColor = -1;
                    } else {
                        a.autoGoalExcludeColor = static_cast<int32_t>(c);
                        a.autoGoalAnyGoal = true;
                    }
                    action = OverlayAction::AssistanceChanged;
                }

                ImU32 fill = IM_COL32((c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF, 255);
                ImVec2 s0(cx, cy), s1(cx + swW, cy + ch);
                dl->AddRectFilled(s0, s1, fill, 3.0f);
                dl->AddRect(s0, s1, sel ? gTheme.text : (hov ? gTheme.borderStrong : rgba(0, 0, 0, 120)), 3.0f, 0, sel ? 2.0f : 1.0f);
                if (sel) {
                    dl->AddLine(ImVec2(s0.x + 6.0f, s0.y + 4.0f), ImVec2(s1.x - 6.0f, s1.y - 4.0f), rgba(239, 68, 68, 255), 2.2f);
                    dl->AddLine(ImVec2(s1.x - 6.0f, s0.y + 4.0f), ImVec2(s0.x + 6.0f, s1.y - 4.0f), rgba(239, 68, 68, 255), 2.2f);
                }
                cx += swW + 6.0f;
            }
        }

        char hexBuf[16];
        ImU32 hexCol = gTheme.textDim;
        if (a.autoGoalExcludeColor >= 0) {
            uint32_t c = static_cast<uint32_t>(a.autoGoalExcludeColor) & 0xFFFFFFu;
            std::snprintf(hexBuf, sizeof(hexBuf), "#%06X", c);
            hexCol = IM_COL32((c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF, 255);
        } else {
            std::snprintf(hexBuf, sizeof(hexBuf), "None");
        }
        ImVec2 hsz = ImGui::CalcTextSize(hexBuf);
        dl->AddText(ImVec2(pEx.x + W - hsz.x - 10.0f, pEx.y + (exH - hsz.y) * 0.5f), hexCol, hexBuf);
    }

    // Compact Kit Collector Bar (cycles !kits <NAME> and saves TeamColors to kits_db.json)
    ImVec2 pKit(p1.x, pEx.y + exH + 6.0f);
    const float kitH = 30.0f;
    uiPanelBg(pKit, W, kitH);
    {
        char btnLbl[64];
        if (kitCollector.isRunning()) {
            std::snprintf(btnLbl, sizeof(btnLbl), "■ Stop Kits (%d/%d)", kitCollector.savedCount(), kitCollector.totalCount());
        } else {
            std::snprintf(btnLbl, sizeof(btnLbl), "▶ Collect Kits (%d/%d)", kitCollector.savedCount(), kitCollector.totalCount());
        }
        ImGui::SetCursorScreenPos(ImVec2(pKit.x + 6.0f, pKit.y + 4.0f));
        if (ImGui::Button(btnLbl, ImVec2(175.0f, 22.0f))) {
            if (kitCollector.isRunning()) kitCollector.stop();
            else kitCollector.start();
        }
        ImGui::SetCursorScreenPos(ImVec2(pKit.x + 190.0f, pKit.y + 7.0f));
        ImGui::TextDisabled("%s", kitCollector.statusText().c_str());
    }

    // ------------------------------------------------------------------------
    // Panel 2: ALL 12 Sliders in ONE Clean 2-Column Borderless Table
    // ------------------------------------------------------------------------
    ImVec2 p2(p1.x, pKit.y + kitH + 6.0f);
    const float p2H = 160.0f;
    uiPanelBg(p2, W, p2H);

    const float sGap = 12.0f;
    const float sColW = (innerW - sGap) * 0.5f;
    const float sx0 = p2.x + pad;
    const float sx1 = sx0 + sColW + sGap;
    const float sy0 = p2.y + 7.0f;
    const float sStep = 24.5f;

    dl->AddLine(ImVec2(sx0 + sColW + sGap * 0.5f, p2.y + 8.0f),
                ImVec2(sx0 + sColW + sGap * 0.5f, p2.y + p2H - 8.0f), gTheme.border, 1.0f);

    // Left 6 Sliders
    ImGui::SetCursorScreenPos(ImVec2(sx0, sy0 + sStep * 0));
    int agAcc = std::clamp(a.autoGoalAccuracy, 30, 100);
    std::snprintf(buf, sizeof(buf), "%d%%", agAcc);
    if (uiFlatSlider("##sl_agacc", "Auto-Goal Acc", buf, (agAcc - 30.0f) / 70.0f, sColW, t)) {
        a.autoGoalAccuracy = 30 + static_cast<int>(std::round(t * 70.0f));
        action = OverlayAction::AssistanceChanged;
    }

    ImGui::SetCursorScreenPos(ImVec2(sx0, sy0 + sStep * 1));
    std::snprintf(buf, sizeof(buf), "%d ms", a.fakeShotIntervalMs);
    if (uiFlatSlider("##sl_fkcd", "Fake Cooldown", buf, (a.fakeShotIntervalMs - 50.0f) / 950.0f, sColW, t)) {
        a.fakeShotIntervalMs = std::clamp((static_cast<int>(std::round(50.0f + t * 950.0f)) / 10) * 10, 50, 1000);
        action = OverlayAction::AssistanceChanged;
    }

    ImGui::SetCursorScreenPos(ImVec2(sx0, sy0 + sStep * 2));
    int extT = std::clamp(a.fakeShotExtendTicks, 0, 15);
    ImU32 extCol = (extT == 0) ? kAccentPalette[0] : ((extT <= 5) ? kAccentPalette[3] : kAccentPalette[4]);
    if (extT == 0) std::snprintf(buf, sizeof(buf), "Auto Safe");
    else if (extT <= 5) std::snprintf(buf, sizeof(buf), "+%dt Safe", extT);
    else std::snprintf(buf, sizeof(buf), "+%dt Unsafe!", extT);
    if (uiFlatSlider("##sl_fke", "Extend Hold", buf, extT / 15.0f, sColW, t, 104.0f, 74.0f, extCol)) {
        a.fakeShotExtendTicks = std::clamp(static_cast<int>(std::round(t * 15.0f)), 0, 15);
        action = OverlayAction::AssistanceChanged;
    }

    ImGui::SetCursorScreenPos(ImVec2(sx0, sy0 + sStep * 3));
    if (a.fastFakeSpeedTicks <= 1) std::snprintf(buf, sizeof(buf), "1t Hyper");
    else std::snprintf(buf, sizeof(buf), "%d ticks", a.fastFakeSpeedTicks);
    if (uiFlatSlider("##sl_ff", klTag("Fast-Fake", cfg.keyFastFake).c_str(), buf, (a.fastFakeSpeedTicks - 1.0f) / 9.0f, sColW, t)) {
        a.fastFakeSpeedTicks = std::clamp(1 + static_cast<int>(std::round(t * 9.0f)), 1, 10);
        action = OverlayAction::AssistanceChanged;
    }

    ImGui::SetCursorScreenPos(ImVec2(sx0, sy0 + sStep * 4));
    if (a.realShotIntervalMs <= 0) std::snprintf(buf, sizeof(buf), "0ms Max");
    else std::snprintf(buf, sizeof(buf), "%d ms", a.realShotIntervalMs);
    if (uiFlatSlider("##sl_ac", klTag("Auto-Click", cfg.keyRealShot).c_str(), buf, a.realShotIntervalMs / 1000.0f, sColW, t)) {
        int raw = static_cast<int>(std::round(t * 1000.0f));
        a.realShotIntervalMs = (raw <= 5) ? 0 : (raw / 5) * 5;
        action = OverlayAction::AssistanceChanged;
    }

    ImGui::SetCursorScreenPos(ImVec2(sx0, sy0 + sStep * 5));
    std::snprintf(buf, sizeof(buf), "%d%%", a.slowSpeedPercent);
    if (uiFlatSlider("##sl_slw", klTag("Slow Speed", cfg.keySlowMove).c_str(), buf, (a.slowSpeedPercent - 10.0f) / 80.0f, sColW, t)) {
        a.slowSpeedPercent = std::clamp(10 + static_cast<int>(std::round(t * 80.0f)), 10, 90);
        action = OverlayAction::AssistanceChanged;
    }

    // Right 6 Sliders
    ImGui::SetCursorScreenPos(ImVec2(sx1, sy0 + sStep * 0));
    int aimD = std::clamp(a.aimLineDistance, 20, 300);
    std::snprintf(buf, sizeof(buf), "%d u", aimD);
    if (uiFlatSlider("##sl_aimd", "Aim Distance", buf, (aimD - 20.0f) / 280.0f, sColW, t)) {
        a.aimLineDistance = std::clamp((static_cast<int>(std::round(20.0f + t * 280.0f)) / 5) * 5, 20, 300);
        action = OverlayAction::AssistanceChanged;
    }

    ImGui::SetCursorScreenPos(ImVec2(sx1, sy0 + sStep * 1));
    std::snprintf(buf, sizeof(buf), "%d%%", static_cast<int>(std::round(a.lineOpacity * 100.0f)));
    if (uiFlatSlider("##sl_lop", "Line Opacity", buf, (a.lineOpacity - 0.10f) / 0.90f, sColW, t)) {
        a.lineOpacity = std::clamp(0.10f + t * 0.90f, 0.10f, 1.0f);
        action = OverlayAction::AssistanceChanged;
    }

    ImGui::SetCursorScreenPos(ImVec2(sx1, sy0 + sStep * 2));
    std::snprintf(buf, sizeof(buf), "%d ticks", a.trajectoryPreviewTicks);
    if (uiFlatSlider("##sl_lk", "Lookahead", buf, (a.trajectoryPreviewTicks - 30.0f) / 150.0f, sColW, t)) {
        a.trajectoryPreviewTicks = std::clamp(static_cast<int>(std::round(30.0f + t * 150.0f)), 30, 180);
        action = OverlayAction::AssistanceChanged;
    }

    ImGui::SetCursorScreenPos(ImVec2(sx1, sy0 + sStep * 3));
    std::snprintf(buf, sizeof(buf), "%d ticks", a.autoShakeFrequencyTicks);
    if (uiFlatSlider("##sl_shk", "Shake Cadence", buf, (a.autoShakeFrequencyTicks - 1.0f) / 11.0f, sColW, t)) {
        a.autoShakeFrequencyTicks = std::clamp(1 + static_cast<int>(std::round(t * 11.0f)), 1, 12);
        action = OverlayAction::AssistanceChanged;
    }

    ImGui::SetCursorScreenPos(ImVec2(sx1, sy0 + sStep * 4));
    if (a.ballOrbitDistance <= 0) std::snprintf(buf, sizeof(buf), "Surface");
    else std::snprintf(buf, sizeof(buf), "+%d gap", a.ballOrbitDistance);
    if (uiFlatSlider("##sl_orb", klTag("Orbit Gap", cfg.keyBallOrbit).c_str(), buf, a.ballOrbitDistance / 15.0f, sColW, t)) {
        a.ballOrbitDistance = std::clamp(static_cast<int>(std::round(t * 15.0f)), 0, 15);
        action = OverlayAction::AssistanceChanged;
    }

    ImGui::SetCursorScreenPos(ImVec2(sx1, sy0 + sStep * 5));
    std::snprintf(buf, sizeof(buf), "%d ms", a.typingSpamSpeedMs);
    if (uiFlatSlider("##sl_ts", klTag("Strobe", cfg.keyTypingSpam).c_str(), buf, (a.typingSpamSpeedMs - 5.0f) / 495.0f, sColW, t)) {
        a.typingSpamSpeedMs = std::clamp(5 + static_cast<int>(std::round(t * 495.0f)), 5, 500);
        action = OverlayAction::AssistanceChanged;
    }
}

// ============================================================================
// TAB 2: CAMERA [F3] — Simple Camera, Pitch, Players & Avatars
// ============================================================================

void CockpitMenu::renderCameraTab(GameRenderer& gr, OverlayAction& action, float W) {
    auto& st = gr.settings;
    float t = 0.0f;
    char buf[40];

    // Panel 1: Camera
    ImVec2 p1 = ImGui::GetCursorScreenPos();
    uiPanelBg(p1, W, 98.0f);
    float innerW = W - 16.0f;
    float ix = p1.x + 8.0f;
    float iy = p1.y + 8.0f;

    const auto& cfg = AppConfig::get();
    auto klTag = [](const char* base, int k) -> std::string {
        std::string s = AppConfig::keyLabel(k);
        return s.empty() ? std::string(base) : (std::string(base) + " [" + s + "]");
    };

    ImGui::SetCursorScreenPos(ImVec2(ix, iy));
    const char* camOpts[4] = {"Adaptive", "Player", "Ball", "Full Pitch"};
    int cam = st.cameraMode % 4;
    if (uiSegmented("##seg_cam", klTag("Camera", cfg.keySprint).c_str(), camOpts, 4, cam, innerW)) {
        st.cameraMode = cam;
        action = OverlayAction::AssistanceChanged;
    }

    iy += 30.0f;
    ImGui::SetCursorScreenPos(ImVec2(ix, iy));
    const char* rotOpts[5] = {"0°", "90° Up", "180°", "270° Dn", "Auto Up"};
    int rot = st.fieldRotation % 5;
    if (uiSegmented("##seg_rot", klTag("Rotation", cfg.keyFieldRotation).c_str(), rotOpts, 5, rot, innerW)) {
        st.fieldRotation = rot;
        action = OverlayAction::AssistanceChanged;
    }

    iy += 31.0f;
    ImGui::SetCursorScreenPos(ImVec2(ix, iy));
    std::snprintf(buf, sizeof(buf), "%.2fx", gr.getZoom());
    if (uiFlatSlider("##sl_zoom", "Zoom", buf, (gr.getZoom() - 0.45f) / 2.15f, innerW, t, 114.0f, 56.0f)) {
        gr.setZoom(0.45f + t * 2.15f);
        action = OverlayAction::AssistanceChanged;
    }

    // Panel 2: Pitch Customizer, Presets, Players & Quick Avatar
    ImVec2 p2(p1.x, p1.y + 106.0f);
    uiPanelBg(p2, W, 354.0f);
    float iy2 = p2.y + 8.0f;

    // One-click Map Presets
    ImGui::SetCursorScreenPos(ImVec2(ix, iy2));
    const char* presetNames[6] = {"Web", "ProGrid", "Minimal", "Neon", "Ice", "Gold"};
    int activePreset = -1;
    if (!st.pitchCustomColors) {
        if (st.pitchTheme == 1 && st.pitchPattern == 1 && std::abs(st.pitchGridSize - 75.0f) < 1.0f && !st.pitchShowThirds && !st.pitchShowCrosshair) activePreset = 0;
        else if (st.pitchTheme == 1 && st.pitchPattern == 2 && std::abs(st.pitchGridSize - 64.0f) < 1.0f && st.pitchShowThirds && !st.pitchShowCrosshair) activePreset = 1;
        else if (st.pitchTheme == 4 && st.pitchPattern == 4 && std::abs(st.pitchGridSize - 80.0f) < 1.0f && !st.pitchShowThirds && st.pitchShowCrosshair) activePreset = 2;
        else if (st.pitchTheme == 3 && st.pitchPattern == 3 && std::abs(st.pitchGridSize - 64.0f) < 1.0f && st.pitchShowThirds && st.pitchShowCrosshair) activePreset = 3;
        else if (st.pitchTheme == 2 && st.pitchPattern == 2 && std::abs(st.pitchGridSize - 80.0f) < 1.0f && !st.pitchShowThirds && !st.pitchShowCrosshair) activePreset = 4;
        else if (st.pitchTheme == 5 && st.pitchPattern == 3 && std::abs(st.pitchGridSize - 72.0f) < 1.0f && st.pitchShowThirds && !st.pitchShowCrosshair) activePreset = 5;
    }
    if (uiSegmented("##seg_ppre", "Map Presets", presetNames, 6, activePreset, innerW)) {
        st.pitchCustomColors = false;
        switch (activePreset) {
            case 0: // Classic Web HaxBall Checkerboard
                st.pitchTheme = 1; st.pitchPattern = 1; st.pitchGridSize = 75.0f; st.pitchGridOpacity = 0.20f;
                st.pitchShowThirds = false; st.pitchShowCrosshair = false;
                break;
            case 1: // Pro Tactical Grid
                st.pitchTheme = 1; st.pitchPattern = 2; st.pitchGridSize = 64.0f; st.pitchGridOpacity = 0.28f;
                st.pitchShowThirds = true; st.pitchShowCrosshair = false;
                break;
            case 2: // Minimal High-Contrast Dots
                st.pitchTheme = 4; st.pitchPattern = 4; st.pitchGridSize = 80.0f; st.pitchGridOpacity = 0.22f;
                st.pitchShowThirds = false; st.pitchShowCrosshair = true;
                break;
            case 3: // Midnight Neon Grid+
                st.pitchTheme = 3; st.pitchPattern = 3; st.pitchGridSize = 64.0f; st.pitchGridOpacity = 0.28f;
                st.pitchShowThirds = true; st.pitchShowCrosshair = true;
                break;
            case 4: // Ice Hockey Grid
                st.pitchTheme = 2; st.pitchPattern = 2; st.pitchGridSize = 80.0f; st.pitchGridOpacity = 0.26f;
                st.pitchShowThirds = false; st.pitchShowCrosshair = false;
                break;
            case 5: // Royal Gold Grid+
                st.pitchTheme = 5; st.pitchPattern = 3; st.pitchGridSize = 72.0f; st.pitchGridOpacity = 0.25f;
                st.pitchShowThirds = true; st.pitchShowCrosshair = false;
                break;
        }
        action = OverlayAction::AssistanceChanged;
    }

    iy2 += 30.0f;
    ImGui::SetCursorScreenPos(ImVec2(ix, iy2));
    const char* themes[6] = {"Auto", "Grass", "Ice", "Neon", "Asphalt", "Gold"};
    int th = st.pitchTheme % 6;
    if (uiSegmented("##seg_th", "Pitch Theme", themes, 6, th, innerW)) {
        st.pitchTheme = th;
        st.pitchCustomColors = false;
        action = OverlayAction::AssistanceChanged;
    }

    iy2 += 30.0f;
    ImGui::SetCursorScreenPos(ImVec2(ix, iy2));
    const char* patterns[6] = {"Stripes", "Checker", "Grid", "Grid+", "Dots", "Solid"};
    int pat = std::clamp(st.pitchPattern, 0, 5);
    if (uiSegmented("##seg_pat", "Pitch Pattern", patterns, 6, pat, innerW)) {
        st.pitchPattern = pat;
        action = OverlayAction::AssistanceChanged;
    }

    iy2 += 28.0f;
    float col2 = (innerW - 6.0f) * 0.5f;
    ImGui::SetCursorScreenPos(ImVec2(ix, iy2));
    std::snprintf(buf, sizeof(buf), "%du", static_cast<int>(std::round(st.pitchGridSize)));
    if (uiFlatSlider("##sl_gsz", "Grid Size", buf, (st.pitchGridSize - 32.0f) / 128.0f, col2, t, 88.0f, 44.0f)) {
        st.pitchGridSize = std::clamp(32.0f + std::round(t * 32.0f) * 4.0f, 32.0f, 160.0f);
        action = OverlayAction::AssistanceChanged;
    }
    ImGui::SetCursorScreenPos(ImVec2(ix + col2 + 6.0f, iy2));
    std::snprintf(buf, sizeof(buf), "%d%%", static_cast<int>(std::round(st.pitchGridOpacity * 100.0f)));
    if (uiFlatSlider("##sl_gop", "Grid Opacity", buf, st.pitchGridOpacity / 0.85f, col2, t, 88.0f, 44.0f)) {
        st.pitchGridOpacity = std::clamp(t * 0.85f, 0.0f, 0.85f);
        action = OverlayAction::AssistanceChanged;
    }

    iy2 += 24.0f;
    float col3 = (innerW - 8.0f) / 3.0f;
    ImGui::SetCursorScreenPos(ImVec2(ix, iy2));
    if (uiFlatToggle("##tg_3rd", "Thirds", "", st.pitchShowThirds, col3)) action = OverlayAction::AssistanceChanged;
    ImGui::SetCursorScreenPos(ImVec2(ix + col3 + 4.0f, iy2));
    if (uiFlatToggle("##tg_ax", "Axis", "", st.pitchShowCrosshair, col3)) action = OverlayAction::AssistanceChanged;
    ImGui::SetCursorScreenPos(ImVec2(ix + (col3 + 4.0f) * 2.0f, iy2));
    if (uiFlatToggle("##tg_ccol", "Custom RGB", "", st.pitchCustomColors, col3)) action = OverlayAction::AssistanceChanged;

    // Compact Custom RGB color pickers row
    iy2 += 26.0f;
    auto editRgb = [&](const char* lbl, uint32_t& cVal, float xPos, float w) -> bool {
        float rgb[3] = {
            ((cVal >> 16) & 0xFF) / 255.0f,
            ((cVal >> 8) & 0xFF) / 255.0f,
            (cVal & 0xFF) / 255.0f
        };
        ImGui::SetCursorScreenPos(ImVec2(xPos, iy2));
        ImGui::PushItemWidth(w);
        bool ch = ImGui::ColorEdit3(lbl, rgb, ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoBorder);
        ImGui::PopItemWidth();
        if (ch) {
            uint32_t r = static_cast<uint32_t>(std::clamp(rgb[0], 0.0f, 1.0f) * 255.0f);
            uint32_t g = static_cast<uint32_t>(std::clamp(rgb[1], 0.0f, 1.0f) * 255.0f);
            uint32_t b = static_cast<uint32_t>(std::clamp(rgb[2], 0.0f, 1.0f) * 255.0f);
            cVal = (r << 16) | (g << 8) | b;
            st.pitchCustomColors = true;
            return true;
        }
        return false;
    };
    if (editRgb("Turf##pc_b", st.pitchBaseColor, ix + 4.0f, col3 - 8.0f)) action = OverlayAction::AssistanceChanged;
    if (editRgb("Alt##pc_a", st.pitchAltColor, ix + col3 + 8.0f, col3 - 8.0f)) action = OverlayAction::AssistanceChanged;
    if (editRgb("Lines##pc_l", st.pitchLineColor, ix + (col3 + 4.0f) * 2.0f + 4.0f, col3 - 8.0f)) action = OverlayAction::AssistanceChanged;

    iy2 += 28.0f;
    ImGui::SetCursorScreenPos(ImVec2(ix, iy2));
    const char* trails[6] = {"Off", "Team", "Comet", "Fire", "White", "Rainbow"};
    int tr = st.ballTrailStyle % 6;
    if (uiSegmented("##seg_tr", "Ball Trail", trails, 6, tr, innerW)) {
        st.ballTrailStyle = tr;
        action = OverlayAction::AssistanceChanged;
    }

    iy2 += 30.0f;
    ImGui::SetCursorScreenPos(ImVec2(ix, iy2));
    if (uiFlatToggle("##tg_tc", "Jerseys", "F4", st.showTeamColors, col3)) action = OverlayAction::AssistanceChanged;
    ImGui::SetCursorScreenPos(ImVec2(ix + col3 + 4.0f, iy2));
    if (uiFlatToggle("##tg_id", "IDs", "F5", st.showPlayerIds, col3)) action = OverlayAction::AssistanceChanged;
    ImGui::SetCursorScreenPos(ImVec2(ix + (col3 + 4.0f) * 2.0f, iy2));
    if (uiFlatToggle("##tg_av", "Avatars", "F6", st.showAvatars, col3)) action = OverlayAction::AssistanceChanged;

    iy2 += 26.0f;
    ImGui::SetCursorScreenPos(ImVec2(ix, iy2));
    if (uiFlatToggle("##tg_hl", "Local Halo", "F7", st.showLocalHalo, col2)) action = OverlayAction::AssistanceChanged;
    ImGui::SetCursorScreenPos(ImVec2(ix + col2 + 6.0f, iy2));
    if (uiFlatToggle("##tg_iw", "Invisible Walls", "F9", st.showInvisibleSegments, col2)) action = OverlayAction::AssistanceChanged;

    iy2 += 28.0f;
    ImGui::SetCursorScreenPos(ImVec2(ix, iy2));
    std::snprintf(buf, sizeof(buf), "%d%%", static_cast<int>(std::round(st.ballTrailOpacity * 100.0f)));
    if (uiFlatSlider("##sl_trop", "Trail Opacity", buf, (st.ballTrailOpacity - 0.15f) / 0.85f, col2, t, 88.0f, 44.0f)) {
        st.ballTrailOpacity = std::clamp(0.15f + t * 0.85f, 0.15f, 1.0f);
        action = OverlayAction::AssistanceChanged;
    }
    ImGui::SetCursorScreenPos(ImVec2(ix + col2 + 6.0f, iy2));
    std::snprintf(buf, sizeof(buf), "%.1fpx", st.discOutlineWidth);
    if (uiFlatSlider("##sl_ow", "Outline", buf, (st.discOutlineWidth - 1.0f) / 3.5f, col2, t, 64.0f, 46.0f)) {
        st.discOutlineWidth = std::clamp(1.0f + t * 3.5f, 1.0f, 4.5f);
        action = OverlayAction::AssistanceChanged;
    }

    iy2 += 25.0f;
    ImGui::SetCursorScreenPos(ImVec2(ix, iy2));
    std::snprintf(buf, sizeof(buf), "%d%%", static_cast<int>(std::round(st.localHaloOpacity * 100.0f)));
    if (uiFlatSlider("##sl_hlo", "Halo Glow", buf, (st.localHaloOpacity - 0.10f) / 0.90f, innerW, t, 114.0f, 56.0f)) {
        st.localHaloOpacity = std::clamp(0.10f + t * 0.90f, 0.10f, 1.0f);
        action = OverlayAction::AssistanceChanged;
    }

    // Quick Emoji Avatar Row (14 full-color emojis)
    iy2 += 30.0f;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float eGap = 4.0f;
    float eW = (innerW - eGap * 13.0f) / 14.0f;
    float eH = 30.0f;
    for (int i = 0; i < 14; ++i) {
        ImVec2 e0(ix + i * (eW + eGap), iy2);
        ImVec2 e1(e0.x + eW, e0.y + eH);
        ImGui::SetCursorScreenPos(e0);
        char eid[24];
        std::snprintf(eid, sizeof(eid), "##em_%d", i);
        bool clk = ImGui::InvisibleButton(eid, ImVec2(eW, eH));
        bool hov = ImGui::IsItemHovered();
        bool sel = (st.pendingAvatarChange == kQuickEmojiList[i]);
        if (clk) {
            st.pendingAvatarChange = kQuickEmojiList[i];
            action = OverlayAction::AvatarChanged;
        }
        dl->AddRectFilled(e0, e1, sel ? withAlpha(gTheme.accent, 55) : (hov ? gTheme.cardHover : gTheme.trackBg), 4.0f);
        if (sel) dl->AddRect(e0, e1, gTheme.accent, 4.0f, 0, 1.5f);
        if (emojiTextures[i]) {
            float ico = 20.0f;
            ImVec2 i0(e0.x + (eW - ico) * 0.5f, e0.y + (eH - ico) * 0.5f);
            dl->AddImage((ImTextureID)emojiTextures[i], i0, ImVec2(i0.x + ico, i0.y + ico));
        }
    }

    // Panel 3: VIP Avatar Animator (Moons, Hands, Directions)
    ImVec2 p3(p1.x, p2.y + 362.0f);
    uiPanelBg(p3, W, 126.0f);
    float iy3 = p3.y + 8.0f;

    ImGui::SetCursorScreenPos(ImVec2(ix, iy3));
    if (uiFlatToggle("##tg_avanim", "Avatar Anim", "", st.avatarAnimEnabled, col2)) {
        action = OverlayAction::AssistanceChanged;
    }
    ImGui::SetCursorScreenPos(ImVec2(ix + col2 + 6.0f, iy3));
    if (uiFlatToggle("##tg_avpp", "Bounce (<->)", "", st.avatarAnimPingPong, col2)) {
        action = OverlayAction::AssistanceChanged;
    }

    iy3 += 28.0f;
    ImGui::SetCursorScreenPos(ImVec2(ix, iy3));
    const char* moonPresets[8] = {"Cycle", "Sweep", "Pulse", "Faces", "Scan", "Earth", "Kurd", "Smile"};
    static constexpr int kRow1Map[8] = {0, 1, 2, 3, 4, 11, 10, 7};
    int preRow1 = -1;
    for (int k = 0; k < 8; ++k) if (st.avatarAnimPreset == kRow1Map[k]) preRow1 = k;
    if (uiSegmented("##seg_avm", "Moons / Fun", moonPresets, 8, preRow1, innerW)) {
        st.avatarAnimPreset = kRow1Map[preRow1];
        st.avatarAnimEnabled = true;
        action = OverlayAction::AssistanceChanged;
    }

    iy3 += 28.0f;
    ImGui::SetCursorScreenPos(ImVec2(ix, iy3));
    const char* handPresets[7] = {"Hands", "Point", "Count", "Wave", "Spin", "Move", "Rev"};
    static constexpr int kRow2Map[7] = {9, 5, 6, 8, 12, 13, 14};
    int preRow2 = -1;
    for (int k = 0; k < 7; ++k) if (st.avatarAnimPreset == kRow2Map[k]) preRow2 = k;
    if (uiSegmented("##seg_avi", "Hands / Dir", handPresets, 7, preRow2, innerW)) {
        st.avatarAnimPreset = kRow2Map[preRow2];
        st.avatarAnimEnabled = true;
        action = OverlayAction::AssistanceChanged;
    }

    iy3 += 30.0f;
    ImGui::SetCursorScreenPos(ImVec2(ix, iy3));
    std::snprintf(buf, sizeof(buf), "%.1fs", st.avatarAnimIntervalMs / 1000.0f);
    if (uiFlatSlider("##sl_avint", "Anim Speed", buf, (st.avatarAnimIntervalMs - 100.0f) / 9900.0f, innerW, t, 114.0f, 56.0f)) {
        st.avatarAnimIntervalMs = std::clamp(100 + static_cast<int>(std::round(t * 99.0f)) * 100, 100, 10000);
        action = OverlayAction::AssistanceChanged;
    }
}

// ============================================================================
// TAB 3: MENU — Theme, Accent, Opacity & x88 Settings
// ============================================================================

void CockpitMenu::renderMenuTab(GameRenderer& gr, OverlayAction& action, float W) {
    float t = 0.0f;
    char buf[64];

    // Panel 1: Appearance
    ImVec2 p1 = ImGui::GetCursorScreenPos();
    uiPanelBg(p1, W, 102.0f);
    float innerW = W - 16.0f;
    float ix = p1.x + 8.0f;
    float iy = p1.y + 8.0f;

    ImGui::SetCursorScreenPos(ImVec2(ix, iy));
    const char* modeOpts[2] = {"Dark", "Light"};
    int modeIdx = lightMode ? 1 : 0;
    if (uiSegmented("##seg_theme", "Theme", modeOpts, 2, modeIdx, innerW)) {
        lightMode = (modeIdx == 1);
        action = OverlayAction::AssistanceChanged;
    }

    iy += 30.0f;
    ImGui::SetCursorScreenPos(ImVec2(ix, iy));
    const char* accNames[5] = {"Emerald", "Sky", "Violet", "Amber", "Rose"};
    if (uiSegmented("##seg_acc", "Accent", accNames, 5, accentIdx, innerW)) {
        action = OverlayAction::AssistanceChanged;
    }

    iy += 31.0f;
    ImGui::SetCursorScreenPos(ImVec2(ix, iy));
    std::snprintf(buf, sizeof(buf), "%d%%", static_cast<int>(std::round(menuOpacity * 100.0f)));
    if (uiFlatSlider("##sl_mop", "Menu Opacity", buf, (menuOpacity - 0.65f) / 0.35f, innerW, t, 114.0f, 56.0f)) {
        menuOpacity = std::clamp(0.65f + t * 0.35f, 0.65f, 1.0f);
        action = OverlayAction::AssistanceChanged;
    }

    iy += 28.0f;
    ImGui::SetCursorScreenPos(ImVec2(ix, iy));
    std::snprintf(buf, sizeof(buf), "%d%%", static_cast<int>(std::round(gr.settings.chatOpacity * 100.0f)));
    if (uiFlatSlider("##sl_chop", "Chat Opacity", buf, gr.settings.chatOpacity, innerW, t, 114.0f, 56.0f)) {
        gr.settings.chatOpacity = std::clamp(t, 0.0f, 1.0f);
        action = OverlayAction::AssistanceChanged;
    }

    // Panel 2: x88 Overlay Settings & Full Item/Slider Customizer
    ImVec2 p2(p1.x, p1.y + 140.0f);
    const float p2H = 310.0f;
    uiPanelBg(p2, W, p2H);
    float iy2 = p2.y + 8.0f;

    ImGui::SetCursorScreenPos(ImVec2(ix, iy2));
    uiGroupLabel("x88 Overlay & Customizer", innerW);
    iy2 += 20.0f;

    float col3 = (innerW - 8.0f) / 3.0f;
    ImGui::SetCursorScreenPos(ImVec2(ix, iy2));
    if (uiFlatToggle("##tg_x88", "Enable x88", "", showX88Hud, col3)) action = OverlayAction::AssistanceChanged;
    ImGui::SetCursorScreenPos(ImVec2(ix + col3 + 4.0f, iy2));
    if (uiFlatToggle("##tg_x88k", "Shortcuts", "", x88ShowHotkeys, col3)) action = OverlayAction::AssistanceChanged;
    ImGui::SetCursorScreenPos(ImVec2(ix + (col3 + 4.0f) * 2.0f, iy2));
    if (uiFlatToggle("##tg_x88a", "Active Only", "", x88ActiveOnly, col3)) action = OverlayAction::AssistanceChanged;

    iy2 += 26.0f;
    ImGui::SetCursorScreenPos(ImVec2(ix, iy2));
    if (uiFlatToggle("##tg_x88h", "Header Bar", "", x88ShowHeader, col3)) action = OverlayAction::AssistanceChanged;
    ImGui::SetCursorScreenPos(ImVec2(ix + col3 + 4.0f, iy2));
    if (uiFlatToggle("##tg_x88v", "Slider Values", "", x88ShowValues, col3)) action = OverlayAction::AssistanceChanged;
    ImGui::SetCursorScreenPos(ImVec2(ix + (col3 + 4.0f) * 2.0f, iy2));
    if (uiFlatToggle("##tg_x88av", "Values on OFF", "", x88AlwaysShowValues, col3)) action = OverlayAction::AssistanceChanged;

    iy2 += 28.0f;
    ImGui::SetCursorScreenPos(ImVec2(ix, iy2));
    const char* posOpts[4] = {"Top-Left", "Top-Right", "Bot-Left", "Bot-Right"};
    int pos = x88Position % 4;
    if (uiSegmented("##seg_x88pos", "Corner", posOpts, 4, pos, innerW)) {
        x88Position = pos;
        action = OverlayAction::AssistanceChanged;
    }

    iy2 += 28.0f;
    float slHalf = (innerW - 8.0f) * 0.5f;
    ImGui::SetCursorScreenPos(ImVec2(ix, iy2));
    std::snprintf(buf, sizeof(buf), "%d%%", static_cast<int>(std::round(x88Opacity * 100.0f)));
    if (uiFlatSlider("##sl_x88op", "Opacity", buf, (x88Opacity - 0.30f) / 0.70f, slHalf, t, 64.0f, 44.0f)) {
        x88Opacity = std::clamp(0.30f + t * 0.70f, 0.30f, 1.0f);
        action = OverlayAction::AssistanceChanged;
    }
    ImGui::SetCursorScreenPos(ImVec2(ix + slHalf + 8.0f, iy2));
    std::snprintf(buf, sizeof(buf), "%d%%", static_cast<int>(std::round(x88Scale * 100.0f)));
    if (uiFlatSlider("##sl_x88sc", "Size", buf, (x88Scale - 0.70f) / 0.90f, slHalf, t, 48.0f, 44.0f)) {
        x88Scale = std::clamp(0.70f + t * 0.90f, 0.70f, 1.60f);
        action = OverlayAction::AssistanceChanged;
    }

    // Presets strip for x88 visible rows & sliders
    iy2 += 26.0f;
    ImGui::SetCursorScreenPos(ImVec2(ix, iy2 + 3.0f));
    ImGui::TextDisabled("Visible Items & Sliders:");
    float pBtnW = 58.0f;
    float px = ix + innerW - (pBtnW * 5.0f + 16.0f);
    constexpr uint64_t kAllX88Mask = (1ULL << static_cast<int>(X88Item::Count)) - 1ULL;
    constexpr uint64_t kMinimalX88Mask =
        (1ULL << static_cast<int>(X88Item::AutoGoal)) |
        (1ULL << static_cast<int>(X88Item::AutoSave)) |
        (1ULL << static_cast<int>(X88Item::FakeShot)) |
        (1ULL << static_cast<int>(X88Item::Extrap));
    constexpr uint64_t kSlidersX88Mask =
        (1ULL << static_cast<int>(X88Item::AutoGoal)) |
        (1ULL << static_cast<int>(X88Item::FakeShot)) |
        (1ULL << static_cast<int>(X88Item::ExtendFake)) |
        (1ULL << static_cast<int>(X88Item::FastFake)) |
        (1ULL << static_cast<int>(X88Item::AutoClick)) |
        (1ULL << static_cast<int>(X88Item::AutoShaker)) |
        (1ULL << static_cast<int>(X88Item::MoonOrbit)) |
        (1ULL << static_cast<int>(X88Item::SlowMove)) |
        (1ULL << static_cast<int>(X88Item::TypeStrobe)) |
        (1ULL << static_cast<int>(X88Item::Extrap)) |
        (1ULL << static_cast<int>(X88Item::PingDelay)) |
        (1ULL << static_cast<int>(X88Item::AimDistance)) |
        (1ULL << static_cast<int>(X88Item::LineOpacity)) |
        (1ULL << static_cast<int>(X88Item::Lookahead)) |
        (1ULL << static_cast<int>(X88Item::CameraZoom)) |
        (1ULL << static_cast<int>(X88Item::FieldRotation));

    ImGui::SetCursorScreenPos(ImVec2(px, iy2));
    if (uiMiniBtn("##x88p_def", "Default", pBtnW, 20.0f, x88ItemMask == AppConfig::kDefaultX88Mask)) {
        x88ItemMask = AppConfig::kDefaultX88Mask;
        action = OverlayAction::AssistanceChanged;
    }
    ImGui::SetCursorScreenPos(ImVec2(px + (pBtnW + 4.0f) * 1.0f, iy2));
    if (uiMiniBtn("##x88p_all", "All", pBtnW, 20.0f, x88ItemMask == kAllX88Mask)) {
        x88ItemMask = kAllX88Mask;
        action = OverlayAction::AssistanceChanged;
    }
    ImGui::SetCursorScreenPos(ImVec2(px + (pBtnW + 4.0f) * 2.0f, iy2));
    if (uiMiniBtn("##x88p_min", "Minimal", pBtnW, 20.0f, x88ItemMask == kMinimalX88Mask)) {
        x88ItemMask = kMinimalX88Mask;
        action = OverlayAction::AssistanceChanged;
    }
    ImGui::SetCursorScreenPos(ImVec2(px + (pBtnW + 4.0f) * 3.0f, iy2));
    if (uiMiniBtn("##x88p_sld", "Sliders", pBtnW, 20.0f, x88ItemMask == kSlidersX88Mask)) {
        x88ItemMask = kSlidersX88Mask;
        action = OverlayAction::AssistanceChanged;
    }
    ImGui::SetCursorScreenPos(ImVec2(px + (pBtnW + 4.0f) * 4.0f, iy2));
    if (uiMiniBtn("##x88p_non", "None", pBtnW, 20.0f, x88ItemMask == 0ULL)) {
        x88ItemMask = 0ULL;
        action = OverlayAction::AssistanceChanged;
    }

    // Scrollable 3-column checklist of ALL 32 x88 items & sliders
    iy2 += 24.0f;
    ImGui::SetCursorScreenPos(ImVec2(ix, iy2));
    if (ImGui::BeginChild("##x88_items_grid", ImVec2(innerW, p2.y + p2H - iy2 - 8.0f), true)) {
        struct X88ItemMeta { X88Item id; const char* name; };
        static constexpr X88ItemMeta kX88Meta[] = {
            {X88Item::AutoGoal,       "Auto-Goal (%)"},
            {X88Item::AssistAutoGoal, "Assist Autogoal"},
            {X88Item::AnyGoal,        "Any Goal (10man)"},
            {X88Item::AutoSave,       "Auto-Save"},
            {X88Item::SmartGk,        "Smart GK"},
            {X88Item::PenaltyGk,      "Penalty GK"},
            {X88Item::AntiOpMode,     "Anti-OPMode"},
            {X88Item::AntiFakeShot,   "Anti-FakeShot"},
            {X88Item::FirstTouchSoft, "1st-Touch Soft"},
            {X88Item::AssistedTurn,   "Assisted Turn"},
            {X88Item::FakeShot,       "Fake Shot (ms)"},
            {X88Item::ExtendFake,     "Extend Fake (+t)"},
            {X88Item::FastFake,       "Fast-Fake (t)"},
            {X88Item::AutoClick,      "Auto-Click (ms)"},
            {X88Item::AutoShaker,     "Auto-Shaker (t)"},
            {X88Item::MoonOrbit,      "Moon Orbit (gap)"},
            {X88Item::PlayerBlock,    "Player Block"},
            {X88Item::SlowMove,       "Slow Move (%)"},
            {X88Item::AxisAlign,      "Axis Align"},
            {X88Item::RsHelper,       "Real Soccer"},
            {X88Item::FakeTyping,     "Fake Typing"},
            {X88Item::TypeStrobe,     "Type Strobe (ms)"},
            {X88Item::LiveAimLine,    "Live Aim Line"},
            {X88Item::BallRollLine,   "Ball Roll Line"},
            {X88Item::GambleBot,      "Gamble/Spin Bot"},
            {X88Item::Extrap,         "Slider: Extrap"},
            {X88Item::PingDelay,      "Slider: Ping Delay"},
            {X88Item::AimDistance,    "Slider: Aim Dist"},
            {X88Item::LineOpacity,    "Slider: Line Opac"},
            {X88Item::Lookahead,      "Slider: Lookahead"},
            {X88Item::CameraZoom,     "Slider: Zoom"},
            {X88Item::FieldRotation,  "Slider: Rotation"},
        };
        float availW = ImGui::GetContentRegionAvail().x;
        float cW = (availW - 8.0f) / 3.0f;
        int nItems = static_cast<int>(sizeof(kX88Meta) / sizeof(kX88Meta[0]));
        for (int i = 0; i < nItems; ++i) {
            int col = i % 3;
            if (col > 0) ImGui::SameLine(col * (cW + 4.0f));
            int bit = static_cast<int>(kX88Meta[i].id);
            bool on = (x88ItemMask & (1ULL << bit)) != 0;
            char cid[24];
            std::snprintf(cid, sizeof(cid), "##x88c_%d", bit);
            if (uiFlatToggle(cid, kX88Meta[i].name, "", on, cW)) {
                if (on) x88ItemMask |= (1ULL << bit);
                else {
                    x88ItemMask &= ~(1ULL << bit);
                    if (x88SelectedItem == kX88Meta[i].id) x88SelectedItem = X88Item::None;
                }
                action = OverlayAction::AssistanceChanged;
            }
        }
    }
    ImGui::EndChild();

    // Panel 3: Auto-Gamble / Auto-Spin Bot (/gamble, /spin)
    auto& gb = gr.gambleBot;
    ImVec2 p3(p1.x, p2.y + p2H + 10.0f);
    uiPanelBg(p3, W, 196.0f);
    float iy3 = p3.y + 8.0f;

    ImGui::SetCursorScreenPos(ImVec2(ix, iy3));
    uiGroupLabel("Auto-Gamble & Spin Bot (/gamble | /spin)", innerW);
    iy3 += 20.0f;

    float col2 = (innerW - 6.0f) * 0.5f;
    ImGui::SetCursorScreenPos(ImVec2(ix, iy3));
    bool gbOn = gb.enabled;
    if (uiFlatToggle("##tg_gamble", gb.gameType == AutoGambleBot::GameType::Spin ? "Auto-Spin" : "Auto-Gamble", "", gbOn, col2)) {
        if (gbOn) gb.start();
        else gb.stop();
    }
    ImGui::SetCursorScreenPos(ImVec2(ix + col2 + 6.0f, iy3));
    if (uiMiniBtn("##btn_gb_reset", "Reset Stats", col2, 22.0f, false)) {
        gb.resetStats();
    }

    iy3 += 28.0f;
    ImGui::SetCursorScreenPos(ImVec2(ix, iy3));
    const char* gameOpts[2] = {"Roulette (!gamble)", "Slots (!spin)"};
    int gameIdx = (gb.gameType == AutoGambleBot::GameType::Spin) ? 1 : 0;
    if (uiSegmented("##seg_gb_game", "Game", gameOpts, 2, gameIdx, innerW)) {
        gb.setGameType(gameIdx == 1 ? AutoGambleBot::GameType::Spin : AutoGambleBot::GameType::Roulette);
    }

    iy3 += 28.0f;
    ImGui::SetCursorScreenPos(ImVec2(ix, iy3));
    if (gb.gameType == AutoGambleBot::GameType::Roulette) {
        const char* colOpts[3] = {"AUTO", "RED", "BLACK"};
        int colIdx = (gb.color == "auto") ? 0 : ((gb.color == "black") ? 2 : 1);
        if (uiSegmented("##seg_gb_col", "Color", colOpts, 3, colIdx, col2)) {
            gb.setColor(colIdx == 0 ? "auto" : (colIdx == 2 ? "black" : "red"));
        }
        ImGui::SetCursorScreenPos(ImVec2(ix + col2 + 6.0f, iy3));
        const char* modeOpts3[3] = {"Optimal", "Reverse", "Normal"};
        int stratIdx = (gb.strategy == AutoGambleBot::Strategy::Optimal) ? 0
                     : ((gb.strategy == AutoGambleBot::Strategy::ReverseMartingale) ? 1 : 2);
        if (uiSegmented("##seg_gb_mode", "Mode", modeOpts3, 3, stratIdx, col2)) {
            gb.setStrategy(stratIdx == 0 ? AutoGambleBot::Strategy::Optimal
                         : (stratIdx == 1 ? AutoGambleBot::Strategy::ReverseMartingale
                                          : AutoGambleBot::Strategy::Martingale));
        }
    } else {
        const char* modeOpts3[3] = {"Optimal", "Reverse", "Normal"};
        int stratIdx = (gb.strategy == AutoGambleBot::Strategy::Optimal) ? 0
                     : ((gb.strategy == AutoGambleBot::Strategy::ReverseMartingale) ? 1 : 2);
        if (uiSegmented("##seg_gb_mode_sp", "Strategy", modeOpts3, 3, stratIdx, innerW)) {
            gb.setStrategy(stratIdx == 0 ? AutoGambleBot::Strategy::Optimal
                         : (stratIdx == 1 ? AutoGambleBot::Strategy::ReverseMartingale
                                          : AutoGambleBot::Strategy::Martingale));
        }
    }

    iy3 += 30.0f;
    ImGui::SetCursorScreenPos(ImVec2(ix, iy3));
    int minB = gb.getMinBet();
    int maxBaseSlider = (gb.gameType == AutoGambleBot::GameType::Spin) ? 10000 : 2000;
    int stepBase = (gb.gameType == AutoGambleBot::GameType::Spin) ? 250 : 50;
    std::snprintf(buf, sizeof(buf), "%d", gb.baseBet);
    if (uiFlatSlider("##sl_gb_base", "Base Bet", buf, std::clamp(static_cast<float>(gb.baseBet - minB) / static_cast<float>(maxBaseSlider - minB), 0.0f, 1.0f), col2, t, 76.0f, 48.0f)) {
        int steps = (maxBaseSlider - minB) / stepBase;
        int val = minB + static_cast<int>(std::round(t * steps)) * stepBase;
        gb.setBaseBet(std::clamp(val, minB, maxBaseSlider));
    }
    ImGui::SetCursorScreenPos(ImVec2(ix + col2 + 6.0f, iy3));
    std::snprintf(buf, sizeof(buf), "%.1fs", gb.delaySec);
    if (uiFlatSlider("##sl_gb_del", "Wait Delay", buf, (gb.delaySec - 3.0f) / 5.0f, col2, t, 78.0f, 44.0f)) {
        float val = 3.0f + std::round(t * 50.0f) * 0.1f;
        gb.setDelaySec(std::clamp(val, 3.0f, 8.0f));
    }

    iy3 += 26.0f;
    ImGui::SetCursorScreenPos(ImVec2(ix, iy3));
    std::snprintf(buf, sizeof(buf), "%.2fx", gb.lossMultiplier);
    if (uiFlatSlider("##sl_gb_mult", "Bet Mult", buf, std::clamp((gb.lossMultiplier - 1.0f) / 2.0f, 0.0f, 1.0f), col2, t, 76.0f, 48.0f)) {
        float val = 1.0f + std::round(t * 40.0f) * 0.05f;
        gb.setLossMultiplier(std::clamp(val, 1.0f, 3.0f));
    }
    ImGui::SetCursorScreenPos(ImVec2(ix + col2 + 6.0f, iy3));
    int effMax = gb.getEffectiveMaxBet();
    std::snprintf(buf, sizeof(buf), "%d", effMax);
    if (uiFlatSlider("##sl_gb_max", "Max Cap", buf, std::clamp((effMax - 200.0f) / 9800.0f, 0.0f, 1.0f), col2, t, 68.0f, 52.0f)) {
        int raw = 200 + static_cast<int>(std::round(t * 49.0f)) * 200;
        gb.setMaxBet(std::clamp(raw, 200, 10000));
    }

    iy3 += 27.0f;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    std::snprintf(buf, sizeof(buf), "Next: %lld  |  W: %d  L: %d  |  Net: %+lld  |  Best: %dW / %dL",
                  (long long)gb.currentBet, gb.wins, gb.losses, (long long)gb.netProfit, gb.maxWinStreak, gb.maxLossStreak);
    dl->AddText(ImVec2(ix, iy3), gTheme.textMuted, buf);
}

// ============================================================================
// TAB 3: KITS — Visual Jersey Picker (Rendered Directly From kits_db.json!)
// ============================================================================

static void drawHaxballKitCircle(ImDrawList* dl, ImVec2 center, float R, const SavedKit& kit, bool hovered, ImU32 accentCol) {
    auto toCol = [](uint32_t rgb) -> ImU32 {
        return IM_COL32((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF, 255);
    };

    const int nCol = static_cast<int>(kit.colors.size());
    if (nCol <= 0) {
        dl->AddCircleFilled(center, R, IM_COL32(220, 80, 80, 255), 32);
    } else if (nCol == 1) {
        dl->AddCircleFilled(center, R, toCol(static_cast<uint32_t>(kit.colors[0])), 32);
    } else {
        // Exact HaxBall stripe rendering: rotate stripe bands by angle (0..255 -> 0..2pi)
        // and clip each band analytically to the circle of radius R!
        float rad = static_cast<float>(kit.angle) * (2.0f * 3.1415926535f / 256.0f);
        float nx = std::cos(rad);
        float ny = std::sin(rad);
        float tx = -ny;
        float ty = nx;

        // Draw base circle with middle color first so there are zero anti-aliasing seams
        dl->AddCircleFilled(center, R, toCol(static_cast<uint32_t>(kit.colors[nCol / 2])), 32);

        // Draw each stripe band clipped to the circle using a 24-pt clipped polygon
        for (int s = 0; s < nCol; ++s) {
            float u0 = -R + (2.0f * R * static_cast<float>(s)) / static_cast<float>(nCol);
            float u1 = -R + (2.0f * R * static_cast<float>(s + 1)) / static_cast<float>(nCol);
            u0 = std::clamp(u0, -R, R);
            u1 = std::clamp(u1, -R, R);

            // Sample points along the top arc (u0 -> u1, +v) and bottom arc (u1 -> u0, -v)
            ImVec2 poly[32];
            int pCount = 0;
            constexpr int kSteps = 7;
            for (int k = 0; k <= kSteps; ++k) {
                float u = u0 + (u1 - u0) * (static_cast<float>(k) / kSteps);
                float v = std::sqrt(std::max(0.0f, R * R - u * u));
                poly[pCount++] = ImVec2(center.x + nx * u + tx * v, center.y + ny * u + ty * v);
            }
            for (int k = kSteps; k >= 0; --k) {
                float u = u0 + (u1 - u0) * (static_cast<float>(k) / kSteps);
                float v = -std::sqrt(std::max(0.0f, R * R - u * u));
                poly[pCount++] = ImVec2(center.x + nx * u + tx * v, center.y + ny * u + ty * v);
            }
            dl->AddConvexPolyFilled(poly, pCount, toCol(static_cast<uint32_t>(kit.colors[s])));
        }
    }

    // Classic HaxBall black jersey outline + hover accent halo
    dl->AddCircle(center, R, IM_COL32(0, 0, 0, 240), 32, 2.2f);
    if (hovered) {
        dl->AddCircle(center, R + 3.0f, accentCol, 32, 2.2f);
    }

    // Centered jersey number in kit's exact textColor
    const char* num = "10";
    ImVec2 tsz = ImGui::CalcTextSize(num);
    dl->AddText(ImVec2(center.x - tsz.x * 0.5f, center.y - tsz.y * 0.5f), toCol(kit.textColor), num);
}

void CockpitMenu::renderKitsTab(GameRenderer& gr, HaxballClient& client, float W) {
    static int filterCat = 0; // 0: All, 1: Clubs, 2: Countries
    static std::string lastSelectedKit;

    ImVec2 pTop = ImGui::GetCursorScreenPos();
    const float barH = 34.0f;
    uiPanelBg(pTop, W, barH);

    // Filter pills: All / Clubs / Countries + Reload
    float bx = pTop.x + 8.0f;
    float by = pTop.y + 5.0f;
    ImGui::SetCursorScreenPos(ImVec2(bx, by));
    if (uiMiniBtn("##kf_all", "All", 54.0f, 24.0f, filterCat == 0)) filterCat = 0;
    bx += 60.0f;
    ImGui::SetCursorScreenPos(ImVec2(bx, by));
    if (uiMiniBtn("##kf_clubs", "Clubs", 66.0f, 24.0f, filterCat == 1)) filterCat = 1;
    bx += 72.0f;
    ImGui::SetCursorScreenPos(ImVec2(bx, by));
    if (uiMiniBtn("##kf_ctry", "Countries", 84.0f, 24.0f, filterCat == 2)) filterCat = 2;

    ImGui::SetCursorScreenPos(ImVec2(pTop.x + W - 76.0f, by));
    if (uiMiniBtn("##kf_reload", "Reload", 68.0f, 24.0f, false)) {
        kitCollector.loadFromFile();
    }

    if (!lastSelectedKit.empty()) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        std::string info = "Applied: " + lastSelectedKit;
        ImVec2 isz = ImGui::CalcTextSize(info.c_str());
        dl->AddText(ImVec2(pTop.x + W - 86.0f - isz.x, pTop.y + (barH - isz.y) * 0.5f), gTheme.accent, info.c_str());
    }

    // Scrollable Visual Jersey Grid
    ImVec2 pGrid(pTop.x, pTop.y + barH + 8.0f);
    const float gridH = 330.0f;
    uiPanelBg(pGrid, W, gridH);

    auto kits = kitCollector.getSavedKitsOrdered();
    ImGui::SetCursorScreenPos(ImVec2(pGrid.x + 8.0f, pGrid.y + 8.0f));
    if (ImGui::BeginChild("##kits_grid_scroll", ImVec2(W - 16.0f, gridH - 16.0f), false)) {
        if (kits.empty()) {
            ImGui::TextDisabled("No kits in kits_db.json yet. Use 'Collect Kits' in the Assist tab first!");
        } else {
            const float cellSize = 54.0f;
            const float jerseyR = 20.5f;
            int cols = std::max(1, static_cast<int>((W - 28.0f) / cellSize));
            ImDrawList* dl = ImGui::GetWindowDrawList();
            int shown = 0;

            for (const auto& kit : kits) {
                if (filterCat == 1 && kit.category != "CLUBS") continue;
                if (filterCat == 2 && kit.category != "COUNTRIES") continue;

                int colIdx = shown % cols;
                if (colIdx > 0) ImGui::SameLine(0.0f, 2.0f);

                ImVec2 pos = ImGui::GetCursorScreenPos();
                char btnId[64];
                std::snprintf(btnId, sizeof(btnId), "##kit_%s", kit.name.c_str());
                bool clicked = ImGui::InvisibleButton(btnId, ImVec2(cellSize - 2.0f, cellSize - 2.0f));
                bool hovered = ImGui::IsItemHovered();

                ImVec2 center(pos.x + (cellSize - 2.0f) * 0.5f, pos.y + (cellSize - 2.0f) * 0.5f);
                drawHaxballKitCircle(dl, center, jerseyR, kit, hovered || (lastSelectedKit == kit.name), gTheme.accent);

                if (hovered) {
                    ImGui::SetTooltip("%s", kit.name.c_str());
                }
                if (clicked) {
                    client.sendChat("!kits " + kit.name);
                    lastSelectedKit = kit.name;
                    gr.addAnnouncement("👕 Kit applied: " + kit.name, 0x38BDF8, 0);
                }
                shown++;
            }
        }
    }
    ImGui::EndChild();
}

void CockpitMenu::renderAdminTab(GameRenderer& gr, HaxballClient& client, const World* world, float W) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    bool isAdmin = client.isAdmin();

    // Panel 1: Match, Teams & Limits
    ImVec2 p1 = ImGui::GetCursorScreenPos();
    const float p1H = 148.0f;
    uiPanelBg(p1, W, p1H);

    float ix = p1.x + 10.0f;
    float iy = p1.y + 8.0f;
    float innerW = W - 20.0f;

    dl->AddText(ImVec2(ix, iy), gTheme.textMuted, "Match & Room Controls");
    const char* badgeTxt = isAdmin ? "ADMIN ACTIVE" : "NOT ADMIN (read-only)";
    ImU32 badgeCol = isAdmin ? rgba(34, 197, 94, 255) : rgba(245, 158, 11, 255);
    ImVec2 bsz = ImGui::CalcTextSize(badgeTxt);
    dl->AddText(ImVec2(p1.x + W - 10.0f - bsz.x, iy), badgeCol, badgeTxt);
    iy += 22.0f;

    // Row 1: Match controls
    bool hasMatch = (world && world->hasMatch);
    bool isPaused = (world && world->pauseTickCounter > 0);
    bool locked   = (world && world->teamsLocked);
    float btnW = (innerW - 24.0f) / 7.0f;
    ImGui::SetCursorScreenPos(ImVec2(ix, iy));
    if (uiMiniBtn("##adm_start", hasMatch ? "Stop" : "Start", btnW, 26.0f, !hasMatch)) {
        if (hasMatch) client.stopGame(); else client.startGame();
    }
    ImGui::SameLine(0, 4.0f);
    if (uiMiniBtn("##adm_pause", isPaused ? "Resume" : "Pause", btnW, 26.0f, isPaused)) {
        client.pauseGame();
    }
    ImGui::SameLine(0, 4.0f);
    if (uiMiniBtn("##adm_rst", "Restart", btnW, 26.0f, false)) {
        client.stopGame();
        client.startGame();
    }
    ImGui::SameLine(0, 4.0f);
    if (uiMiniBtn("##adm_auto", "Auto", btnW, 26.0f, false)) {
        client.autoTeams();
    }
    ImGui::SameLine(0, 4.0f);
    if (uiMiniBtn("##adm_lock", locked ? "Unlock" : "Lock", btnW, 26.0f, locked)) {
        client.toggleLockTeams();
    }
    ImGui::SameLine(0, 4.0f);
    if (uiMiniBtn("##adm_swap", "Swap R/B", btnW, 26.0f, false)) {
        client.swapTeams();
    }
    ImGui::SameLine(0, 4.0f);
    if (uiMiniBtn("##adm_spec", "All Spec", btnW, 26.0f, false)) {
        client.resetAllToSpec();
    }

    // Row 2: Score Limit
    iy += 34.0f;
    int curScore = world ? world->scoreLimit : 0;
    dl->AddText(ImVec2(ix, iy + 4.0f), gTheme.textMuted, "Score Limit:");
    static const int kScores[6] = {0, 1, 3, 5, 7, 10};
    float lx = ix + 86.0f;
    for (int i = 0; i < 6; ++i) {
        char id[24], lbl[16];
        std::snprintf(id, sizeof(id), "##adm_sc_%d", i);
        std::snprintf(lbl, sizeof(lbl), "%d", kScores[i]);
        ImGui::SetCursorScreenPos(ImVec2(lx + i * 42.0f, iy));
        if (uiMiniBtn(id, lbl, 38.0f, 22.0f, curScore == kScores[i])) {
            client.setScoreLimit(kScores[i]);
        }
    }

    // Row 3: Time Limit
    iy += 28.0f;
    int curTime = world ? world->timeLimit : 0;
    dl->AddText(ImVec2(ix, iy + 4.0f), gTheme.textMuted, "Time Limit:");
    static const int kTimes[6] = {0, 3, 5, 7, 10, 15};
    for (int i = 0; i < 6; ++i) {
        char id[24], lbl[16];
        std::snprintf(id, sizeof(id), "##adm_tm_%d", i);
        if (kTimes[i] == 0) std::snprintf(lbl, sizeof(lbl), "Off");
        else std::snprintf(lbl, sizeof(lbl), "%dm", kTimes[i]);
        ImGui::SetCursorScreenPos(ImVec2(lx + i * 42.0f, iy));
        if (uiMiniBtn(id, lbl, 38.0f, 22.0f, curTime == kTimes[i])) {
            client.setTimeLimit(kTimes[i]);
        }
    }

    // Row 4: Stadium / Map Switcher (Built-in 0..9 + local .hbs files)
    iy += 30.0f;
    static const char* kBuiltinMaps[10] = {
        "Classic", "Easy", "Small", "Big", "Rounded",
        "Hockey", "Big Hockey", "Big Easy", "Big Rounded", "Huge"
    };
    static std::vector<std::string> hbsFiles;
    static bool hbsScanned = false;
    static int selectedMapIdx = 0;
    if (!hbsScanned) {
        hbsScanned = true;
        std::error_code ec;
        for (const auto& entry : std::filesystem::directory_iterator(".", ec)) {
            if (entry.is_regular_file() && entry.path().extension() == ".hbs") {
                hbsFiles.push_back(entry.path().filename().string());
            }
        }
        std::sort(hbsFiles.begin(), hbsFiles.end());
    }
    int totalMaps = 10 + static_cast<int>(hbsFiles.size());
    selectedMapIdx = std::clamp(selectedMapIdx, 0, std::max(0, totalMaps - 1));
    std::string curMapLabel = (selectedMapIdx < 10)
        ? std::string("[Built-in] ") + kBuiltinMaps[selectedMapIdx]
        : std::string("[HBS] ") + hbsFiles[selectedMapIdx - 10];

    dl->AddText(ImVec2(ix, iy + 4.0f), gTheme.textMuted, "Stadium:");
    ImGui::SetCursorScreenPos(ImVec2(lx, iy));
    ImGui::SetNextItemWidth(innerW - 86.0f - 96.0f);
    if (ImGui::BeginCombo("##adm_map", curMapLabel.c_str())) {
        for (int i = 0; i < totalMaps; ++i) {
            std::string lbl = (i < 10)
                ? (std::string("[Built-in] ") + kBuiltinMaps[i])
                : (std::string("[HBS] ") + hbsFiles[i - 10]);
            bool sel = (i == selectedMapIdx);
            if (ImGui::Selectable(lbl.c_str(), sel)) selectedMapIdx = i;
            if (sel) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    ImGui::SetCursorScreenPos(ImVec2(p1.x + W - 10.0f - 88.0f, iy));
    if (uiMiniBtn("##adm_apply_map", "Set Map", 88.0f, 22.0f, false)) {
        if (hasMatch) client.stopGame();
        if (selectedMapIdx < 10) {
            client.setDefaultStadium(static_cast<uint8_t>(selectedMapIdx));
            gr.addAnnouncement(std::string("🏟 Map -> ") + kBuiltinMaps[selectedMapIdx], 0x38BDF8, 0);
        } else {
            auto st = Stadium::loadFromHbsFile(hbsFiles[selectedMapIdx - 10]);
            if (st) {
                client.setCustomStadium(st);
                gr.addAnnouncement("🏟 Map -> " + hbsFiles[selectedMapIdx - 10], 0x38BDF8, 0);
            }
        }
    }

    // Panel 2: Full Player Roster Manager (Team Move, Admin Toggle, Kick, Ban)
    ImVec2 p2(p1.x, p1.y + p1H + 8.0f);
    const float p2H = 362.0f;
    uiPanelBg(p2, W, p2H);

    float iy2 = p2.y + 8.0f;
    dl->AddText(ImVec2(ix, iy2 + 3.0f), gTheme.textMuted, "Players (Move R/S/B, Admin, Kick/Ban)");
    static char kickReasonBuf[96] = "";
    ImGui::SetCursorScreenPos(ImVec2(p2.x + W - 10.0f - 210.0f, iy2));
    ImGui::SetNextItemWidth(210.0f);
    ImGui::InputTextWithHint("##adm_reason", "Kick/Ban reason (opt)", kickReasonBuf, sizeof(kickReasonBuf));

    iy2 += 26.0f;
    ImGui::SetCursorScreenPos(ImVec2(ix, iy2));
    if (ImGui::BeginChild("##adm_players", ImVec2(innerW, p2H - 42.0f), false)) {
        if (!world || world->players.empty()) {
            ImGui::TextDisabled("No players in room.");
        } else {
            // Sort: Red (1), Spec (0), Blue (2), then by ID
            std::vector<const Player*> sorted;
            sorted.reserve(world->players.size());
            for (const auto& p : world->players) sorted.push_back(&p);
            std::sort(sorted.begin(), sorted.end(), [](const Player* a, const Player* b) {
                auto rank = [](int t) { return (t == 1) ? 0 : (t == 2 ? 2 : 1); };
                if (rank(a->team) != rank(b->team)) return rank(a->team) < rank(b->team);
                return a->id < b->id;
            });

            uint32_t myId = client.getPlayerId();
            for (const Player* p : sorted) {
                ImGui::PushID(static_cast<int>(p->id));
                ImVec4 tCol = (p->team == 1) ? ImVec4(0.95f, 0.36f, 0.36f, 1.0f)
                            : (p->team == 2) ? ImVec4(0.36f, 0.62f, 0.98f, 1.0f)
                                             : ImVec4(0.62f, 0.68f, 0.76f, 1.0f);
                ImGui::TextColored(tCol, "%s #%u %s%s",
                                   (p->team == 1 ? "[R]" : (p->team == 2 ? "[B]" : "[S]")),
                                   p->id, p->name.c_str(), p->admin ? " ★" : "");

                float rightX = innerW - 236.0f;
                ImGui::SameLine(std::max(240.0f, rightX));
                if (uiMiniBtn("R", "R", 26.0f, 20.0f, p->team == 1)) client.setPlayerTeam(p->id, 1);
                ImGui::SameLine(0, 3.0f);
                if (uiMiniBtn("S", "S", 26.0f, 20.0f, p->team == 0)) client.setPlayerTeam(p->id, 0);
                ImGui::SameLine(0, 3.0f);
                if (uiMiniBtn("B", "B", 26.0f, 20.0f, p->team == 2)) client.setPlayerTeam(p->id, 2);
                ImGui::SameLine(0, 6.0f);
                if (uiMiniBtn("Adm", p->admin ? "★" : "☆", 28.0f, 20.0f, p->admin)) {
                    client.setPlayerAdmin(p->id, !p->admin);
                }
                ImGui::SameLine(0, 6.0f);
                if (p->id != myId) {
                    if (uiMiniBtn("Kick", "Kick", 44.0f, 20.0f, false)) {
                        client.kickBanPlayer(p->id, kickReasonBuf, false);
                    }
                    ImGui::SameLine(0, 3.0f);
                    if (uiMiniBtn("Ban", "Ban", 42.0f, 20.0f, false)) {
                        client.kickBanPlayer(p->id, kickReasonBuf, true);
                    }
                }
                ImGui::PopID();
            }
        }
    }
    ImGui::EndChild();
}

// ============================================================================
// TAB 6: KEYS — ALL Controls & Hotkeys (Movement, Kick, Assist, Macros, UI)
// ============================================================================

void CockpitMenu::renderKeysTab(OverlayAction& action, float W) {
    auto& cfg = AppConfig::get();

    struct KeyEntry {
        const char* id;
        const char* label;
        const char* tag;
        int category; // 1:Move & Core, 2:Assist, 3:Hold & Macros, 4:Camera & UI
        int* keyPtr;
        int defaultKey;
    };

    KeyEntry entries[] = {
        // 1: Movement & Core
        {"mv_up",    "Move Up",               "Primary",  1, &cfg.keyMoveUp,        SDLK_w},
        {"mv_up2",   "Move Up (Alt)",         "Alt",      1, &cfg.keyMoveUpAlt,     0},
        {"mv_dn",    "Move Down",             "Primary",  1, &cfg.keyMoveDown,      SDLK_s},
        {"mv_dn2",   "Move Down (Alt)",       "Alt",      1, &cfg.keyMoveDownAlt,   0},
        {"mv_lt",    "Move Left",             "Primary",  1, &cfg.keyMoveLeft,      SDLK_a},
        {"mv_lt2",   "Move Left (Alt)",       "Alt",      1, &cfg.keyMoveLeftAlt,   0},
        {"mv_rt",    "Move Right",            "Primary",  1, &cfg.keyMoveRight,     SDLK_d},
        {"mv_rt2",   "Move Right (Alt)",      "Alt",      1, &cfg.keyMoveRightAlt,  0},
        {"kick_1",   "Kick / Shoot",          "Primary",  1, &cfg.keyKick,          SDLK_SPACE},
        {"kick_2",   "Kick / Shoot (Alt 1)",  "Alt",      1, &cfg.keyKickAlt1,      SDLK_x},
        {"kick_3",   "Kick / Shoot (Alt 2)",  "Alt",      1, &cfg.keyKickAlt2,      SDLK_LSHIFT},
        {"kick_4",   "Kick / Shoot (Alt 3)",  "Alt",      1, &cfg.keyKickAlt3,      SDLK_LCTRL},
        {"chat_1",   "Open Chat",             "Primary",  1, &cfg.keyChat,          SDLK_RETURN},
        {"chat_2",   "Open Chat (Alt)",       "Alt",      1, &cfg.keyChatAlt,       SDLK_t},
        {"lobby",    "Room Lobby",            "Toggle",   1, &cfg.keyLobby,         SDLK_TAB},

        // 2: Assist Toggles
        {"ag",       "Auto-Goal",             "Toggle",   2, &cfg.keyAutoGoal,      SDLK_0},
        {"anyg",     "Any Goal (10man)",      "Toggle",   2, &cfg.keyAnyGoal,       SDLK_1},
        {"aop",      "Anti-OPMode",           "Toggle",   2, &cfg.keyAntiOpMode,    SDLK_2},
        {"afs",      "Anti-FakeShot",         "Toggle",   2, &cfg.keyAntiFakeShot,  SDLK_3},
        {"ftc",      "1st-Touch Soft",        "Toggle",   2, &cfg.keyFirstTouchSoft,SDLK_4},
        {"extf",     "Extend Fake",           "Toggle",   2, &cfg.keyExtendFake,    SDLK_5},
        {"asave",    "Auto-Save",             "Toggle",   2, &cfg.keyAutoSave,      SDLK_6},
        {"sgk",      "Smart GK",              "Toggle",   2, &cfg.keySmartGk,       SDLK_7},
        {"pgk",      "Penalty GK",            "Toggle",   2, &cfg.keyPenaltyGk,     SDLK_8},
        {"fake",     "Fake Shot",             "Toggle",   2, &cfg.keyFakeToggle,    SDLK_f},
        {"ftyp",     "Fake Typing",           "Toggle",   2, &cfg.keyFakeTyping,    SDLK_j},
        {"strobe",   "Type Strobe",           "Toggle",   2, &cfg.keyTypingSpam,    SDLK_u},

        // 3: Hold Tech & Macros
        {"ff_1",     "Fast-Fake",             "Hold",     3, &cfg.keyFastFake,      SDLK_p},
        {"ff_2",     "Fast-Fake (Alt)",       "Hold",     3, &cfg.keyFastFakeAlt,   SDLK_9},
        {"aclk",     "Auto-Click",            "Hold",     3, &cfg.keyRealShot,      SDLK_n},
        {"shk",      "Auto-Shaker",           "Hold",     3, &cfg.keyAutoShake,     SDLK_b},
        {"orb",      "Moon Orbit",            "Hold",     3, &cfg.keyBallOrbit,     SDLK_o},
        {"orbdir",   "Orbit Direction",       "Flip",     3, &cfg.keyAvatarSpam,    SDLK_i},
        {"slow",     "Slow Move",             "Hold",     3, &cfg.keySlowMove,      SDLK_m},
        {"align",    "Axis Align (Throw-In)", "Hold",     3, &cfg.keyAxisAlign,     SDLK_y},
        {"pblk",     "Player Block (Line)",   cfg.playerBlockToggleMode ? "Toggle" : "Hold", 3, &cfg.keyPlayerBlock, SDLK_l},
        {"setp",     "Set-Piece Popup",       "Popup",    3, &cfg.keyAutoCorner,    SDLK_g},
        {"slide",    "RS Slide Macro",        "Macro",    3, &cfg.keySlide,         SDLK_c},
        {"spr_1",    "RS Sprint / Camera",    "Macro",    3, &cfg.keySprint,        SDLK_v},
        {"spr_2",    "RS Sprint (Alt)",       "Macro",    3, &cfg.keySprintAlt,     SDLK_e},
        {"rejoin",   "Insta-Rejoin",          "Action",   3, &cfg.keyDribbleToggle, SDLK_k},

        // 4: Camera, Network & UI
        {"menu",     "Toggle Menu",           "UI",       4, &cfg.keyMenuToggle,    SDLK_INSERT},
        {"t_net",    "Network Tab",           "UI",       4, &cfg.keyTabNetwork,    SDLK_F1},
        {"t_ast",    "Assist Tab",            "UI",       4, &cfg.keyTabAssist,     SDLK_F2},
        {"t_cam",    "Camera Tab",            "UI",       4, &cfg.keyTabCamera,     SDLK_F3},
        {"rot",      "Field Rotation",        "Camera",   4, &cfg.keyFieldRotation, SDLK_r},
        {"ex_dn",    "Extrap -",              "Net",      4, &cfg.keyExtrapDown,    SDLK_COMMA},
        {"ex_dn2",   "Extrap - (Alt)",        "Net",      4, &cfg.keyExtrapDownAlt, SDLK_LEFTBRACKET},
        {"ex_up",    "Extrap +",              "Net",      4, &cfg.keyExtrapUp,      SDLK_PERIOD},
        {"ex_up2",   "Extrap + (Alt)",        "Net",      4, &cfg.keyExtrapUpAlt,   SDLK_RIGHTBRACKET},
        {"z_in",     "Zoom In",               "Camera",   4, &cfg.keyZoomIn,        SDLK_EQUALS},
        {"z_out",    "Zoom Out",              "Camera",   4, &cfg.keyZoomOut,       SDLK_MINUS},
        {"f4",       "Team Colors",           "Visual",   4, &cfg.keyTeamColors,    SDLK_F4},
        {"f5",       "Player IDs",            "Visual",   4, &cfg.keyPlayerIds,     SDLK_F5},
        {"f6",       "Avatars",               "Visual",   4, &cfg.keyAvatars,       SDLK_F6},
        {"f7",       "Local Halo",            "Visual",   4, &cfg.keyLocalHalo,     SDLK_F7},
        {"f8",       "NetGraph",              "Visual",   4, &cfg.keyNetGraph,      SDLK_F8},
        {"f9",       "Invisible Walls",       "Visual",   4, &cfg.keyInvisWalls,    SDLK_F9},
        {"x88_up",   "x88 Select Up",         "x88 HUD",  4, &cfg.keyX88Up,         SDLK_UP},
        {"x88_dn",   "x88 Select Down",       "x88 HUD",  4, &cfg.keyX88Down,       SDLK_DOWN},
        {"x88_lt",   "x88 Adjust - / Toggle", "x88 HUD",  4, &cfg.keyX88Left,       SDLK_LEFT},
        {"x88_rt",   "x88 Adjust + / Toggle", "x88 HUD",  4, &cfg.keyX88Right,      SDLK_RIGHT},
    };
    const int totalEntries = static_cast<int>(sizeof(entries) / sizeof(entries[0]));

    ImVec2 p0 = ImGui::GetCursorScreenPos();
    const float topH = capturingKeyPtr ? 104.0f : 72.0f;
    uiPanelBg(p0, W, topH);

    float ix = p0.x + 8.0f;
    float iy = p0.y + 8.0f;
    float innerW = W - 16.0f;

    // Row 1: Search bar + Reset All button
    ImGui::SetCursorScreenPos(ImVec2(ix, iy));
    ImGui::SetNextItemWidth(innerW - 116.0f);
    ImGui::InputTextWithHint("##keys_search", "Search any control (move, kick, auto-goal, block...)", keysSearchBuf, sizeof(keysSearchBuf));

    ImGui::SetCursorScreenPos(ImVec2(ix + innerW - 108.0f, iy));
    if (uiMiniBtn("##keys_reset_all", "Reset All", 108.0f, 22.0f, false)) {
        cancelKeybindCapture();
        cfg.resetAllKeybinds();
        cfg.save();
        action = OverlayAction::AssistanceChanged;
    }

    // Row 2: Category Filter
    iy += 30.0f;
    ImGui::SetCursorScreenPos(ImVec2(ix, iy));
    const char* catOpts[5] = {"All", "Move & Core", "Assist", "Hold & Macros", "Camera & UI"};
    if (uiSegmented("##seg_keycat", "Filter", catOpts, 5, keysCatFilter, innerW)) {
        cancelKeybindCapture();
    }

    // Row 3: Live capture prompt banner when listening for a key
    if (capturingKeyPtr != nullptr) {
        iy += 30.0f;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImVec2 b0(ix, iy);
        ImVec2 b1(ix + innerW, iy + 24.0f);
        dl->AddRectFilled(b0, b1, gTheme.accentSoft, 4.0f);
        dl->AddRect(b0, b1, gTheme.accent, 4.0f, 0, 1.2f);
        char prompt[160];
        std::snprintf(prompt, sizeof(prompt),
                      "Listening for [%s]  —  Press any key   |   [Bksp/Del] Unbind   |   [Esc] Cancel",
                      capturingKeyName.c_str());
        ImVec2 psz = ImGui::CalcTextSize(prompt);
        dl->AddText(ImVec2(b0.x + (innerW - psz.x) * 0.5f, b0.y + (24.0f - psz.y) * 0.5f), gTheme.text, prompt);
    }

    // Lowercase search needle
    std::string needle = keysSearchBuf;
    for (char& ch : needle) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));

    // Pre-count duplicates for subtle amber warning indicator
    auto countKeyUsage = [&](int k) -> int {
        if (k == 0) return 0;
        int c = 0;
        for (int i = 0; i < totalEntries; ++i) {
            if (*entries[i].keyPtr == k) ++c;
        }
        return c;
    };

    // Scrollable list of ALL controls
    float listY = p0.y + topH + 8.0f;
    float listH = std::max(260.0f, 558.0f - topH);
    ImVec2 pList(p0.x, listY);
    uiPanelBg(pList, W, listH);

    ImGui::SetCursorScreenPos(ImVec2(pList.x + 8.0f, pList.y + 6.0f));
    if (ImGui::BeginChild("##keys_scroll_list", ImVec2(W - 16.0f, listH - 12.0f), false)) {
        static const char* kCatHeaders[5] = {
            "",
            "MOVEMENT & CORE CONTROLS",
            "ASSIST TOGGLES",
            "HOLD TECH & MACROS",
            "CAMERA, NETWORK & UI"
        };

        int lastCat = -1;
        float rowW = ImGui::GetContentRegionAvail().x;
        ImDrawList* dl = ImGui::GetWindowDrawList();

        for (int i = 0; i < totalEntries; ++i) {
            auto& e = entries[i];
            if (keysCatFilter != 0 && e.category != keysCatFilter) continue;

            std::string curKeyLbl = AppConfig::keyLabel(*e.keyPtr);
            if (!needle.empty()) {
                std::string hay = std::string(e.label) + " " + e.tag + " " + curKeyLbl;
                for (char& ch : hay) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                if (hay.find(needle) == std::string::npos) continue;
            }

            if (keysCatFilter == 0 && e.category != lastCat) {
                if (lastCat != -1) ImGui::Dummy(ImVec2(0.0f, 6.0f));
                lastCat = e.category;
                uiGroupLabel(kCatHeaders[e.category], rowW);
            }

            ImGui::PushID(e.id);
            ImVec2 rp = ImGui::GetCursorScreenPos();
            float rowH = 24.0f;
            bool isCap = (capturingKeyPtr == e.keyPtr);
            bool isModified = (*e.keyPtr != e.defaultKey);
            bool isDup = (*e.keyPtr != 0 && countKeyUsage(*e.keyPtr) > 1);

            // Subtle row background on hover or capture
            if (isCap) {
                dl->AddRectFilled(rp, ImVec2(rp.x + rowW, rp.y + rowH), gTheme.accentSoft, 4.0f);
            } else if ((i & 1) == 0) {
                dl->AddRectFilled(rp, ImVec2(rp.x + rowW, rp.y + rowH), rgba(255, 255, 255, lightMode ? 8 : 5), 3.0f);
            }

            // Action name
            dl->AddText(ImVec2(rp.x + 8.0f, rp.y + 4.5f), gTheme.text, e.label);

            // Subtle type tag (Primary / Hold / Toggle / Macro / UI)
            ImVec2 tagSz = ImGui::CalcTextSize(e.tag);
            float tagX = rp.x + rowW - 216.0f - tagSz.x;
            if (tagX > rp.x + 175.0f) {
                dl->AddText(ImVec2(tagX, rp.y + 4.5f), gTheme.textDim, e.tag);
            }

            // Duplicate indicator dot
            if (isDup && !isCap) {
                dl->AddText(ImVec2(rp.x + rowW - 206.0f, rp.y + 4.5f), kAccentPalette[3], "DUP");
            }

            // Keybind capture button
            float bindBtnW = 112.0f;
            float bindX = rp.x + rowW - 174.0f;
            ImGui::SetCursorScreenPos(ImVec2(bindX, rp.y + 2.0f));
            std::string btnText = isCap ? "Press key..." : (curKeyLbl.empty() ? "Unbound" : curKeyLbl);
            bool bindClk = uiMiniBtn("##bind", btnText.c_str(), bindBtnW, 20.0f, isCap);
            if (bindClk) {
                if (isCap) {
                    cancelKeybindCapture();
                } else {
                    capturingKeyPtr = e.keyPtr;
                    capturingKeyName = e.label;
                }
            }

            // Unbind / Delete (X) button
            ImGui::SetCursorScreenPos(ImVec2(bindX + bindBtnW + 4.0f, rp.y + 2.0f));
            if (uiMiniBtn("##del", "X", 24.0f, 20.0f, false)) {
                if (capturingKeyPtr == e.keyPtr) cancelKeybindCapture();
                if (*e.keyPtr != 0) {
                    *e.keyPtr = 0;
                    cfg.save();
                    action = OverlayAction::AssistanceChanged;
                }
            }

            // Reset single key button (shown highlighted when modified from default)
            ImGui::SetCursorScreenPos(ImVec2(bindX + bindBtnW + 32.0f, rp.y + 2.0f));
            if (uiMiniBtn("##rst", "Def", 28.0f, 20.0f, isModified)) {
                if (capturingKeyPtr == e.keyPtr) cancelKeybindCapture();
                if (*e.keyPtr != e.defaultKey) {
                    *e.keyPtr = e.defaultKey;
                    cfg.save();
                    action = OverlayAction::AssistanceChanged;
                }
            }

            ImGui::SetCursorScreenPos(ImVec2(rp.x, rp.y + rowH + 2.0f));
            ImGui::PopID();
        }
        ImGui::Dummy(ImVec2(0.0f, 2.0f));
    }
    ImGui::EndChild();
}

} // namespace haxball

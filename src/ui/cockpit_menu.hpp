#pragma once

#include <SDL2/SDL.h>
#include <array>
#include <cstdint>
#include <string>
#include "../render/renderer.hpp"
#include "../net/haxball_client.hpp"
#include "../physics/world.hpp"
#include "../config/kit_collector.hpp"

struct ImFont;

namespace haxball {

class CockpitMenu {
public:
    enum class X88Item : int {
        None = -1,
        AutoGoal = 0,
        AssistAutoGoal,
        AnyGoal,
        AutoSave,
        SmartGk,
        PenaltyGk,
        AntiOpMode,
        AntiFakeShot,
        FirstTouchSoft,
        AssistedTurn,
        FakeShot,
        ExtendFake,
        FastFake,
        AutoClick,
        AutoShaker,
        MoonOrbit,
        PlayerBlock,
        SlowMove,
        AxisAlign,
        RsHelper,
        FakeTyping,
        TypeStrobe,
        LiveAimLine,
        BallRollLine,
        GambleBot,
        Extrap,
        PingDelay,
        AimDistance,
        LineOpacity,
        Lookahead,
        CameraZoom,
        FieldRotation,
        Count
    };

    CockpitMenu();
    ~CockpitMenu();

    bool init(SDL_Window* window, SDL_Renderer* renderer);
    void shutdown();

    bool isInitialized() const { return initialized; }
    bool shouldRenderOverlay() const { return initialized && showX88Hud; }

    // Process raw (unscaled) SDL event when menu is open. Returns true if consumed.
    bool processEvent(const SDL_Event& rawEvent, bool menuOpen);

    // True while the Keys tab is waiting for the user to press a new hotkey
    bool isCapturingKeybind() const { return capturingKeyPtr != nullptr; }
    void cancelKeybindCapture() { capturingKeyPtr = nullptr; capturingKeyName.clear(); }
    bool wantsTextInput() const;

    // Interactive x88 HUD keyboard editing (Ctrl/Alt + feature shortcut + Arrow keys)
    bool isX88EditActive() const { return x88SelectedItem != X88Item::None; }
    void clearX88Selection() { x88SelectedItem = X88Item::None; }
    bool handleX88KeyDown(
        SDL_Keycode sym,
        SDL_Keymod mods,
        bool isRepeat,
        GameRenderer& gr,
        HaxballClient& client,
        const World* world,
        bool isMultiplayer,
        OverlayAction& outAction
    );

    // Render x88 HUD overlay (if enabled) and/or the 5-tab settings menu (if gr.showSettingsPanel).
    OverlayAction render(
        GameRenderer& gr,
        HaxballClient& client,
        const World* world,
        int pingMs,
        int fps,
        bool isSandbox,
        int screenW,
        int screenH
    );

    // Menu appearance & x88 HUD settings (persisted in AppConfig)
    bool lightMode = false;
    int accentIdx = 0;            // 0:Emerald, 1:Sky, 2:Violet, 3:Amber, 4:Rose
    float menuOpacity = 0.96f;
    bool showX88Hud = true;
    int x88Position = 0;          // 0:Top-Left, 1:Top-Right, 2:Bottom-Left, 3:Bottom-Right
    bool x88ActiveOnly = false;
    bool x88ShowHotkeys = true;
    bool x88ShowHeader = true;
    bool x88ShowValues = true;
    bool x88AlwaysShowValues = false;
    uint64_t x88ItemMask = 0;
    float x88Opacity = 0.92f;
    float x88Scale = 1.00f;

    bool isX88ItemEnabled(X88Item item) const {
        int idx = static_cast<int>(item);
        if (idx < 0 || idx >= static_cast<int>(X88Item::Count)) return false;
        return (x88ItemMask & (1ULL << idx)) != 0;
    }

    // Kit Collector (cycles !kits <NAME> and saves TeamColors to kits_db.json)
    KitCollector kitCollector;

private:
    void loadEmojiTextures();
    void destroyEmojiTextures();

    void drawX88Overlay(const GameRenderer& gr, const World* world, int pingMs, int fps, bool isSandbox, float dispW, float dispH);

    void renderNetworkTab(GameRenderer& gr, HaxballClient& client, OverlayAction& action, float W);
    void renderAssistTab(GameRenderer& gr, const World* world, OverlayAction& action, float W);
    void renderCameraTab(GameRenderer& gr, OverlayAction& action, float W);
    void renderMenuTab(GameRenderer& gr, OverlayAction& action, float W);
    void renderKitsTab(GameRenderer& gr, HaxballClient& client, float W);
    void renderAdminTab(GameRenderer& gr, HaxballClient& client, const World* world, float W);
    void renderKeysTab(OverlayAction& action, float W);

    SDL_Window* sdlWindow = nullptr;
    SDL_Renderer* sdlRenderer = nullptr;
    bool initialized = false;
    bool wasOpenLastFrame = false;

    ImFont* fontRegular = nullptr;
    ImFont* fontBold = nullptr;
    ImFont* fontSmall = nullptr;
    std::array<SDL_Texture*, 14> emojiTextures{};

    // Local UI state for Fake Ping controls
    int fakePingModeIdx = 0;      // 0:Off 1:Static 2:Flash 3:Random 4:Wave 5:Count
    int fakePingStaticMs = 69;
    int fakePingIntervalMs = 500;

    // Active row selected for inline x88 arrow-key editing
    X88Item x88SelectedItem = X88Item::None;

    // Live hotkey capture state for the Keys tab
    int* capturingKeyPtr = nullptr;
    std::string capturingKeyName;
    int keysCatFilter = 0;        // 0:All, 1:Move & Core, 2:Assist, 3:Hold & Macros, 4:Camera & UI
    char keysSearchBuf[64] = "";
};

} // namespace haxball

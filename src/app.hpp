#pragma once

#include <SDL2/SDL.h>
#include "net/haxball_client.hpp"
#include "bot/pro_bot_brain.hpp"
#include "game/ldc_rules_engine.hpp"
#include "net/haxball_server.hpp"
#include "game/real_soccer_25d.hpp"
#include "physics/world.hpp"
#include "render/renderer.hpp"
#include "ui/room_browser.hpp"
#include "ui/cockpit_menu.hpp"
#include "ui/replay_analyzer.hpp"
#include "audio/sound.hpp"
#include <memory>
#include <string>
#include <deque>
#include <mutex>
#include <vector>

namespace haxball {

enum class AppState {
    Browser,
    Connecting,
    Multiplayer,
    Sandbox,
    Replay
};

class App {
public:
    App();
    ~App();

    bool init(const std::string& autoRoom = "", bool autoSandbox = false, bool testMode = false, bool verbose = false, bool autoLocal25D = false, bool autoBot5v5 = false, bool autoWatch5v5 = false, const std::string& autoWatchDrill = "");
    void run();

private:
    void handleEvents();
    void drainClientEvents();
    void processServerTickAssistant(double frameDt);
    void update(double dt);
    void render(double frameDt);
    void handleOverlayAction(OverlayAction action);
    void syncSettingsToConfig(bool immediate = false);
    void flushPendingConfigSave(bool force = false);
    void syncTextInputState();

    void startMultiplayer(const std::string& roomId, const std::string& password = "");
    void startSandbox();
    void startBotMatch5v5(bool watchOnly = false);
    void startDrillWatch(const std::string& mode);
    void resetDrillWatchScenario();
    void startPenaltyPractice();
    void resetPenaltyRound();
    void startCornerPractice();
    void resetCornerRound();
    void startLocal25D();
    void leaveToBrowser();

    bool testMode = false;
    bool verbose = false;
    double testTimer = 0.0;
    double connectedTestTimer = 0.0;
    uint32_t initialConnectedFrame = 0;

    SDL_Window* window = nullptr;
    SDL_Renderer* sdlRenderer = nullptr;
    bool isRunning = true;

    AppState state = AppState::Browser;

    RoomBrowser browser;
    GameRenderer gameRenderer;
    CockpitMenu cockpitMenu;
    ReplayAnalyzer replayAnalyzer;
    FontRenderer connectingFont;
    SoundManager sound;
    HaxballClient client;

    std::shared_ptr<World> sandboxWorld;
    std::shared_ptr<World> sandboxRenderWorld;
    std::deque<World> sandboxHistory;

    struct ClientUiEvent {
        enum class Type { Connected, Disconnected, Chat, Announcement, GoalReset };
        Type type = Type::Connected;
        std::string sender;
        std::string text;
        uint32_t color = 0xFFFFFF;
        int team = 0;
        bool isAdmin = false;
        uint8_t style = 0;
        uint8_t sound = 0;
    };
    std::mutex clientEventMutex;
    std::vector<ClientUiEvent> pendingClientEvents;
    bool penaltyPracticeMode = false;
    bool cornerPracticeMode = false;
    bool local25DMode = false;
    std::unique_ptr<HaxballServer> local25DServer;
    std::unique_ptr<RealSoccer25D> local25DGame;
    bool cornerPracticeTop = false;        // false: Bottom-Right corner, true: Top-Right corner
    bool cornerPracticeKickTaken = false;
    bool cornerPracticeRoundFinished = false;
    int cornerPracticeChargeTicks = 0;
    int cornerPracticePostKickTicks = 0;
    int cornerPracticeResetDelayTicks = 0;
    int cornerPracticeGoals = 0;
    int cornerPracticeAttempts = 0;
    int cornerCurveTicks = 0;
    Vec2 cornerBallGravity{0.0, 0.0};
    int penaltyGoals = 0;
    int penaltySaves = 0;
    int penaltyMisses = 0;
    int penaltyRoundTicks = 0;
    int penaltyPostKickTicks = 0;
    int penaltyResetDelayTicks = 0;
    bool penaltyKickTaken = false;
    bool penaltyGkTouched = false;
    bool penaltyRoundFinished = false;
    bool penaltyRunupStarted = false;
    int penaltyStopTicks = 0;
    uint32_t penaltyBotLastMask = 0;
    float currentSmoothedExtrapolation = 0.0f;
    uint32_t currentKeyMask = 0;
    uint32_t lastAssistantServerFrame = 0xFFFFFFFFu;
    std::shared_ptr<World> frameRenderWorld;
    std::shared_ptr<World> frameRealWorld;

    // SOCD / Last-Input Priority state tracking
    uint32_t rawPhysicalMask = 0; // Raw physical inputs without SOCD resolution
    uint64_t pressTimeUp = 0;
    uint64_t pressTimeDown = 0;
    uint64_t pressTimeLeft = 0;
    uint64_t pressTimeRight = 0;
    int socdHoldTicksRemainingX = 0; // Transition delay hold ticks for horizontal axis (v=0 pivot)
    int socdHoldTicksRemainingY = 0; // Transition delay hold ticks for vertical axis (v=0 pivot)
    uint32_t socdPendingMaskX = 0;
    uint32_t socdPendingMaskY = 0;

    uint32_t resolveSOCD(uint32_t rawMask);

    int fps = 60;
    int frameCount = 0;
    Uint32 fpsTimer = 0;

    bool botMatch5v5Mode = false;
    bool botMatchWatchOnly = false;
    std::string drillWatchMode;
    int drillWatchTick = 0;
    int drillWatchRound = 0;
    std::vector<std::pair<uint32_t, ProBotBrain>> botMatchBrains;
    LdcRulesEngine botMatchRules;
    int botMatchLoadedGen = -1;
    int botMatchReloadTick = 0;

    // Sandbox roulette simulator for testing Auto-Gamble Bot offline
    bool sandboxGamblePending = false;
    float sandboxGambleTimer = 0.0f;
    std::string sandboxGambleColor = "red";
    int64_t sandboxGambleAmount = 200;
    void triggerSandboxGamble(const std::string& chatMsg);

    // VIP Avatar Animator runtime state
    double avatarAnimTimer = 0.0;
    int avatarAnimFrameIdx = 0;
    int avatarAnimDir = 1;
    bool avatarAnimWasEnabled = false;
    int avatarAnimLastPreset = -1;
    void updateAvatarAnimator(double dt);

    // Debounced config persistence & SDL text input / Windows IME gate
    bool configSaveDirty = false;
    std::chrono::steady_clock::time_point configDirtySince{};
    bool sdlTextInputActive = true;
};

} // namespace haxball

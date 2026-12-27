#pragma once

#include <SDL2/SDL.h>
#include "../math/vec2.hpp"
#include "../physics/world.hpp"
#include "../assist/tactical_assistant.hpp"
#include "../assist/auto_gamble_bot.hpp"
#include "font.hpp"
#include <algorithm>
#include <string>
#include <vector>
#include <deque>
#include <cstdint>
#include <mutex>

namespace haxball {

struct ChatMessage {
    std::string sender;
    std::string text;
    uint32_t color = 0xFFFFFF;
    int senderTeam = 0;
    bool isAdmin = false;
    bool isAnnouncement = false;
    uint8_t style = 0; // 0: normal, 1: bold, 2: italic, 3: small, 4: small-bold, 5: small-italic
    float age = 0.0f;
};

struct KickRippleEffect {
    Vec2 worldPos;
    float age = 0.0f;
    float maxAge = 0.45f;
    SDL_Color color{255, 255, 255, 220};
};

struct EsportsSettings {
    int extrapolationMs = 0;          // -200 .. +500 ms
    int handicapMs = 0;               // 0 .. +250 ms
    bool vsync = false;               // false = low-latency uncapped/high FPS
    int fpsCap = 240;                 // 60 .. 500 (500 = Uncapped)
    int cameraMode = 0;               // 0: Haxball Default (Ball+Player), 1: Player Lock, 2: Ball Lock, 3: Full Pitch

    // Field Rotation (0: 0° Horiz, 1: 90° Vert Attack-Up Red, 2: 180° Horiz Flip, 3: 270° Vert Attack-Up Blue, 4: Auto Vertical Attack-Up)
    int fieldRotation = 0;

    // Visuals & Fun Customizer (F3 Menu)
    int pitchTheme = 0;               // 0: Auto, 1: Checkered Grass, 2: Ice Hockey, 3: Midnight Neon, 4: Street Futsal, 5: Royal Gold
    int pitchPattern = 0;             // 0: Stripes, 1: Checker, 2: Grid, 3: Grid+, 4: Dots, 5: Solid
    float pitchGridSize = 75.0f;      // 32 .. 160 world units
    float pitchGridOpacity = 0.22f;   // 0.00 .. 0.85
    bool pitchShowThirds = false;     // Subtle vertical pitch-thirds tactical guides
    bool pitchShowCrosshair = false;  // Subtle center X/Y axis lines through (0, 0)
    bool pitchCustomColors = false;   // Override theme colors with custom RGB
    uint32_t pitchBaseColor = 0x718C5A;
    uint32_t pitchAltColor = 0x698253;
    uint32_t pitchLineColor = 0xC7E6BD;
    int ballTrailStyle = 1;           // 0: Off, 1: Auto-Team, 2: Neon Comet, 3: Fire Speed, 4: Pure White, 5: Rainbow Ghost
    float ballTrailOpacity = 0.65f;   // 0.15 .. 1.00
    float discOutlineWidth = 2.2f;    // 1.0 .. 4.5 px
    float localHaloOpacity = 0.45f;   // 0.10 .. 1.00
    float chatOpacity = 0.85f;        // 0.00 .. 1.00 (0% hides passive chat)

    bool showTeamColors = true;
    bool showAvatars = true;
    bool showPlayerIds = false;
    bool showLocalHalo = true;
    bool showNetGraph = true;
    bool showChatIndicators = true;
    bool showInvisibleSegments = false;
    bool showDesyncGhost = false;     // True = renders authoritative (real server) position ghost alongside predicted disc
    bool splitExtrapEnabled = false;       // Full extrap for self & free ball, damped opponent WASD after 2 ticks
    bool visualErrorSmoothEnabled = false; // Visual-only 35ms error decay on opponent juke snaps (never smooths ball)
    bool tightClockSyncEnabled = false;    // Lower-percentile (25%) minimum-latency clock offset lock

    std::string pendingAvatarChange;

    // Animated Avatar (VIP)
    bool avatarAnimEnabled = false;
    int avatarAnimPreset = 1;         // 0:Moon Cycle, 1:Moon Sweep, 2:Moon Pulse, 3:Moon Faces, 4:Scanner, 5:Clock, 6:12h, 7:Smile, 8:Stars, 9:Hearts, 10:Custom
    int avatarAnimIntervalMs = 1500;  // 200 .. 10000 ms (0.2s .. 10.0s)
    bool avatarAnimPingPong = false;  // false: Loop (A->B->C->A), true: Bounce (A->B->C->B->A)
    std::vector<std::string> avatarAnimCustomFrames = {"⚽", "🔥", "⚡", "👑"};

    static const char* getAvatarAnimPresetName(int preset) {
        static constexpr const char* kNames[16] = {
            "Moon Cycle (🌑🌒🌓🌔🌕🌖🌗🌘)",
            "Moon Sweep (🌑🌘🌗🌖🌕🌖🌗🌘↔🌑🌒🌓🌔🌕)",
            "Moon Pulse (🌑🌒🌓🌔🌕🌔🌓🌒)",
            "Moon Faces (🌜🌚🌛🌝)",
            "Scanner (⬛🟥🟧🟨⬜🟨🟧🟥)",
            "Pointer Spin (👆👉👇👈)",
            "Finger Count (✊☝️✌️🤟🖖🖐️)",
            "Smile (😀😃😄😁😆😉)",
            "Hand Wave (👋🤚✋🖐️✋🤚)",
            "Hands (20 Emojis)",
            "Kurdistan (🔴☀️🟢)",
            "Earth (🌍🌎🌏)",
            "Arrows Spin (⬆️↗️➡️↘️⬇️↙️⬅️↖️)",
            "Arrows Follow Move",
            "Arrows Reverse Move",
            "Custom"
        };
        return kNames[std::clamp(preset, 0, 15)];
    }

    static const std::vector<std::string>& getAvatarAnimPresetFrames(int preset) {
        static const std::vector<std::string> kMoonCycle = {"🌑", "🌒", "🌓", "🌔", "🌕", "🌖", "🌗", "🌘"};
        static const std::vector<std::string> kMoonSweep = {"🌑", "🌘", "🌗", "🌖", "🌕", "🌖", "🌗", "🌘", "🌑", "🌒", "🌓", "🌔", "🌕", "🌔", "🌓", "🌒"};
        static const std::vector<std::string> kMoonPulse = {"🌑", "🌒", "🌓", "🌔", "🌕", "🌔", "🌓", "🌒"};
        static const std::vector<std::string> kMoonFaces = {"🌜", "🌚", "🌛", "🌝"};
        static const std::vector<std::string> kScanner   = {"⬛", "🟥", "🟧", "🟨", "⬜", "🟨", "🟧", "🟥"};
        static const std::vector<std::string> kPoint     = {"👆", "👉", "👇", "👈"};
        static const std::vector<std::string> kCount     = {"✊", "☝️", "✌️", "🤟", "🖖", "🖐️"};
        static const std::vector<std::string> kSmile     = {"😀", "😃", "😄", "😁", "😆", "😉"};
        static const std::vector<std::string> kWave      = {"👋", "🤚", "✋", "🖐️", "✋", "🤚"};
        static const std::vector<std::string> kHands     = {
            "✊", "👊", "🤛", "🤜", "👍",
            "👎", "👌", "🤏", "🤞", "✌️",
            "🤟", "🤘", "🤙", "☝️", "👆",
            "👉", "👇", "👈", "✋", "🖐️"
        };
        static const std::vector<std::string> kKurdistan = {"🔴", "☀️", "🟢"};
        static const std::vector<std::string> kEarth     = {"🌍", "🌎", "🌏"};
        static const std::vector<std::string> kArrows    = {"⬆️", "↗️", "➡️", "↘️", "⬇️", "↙️", "⬅️", "↖️"};
        switch (preset) {
            case 0: return kMoonCycle;
            case 1: return kMoonSweep;
            case 2: return kMoonPulse;
            case 3: return kMoonFaces;
            case 4: return kScanner;
            case 5: return kPoint;
            case 6: return kCount;
            case 7: return kSmile;
            case 8: return kWave;
            case 9: return kHands;
            case 10: return kKurdistan;
            case 11: return kEarth;
            case 12: return kArrows;
            default: return kMoonSweep;
        }
    }
};

enum class OverlayAction {
    None,
    JoinRed,
    JoinSpectators,
    JoinBlue,
    StartStopGame,
    PauseResumeGame,
    AutoTeams,
    LeaveRoom,
    ToggleVSync,
    ExtrapolationChanged,
    AssistanceChanged,
    AvatarChanged
};

class GameRenderer {
public:
    GameRenderer();
    ~GameRenderer();

    bool init(SDL_Renderer* renderer, const std::string& fontPath);
    void update(double dt, int currentPingMs);
    void renderWorld(SDL_Renderer* renderer, const World& world, uint32_t myPlayerId, int pingMs, int maxPingMs, int fps, double dt, bool isSandbox = false, const World* realWorld = nullptr);

    void addChatMessage(const std::string& sender, const std::string& text, uint32_t color = 0xFFFFFF, int team = 0, bool isAdmin = false);
    void addAnnouncement(const std::string& text, uint32_t color, uint8_t style);
    void clearChat();
    void spawnKickRipple(const Vec2& pos, SDL_Color col = {255, 255, 255, 220});
    void spawnGoalConfetti(const Vec2& pos, int scoringTeam);

    void setZoom(float z) { zoom = std::clamp(z, 0.45f, 2.60f); }
    float getZoom() const { return zoom; }
    void applyZoomPreset(int presetIdx); // 1..7

    int getEffectiveFieldRotation(int localPlayerTeam) const;
    float getRotationRadians() const;
    uint32_t remapInputForRotation(uint32_t screenKeyMask, int localPlayerTeam) const;

    OverlayAction handleOverlayClick(int mx, int my, int screenW, int screenH, const World& world, uint32_t myPlayerId, bool isSandbox = false);
    OverlayAction handleOverlayDrag(int mx, int my, int screenW, int screenH);

    bool isChatOpen = false;
    int chatPosition = 0;         // 0:Bottom-Left, 1:Top-Left, 2:Bottom-Right, 3:Top-Right
    struct ChatAcMatch {
        uint32_t id = 0;
        std::string name;
        int team = 0;
    };
    std::vector<ChatAcMatch> chatAcMatches;
    int chatAcSelectedIdx = 0;
    std::string chatAcPrefix;     // "@", "@@", or "#"
    size_t chatAcTokenStart = 0;
    std::string lastChatAcBuffer;
    size_t lastChatAcPlayerCount = 0;

    void updateChatAutocomplete(const World& world);
    bool hasChatAutocomplete() const { return isChatOpen && !chatAcMatches.empty(); }
    void moveChatAutocomplete(int delta);
    bool acceptChatAutocomplete();
    bool showRoomMenu = false;
    bool showCornerPopup = false;         // ImGui Corner Kick choice popup ([G]: Try Score vs Pass Teammate)
    bool showChatCopyModal = false;       // ImGui Selectable Chat Log for individual copy
    std::string getFullChatLogText() const;
    int lobbyScrollOffset[3] = {0, 0, 0}; // Per-team scroll offsets (0:Spec, 1:Red, 2:Blue)
    void scrollRoomLobby(int deltaLines, int mx, int my, int screenW, int screenH);
    bool showSettingsPanel = false;     // Unified Dashboard Menu (F1/F2/F3 / Insert / Menu Click)
    bool useImGuiDashboard = false;     // When true, Dear ImGui Cockpit Deck renders & handles the dashboard
    int activeMenuTab = 1;              // 0: Network & Cam [F1], 1: Tactical [F2], 2: Visuals [F3]
    float settingsScrollY = 0.0f;       // Vertical scroll offset for F1/F2/F3 dashboard modal
    void scrollSettingsPanel(float deltaPx, int screenH);
    int chatScrollOffset = 0;
    std::string chatInputBuffer;
    void scrollChat(int deltaLines);

    EsportsSettings settings;
    TacticalAssistant assistant;
    AutoGambleBot gambleBot;

    Vec2 worldToScreen(const Vec2& worldPos, int screenW, int screenH) const;
    Vec2 screenToWorld(const Vec2& screenPos, int screenW, int screenH) const;
    void clearBanner() { bannerAnimTimer = 0.0; }

    // Static anti-aliased vector drawing helpers (also usable by RoomBrowser UI)
    static void drawAACircleFilled(SDL_Renderer* renderer, float cx, float cy, float radius, SDL_Color color, int segments = 40);
    static void drawAARing(SDL_Renderer* renderer, float cx, float cy, float radius, float thickness, SDL_Color color, int segments = 40);
    static void drawAALine(SDL_Renderer* renderer, float x0, float y0, float x1, float y1, float thickness, SDL_Color color);
    static void drawAAArc(SDL_Renderer* renderer, float cx, float cy, float radius, float startAngle, float endAngle, bool increasingAngle, float thickness, SDL_Color color);
    static void drawRoundedRect(SDL_Renderer* renderer, float x, float y, float w, float h, float r, SDL_Color fillCol, SDL_Color borderCol = {0, 0, 0, 0}, float borderWidth = 0.0f);

private:
    void createPitchTextures(SDL_Renderer* renderer);
    void updateCamera(const World& world, uint32_t myPlayerId, int screenW, int screenH, double dt);
    void drawPitch(SDL_Renderer* renderer, const Stadium& stadium, int screenW, int screenH);
    void drawFunEffectsUnder(SDL_Renderer* renderer, const World& world, int screenW, int screenH);
    void drawJoints(SDL_Renderer* renderer, const World& world, int screenW, int screenH);
    void drawTacticalOverlay(SDL_Renderer* renderer, const World& world, uint32_t myPlayerId, int screenW, int screenH);
    void drawDiscs(SDL_Renderer* renderer, const World& world, uint32_t myPlayerId, int screenW, int screenH);
    void drawStripedPlayerDisc(SDL_Renderer* renderer, float cx, float cy, float radius, const TeamColors& tc, uint32_t fallbackColor);
    void drawLocationIndicators(SDL_Renderer* renderer, const World& world, uint32_t myPlayerId, int screenW, int screenH);
    void drawHUD(SDL_Renderer* renderer, const World& world, uint32_t myPlayerId, int pingMs, int maxPingMs, int fps, int screenW, int screenH);
    void drawChat(SDL_Renderer* renderer, const World& world, int screenW, int screenH);
    void drawRoomLobbyModal(SDL_Renderer* renderer, const World& world, uint32_t myPlayerId, int screenW, int screenH, bool isSandbox);
    void drawMenuTabsHeader(SDL_Renderer* renderer, float x, float y, float w, int activeTab);
    void drawSliderRow(SDL_Renderer* renderer, float x, float y, float w, const std::string& label, const std::string& valStr, float normVal, SDL_Color barColor);
    void drawUnifiedDashboardModal(SDL_Renderer* renderer, const World& world, int screenW, int screenH);

    Vec2 cameraPos{0.0, 0.0};
    float zoom = 1.0f;
    int activeRotation = 0; // 0..3 computed per frame from settings.fieldRotation and local team

    FontRenderer fontSmall;
    FontRenderer font;
    FontRenderer fontLarge;
    FontRenderer fontBanner;

    SDL_Texture* grassTileTex = nullptr;
    SDL_Texture* hockeyTileTex = nullptr;

    mutable std::mutex chatMutex;
    std::deque<ChatMessage> chatMessages;
    struct RenderedChatRow {
        float yTop = 0.0f;
        float yBot = 0.0f;
        std::string fullText;
    };
    std::vector<RenderedChatRow> renderedChatRows;
    float chatCopyToastTimer = 0.0f;
    float lastChatBoxX = 14.0f;
    float lastChatBoxW = 560.0f;
    std::deque<int> pingHistory;
    double pingSampleTimer = 0.0;

    std::deque<Vec2> ballTrailPositions;
    double ballTrailTimer = 0.0;
    int lastBallTouchTeam = 0; // 0: None, 1: Red, 2: Blue
    std::vector<KickRippleEffect> kickRipples;

    int prevMatchState = 0;
    double bannerAnimTimer = 0.0;
    std::string bannerLine1;
    std::string bannerLine2;
    SDL_Color bannerColor{255, 255, 255, 255};
};

} // namespace haxball

#pragma once

#include <SDL2/SDL.h>
#include <string>
#include <vector>
#include <fstream>
#include <iostream>
#include <chrono>
#include <algorithm>
#include <nlohmann/json.hpp>
#include "../net/crypto_auth.hpp"

namespace haxball {

struct AuthProfile {
    std::string id;
    std::string label;
    std::string key;
};

class AppConfig {
public:
    std::string playerName = "ProPlayer";
    std::string playerAvatar = "⚽";
    std::string playerFlag = "nl";
    std::string directRoomId = "";
    std::string directPassword = "";
    std::string cfClearance = "";

    std::string activeAuthId = "auth_main";
    std::vector<AuthProfile> authProfiles;

    // Performance & Assistance Settings
    int extrapolationMs = 0;          // 0 .. 150 ms
    int handicapMs = 0;               // 0 .. 250 ms
    bool antiFakeShot = true;
    bool antiOpMode = false;          // Anti-OPMode: render opponents smoothly at 0ms while keeping high extrapolation on yourself & ball
    bool autoFakeShot = true;         // Toggle for auto fake shot
    bool fakeShotExtendEnabled = true; // Auto-extended multi-tick fake shot (auto-computes longest safe hold)
    int fakeShotExtendTicks = 0;       // 0 = Auto (Safe), 1..5 = Manual Safe, 6..15 = Overdrive / Unsafe
    bool socdLastInputPriority = true; // Last-Input Priority (SOCD / Null-Movement canceling) for Left/Right & Up/Down
    int socdDelayTicks = 0;           // 0 .. 4 ticks transition delay / pivot hold on rapid jukes
    int fakeShotIntervalMs = 500;     // 50 .. 1000 ms (Fake Shot Cooldown)
    int realShotIntervalMs = 60;      // 0 .. 1000 ms (Real Shot Cadence, 0ms = max lockstep tick cadence)
    int slowSpeedPercent = 50;        // 10% .. 90% (Hold 'M' slow movement rate)
    bool autoShakeEnabled = true;     // Auto-Shaker: rapid jitter/shake movement when holding [B]
    int autoShakeFrequencyTicks = 4;  // 1 .. 12 ticks per shake cycle (default 4 ticks)
    bool ballOrbitEnabled = true;     // Moon Satellite Orbit: rapid rotation around the ball when holding [O]
    int ballOrbitDistance = 0;        // 0 .. 15 units clearance (0 = directly touching ball surface without moving it)
    bool playerBlockToggleMode = false; // Player Block [L] activation mode: false = Hold, true = Toggle
    bool fakeTypingIndicator = false; // Fake Typing Indicator: displays typing speech bubble (...) over player disc while playing
    bool typingSpammerEnabled = false; // Rapid Typing Bubble Strobe/Spam: flashes typing indicator on & off rapidly
    int typingSpamSpeedMs = 100;      // 5 .. 500 ms strobe interval
    bool firstTouchCushionEnabled = false; // First-Touch / Trap Cushion: 1-tick recoil absorb on fast incoming passes
    bool fastFakeEnabled = true;      // Hold [P] Fast-Fake Oscillator: rapid boundary in-and-out zero-halo fake shots
    int fastFakeSpeedTicks = 2;       // 1 .. 10 ticks per oscillation stroke (1 = hyper speed, 10 = wide lunge)
    bool autoGoalEnabled = true;      // Stealth Auto-Goal [0]: 0-extrapolation kick-only auto-scorer with zero visuals
    bool assistAutoGoalEnabled = false; // Assist Autogoal: subtle 0.3-0.5s micro-turn + shot when a goal angle is reachable
    bool rsSlideChainEnabled = false; // Double Slide: pressing Slide [C] automatically chains Double Slide
    bool rsSprintSlideEnabled = false; // Sprint -> Slide: pressing Sprint [V] arms Sprint -> Instant Shot -> Guided Slide
    bool autoGoalAnyGoal = false;     // When true, Auto-Goal fires for ANY goal on the pitch (including own goal)
    int autoGoalAccuracy = 95;        // 40 .. 100 % required goal confidence to fire Auto-Goal (default 95%)
    bool autoSaveEnabled = true;      // Stealth Auto-Save [6]: 0ms superhuman reflex dive + t=0/t=1 fingertip save kick with zero visuals
    int aimLineDistance = 40;         // 20 .. 300 u gap distance from ball for live aim line to appear
    bool showLiveAimTrajectory = true;
    bool accurateAimLine = false;
    bool showBallRollTrajectory = true;
    bool splitExtrapEnabled = false;
    bool visualErrorSmoothEnabled = false;
    bool tightClockSyncEnabled = false;
    bool showGkDangerCone = true;
    bool showOtherGoalsCone = true;
    bool showDesyncGhost = false;     // Ghost Desync Visualizer: displays real server position vs predicted

    // Menu Appearance & x88 Status HUD
    bool menuLightMode = false;       // false = Dark Mode, true = Light Mode
    int menuAccentIdx = 0;            // 0:Emerald, 1:Sky, 2:Violet, 3:Amber, 4:Rose
    float menuOpacity = 0.96f;        // 0.65 .. 1.00
    float chatOpacity = 0.85f;        // 0.00 .. 1.00
    bool showX88Hud = true;           // Classic CS:GO x88 plain-text status overlay
    int x88Position = 0;              // 0:Top-Left, 1:Top-Right, 2:Bottom-Left, 3:Bottom-Right
    int chatPosition = 0;             // 0:Bottom-Left, 1:Top-Left, 2:Bottom-Right, 3:Top-Right
    bool x88ActiveOnly = false;       // false = Full list (ON/OFF), true = Active (ON) items only
    bool x88ShowHotkeys = true;       // Show [0], [F], [J] shortcut tags in x88 HUD
    bool x88ShowHeader = true;        // Show "x88 haxball | Room" header bar
    bool x88ShowValues = true;        // Show inline slider values like (95%), (15 ms), (+3 Ticks)
    bool x88AlwaysShowValues = false; // Show slider values even when toggle is OFF
    // Bitmask of enabled x88 HUD items (matches CockpitMenu::X88Item enum order 0..30)
    static constexpr uint64_t kDefaultX88Mask =
        (1ULL << 0)  | (1ULL << 1)  | (1ULL << 2)  | (1ULL << 3)  | (1ULL << 4)  |
        (1ULL << 5)  | (1ULL << 6)  | (1ULL << 7)  | (1ULL << 8)  | (1ULL << 10) |
        (1ULL << 11) | (1ULL << 12) | (1ULL << 13) | (1ULL << 14) | (1ULL << 15) |
        (1ULL << 16) | (1ULL << 20) | (1ULL << 21) | (1ULL << 24) | (1ULL << 25);
    uint64_t x88ItemMask = kDefaultX88Mask;
    float x88Opacity = 0.92f;         // 0.30 .. 1.00
    float x88Scale = 1.00f;           // 0.70 .. 1.60 (text size multiplier for x88 HUD)

    // Keybinds (SDL_Keycode; 0 = Unbound)
    // Movement & Core
    int keyMoveUp = SDLK_w;
    int keyMoveUpAlt = 0;
    int keyMoveDown = SDLK_s;
    int keyMoveDownAlt = 0;
    int keyMoveLeft = SDLK_a;
    int keyMoveLeftAlt = 0;
    int keyMoveRight = SDLK_d;
    int keyMoveRightAlt = 0;
    int keyKick = SDLK_SPACE;
    int keyKickAlt1 = SDLK_x;
    int keyKickAlt2 = SDLK_LSHIFT;
    int keyKickAlt3 = SDLK_LCTRL;
    int keyChat = SDLK_RETURN;
    int keyChatAlt = SDLK_t;
    int keyLobby = SDLK_TAB;

    // Assist Toggles
    int keyAutoGoal = SDLK_0;
    int keyAnyGoal = SDLK_1;
    int keyAntiOpMode = SDLK_2;
    int keyAntiFakeShot = SDLK_3;
    int keyFirstTouchSoft = SDLK_4;
    int keyExtendFake = SDLK_5;
    int keyAutoSave = SDLK_6;
    int keySmartGk = SDLK_7;
    int keyPenaltyGk = SDLK_8;
    int keyFakeToggle = SDLK_f;
    int keyFakeTyping = SDLK_j;
    int keyTypingSpam = SDLK_u;

    // Hold Tech & Macros
    int keyFastFake = SDLK_p;
    int keyFastFakeAlt = SDLK_9;
    int keyRealShot = SDLK_n;
    int keyAutoShake = SDLK_b;
    int keyBallOrbit = SDLK_o;
    int keyAvatarSpam = SDLK_i;       // Moon Orbit Direction flip
    int keySlowMove = SDLK_m;
    int keyAxisAlign = SDLK_y;
    int keyPlayerBlock = SDLK_l;
    int keyAutoCorner = SDLK_g;
    int keySlide = SDLK_c;
    int keySprint = SDLK_v;
    int keySprintAlt = SDLK_e;
    int keyDribbleToggle = SDLK_k;    // Insta-Rejoin

    // Camera, Network & UI
    int keyMenuToggle = SDLK_INSERT;
    int keyTabNetwork = SDLK_F1;
    int keyTabAssist = SDLK_F2;
    int keyTabCamera = SDLK_F3;
    int keyFieldRotation = SDLK_r;
    int keyExtrapDown = SDLK_COMMA;
    int keyExtrapDownAlt = SDLK_LEFTBRACKET;
    int keyExtrapUp = SDLK_PERIOD;
    int keyExtrapUpAlt = SDLK_RIGHTBRACKET;
    int keyZoomIn = SDLK_EQUALS;
    int keyZoomOut = SDLK_MINUS;
    int keyTeamColors = SDLK_F4;
    int keyPlayerIds = SDLK_F5;
    int keyAvatars = SDLK_F6;
    int keyLocalHalo = SDLK_F7;
    int keyNetGraph = SDLK_F8;
    int keyInvisWalls = SDLK_F9;
    int keyX88Up = SDLK_UP;
    int keyX88Down = SDLK_DOWN;
    int keyX88Left = SDLK_LEFT;
    int keyX88Right = SDLK_RIGHT;

    static inline SDL_Keycode resolveKeycode(const SDL_Keysym& ks) {
        SDL_Keycode sym = ks.sym;
        // On Windows with non-US keyboard layouts (Russian, Turkish, Arabic, Greek, etc.),
        // physical letter/punctuation keys produce Unicode sym > 127 instead of ASCII 'a'..'z'.
        // Fall back to the physical US-QWERTY keycode via scancode so hotkeys & WASD always work!
        if ((sym & SDLK_SCANCODE_MASK) == 0 && sym > 127) {
            SDL_Scancode sc = ks.scancode;
            if (sc >= SDL_SCANCODE_A && sc <= SDL_SCANCODE_Z) {
                return static_cast<SDL_Keycode>(SDLK_a + (sc - SDL_SCANCODE_A));
            }
            if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_9) {
                return static_cast<SDL_Keycode>(SDLK_1 + (sc - SDL_SCANCODE_1));
            }
            switch (sc) {
                case SDL_SCANCODE_0:            return SDLK_0;
                case SDL_SCANCODE_MINUS:        return SDLK_MINUS;
                case SDL_SCANCODE_EQUALS:       return SDLK_EQUALS;
                case SDL_SCANCODE_LEFTBRACKET:  return SDLK_LEFTBRACKET;
                case SDL_SCANCODE_RIGHTBRACKET: return SDLK_RIGHTBRACKET;
                case SDL_SCANCODE_COMMA:        return SDLK_COMMA;
                case SDL_SCANCODE_PERIOD:       return SDLK_PERIOD;
                case SDL_SCANCODE_SLASH:        return SDLK_SLASH;
                case SDL_SCANCODE_SEMICOLON:    return SDLK_SEMICOLON;
                case SDL_SCANCODE_APOSTROPHE:   return SDLK_QUOTE;
                case SDL_SCANCODE_GRAVE:        return SDLK_BACKQUOTE;
                default: break;
            }
        }
        return sym;
    }

    static inline SDL_Scancode usFallbackScancode(SDL_Keycode sym) {
        if (sym >= SDLK_a && sym <= SDLK_z) {
            return static_cast<SDL_Scancode>(SDL_SCANCODE_A + (sym - SDLK_a));
        }
        if (sym >= SDLK_1 && sym <= SDLK_9) {
            return static_cast<SDL_Scancode>(SDL_SCANCODE_1 + (sym - SDLK_1));
        }
        switch (sym) {
            case SDLK_0:            return SDL_SCANCODE_0;
            case SDLK_MINUS:        return SDL_SCANCODE_MINUS;
            case SDLK_EQUALS:       return SDL_SCANCODE_EQUALS;
            case SDLK_LEFTBRACKET:  return SDL_SCANCODE_LEFTBRACKET;
            case SDLK_RIGHTBRACKET: return SDL_SCANCODE_RIGHTBRACKET;
            case SDLK_COMMA:        return SDL_SCANCODE_COMMA;
            case SDLK_PERIOD:       return SDL_SCANCODE_PERIOD;
            case SDLK_SLASH:        return SDL_SCANCODE_SLASH;
            case SDLK_SEMICOLON:    return SDL_SCANCODE_SEMICOLON;
            case SDLK_QUOTE:        return SDL_SCANCODE_APOSTROPHE;
            case SDLK_BACKQUOTE:    return SDL_SCANCODE_GRAVE;
            default:                return SDL_SCANCODE_UNKNOWN;
        }
    }

    static inline bool keyMatches(SDL_Keycode sym, int bind) {
        return bind != 0 && sym == static_cast<SDL_Keycode>(bind);
    }

    static inline bool keyMatchesAny(SDL_Keycode sym, int b1, int b2 = 0, int b3 = 0, int b4 = 0) {
        return keyMatches(sym, b1) || keyMatches(sym, b2) || keyMatches(sym, b3) || keyMatches(sym, b4);
    }

    static std::string keyLabel(int keycode) {
        if (keycode == 0) return "";
        switch (keycode) {
            case SDLK_SPACE:        return "Space";
            case SDLK_RETURN:       return "Enter";
            case SDLK_KP_ENTER:     return "NumEnt";
            case SDLK_TAB:          return "Tab";
            case SDLK_ESCAPE:       return "Esc";
            case SDLK_BACKSPACE:    return "Bksp";
            case SDLK_DELETE:       return "Del";
            case SDLK_INSERT:       return "Ins";
            case SDLK_LSHIFT:       return "LShift";
            case SDLK_RSHIFT:       return "RShift";
            case SDLK_LCTRL:        return "LCtrl";
            case SDLK_RCTRL:        return "RCtrl";
            case SDLK_LALT:         return "LAlt";
            case SDLK_RALT:         return "RAlt";
            case SDLK_UP:           return "Up";
            case SDLK_DOWN:         return "Down";
            case SDLK_LEFT:         return "Left";
            case SDLK_RIGHT:        return "Right";
            case SDLK_PAGEUP:       return "PgUp";
            case SDLK_PAGEDOWN:     return "PgDn";
            case SDLK_HOME:         return "Home";
            case SDLK_END:          return "End";
            case SDLK_CAPSLOCK:     return "Caps";
            case SDLK_COMMA:        return ",";
            case SDLK_PERIOD:       return ".";
            case SDLK_SLASH:        return "/";
            case SDLK_SEMICOLON:    return ";";
            case SDLK_QUOTE:        return "'";
            case SDLK_LEFTBRACKET:  return "[";
            case SDLK_RIGHTBRACKET: return "]";
            case SDLK_BACKSLASH:    return "\\";
            case SDLK_MINUS:        return "-";
            case SDLK_EQUALS:       return "=";
            case SDLK_BACKQUOTE:    return "`";
            default: break;
        }
        const char* name = SDL_GetKeyName(static_cast<SDL_Keycode>(keycode));
        if (!name || name[0] == '\0') return "?";
        std::string s(name);
        if (s.rfind("Keypad ", 0) == 0) s = "Num" + s.substr(7);
        return s;
    }

    void resetAllKeybinds() {
        keyMoveUp = SDLK_w; keyMoveUpAlt = 0;
        keyMoveDown = SDLK_s; keyMoveDownAlt = 0;
        keyMoveLeft = SDLK_a; keyMoveLeftAlt = 0;
        keyMoveRight = SDLK_d; keyMoveRightAlt = 0;
        keyKick = SDLK_SPACE; keyKickAlt1 = SDLK_x; keyKickAlt2 = SDLK_LSHIFT; keyKickAlt3 = SDLK_LCTRL;
        keyChat = SDLK_RETURN; keyChatAlt = SDLK_t;
        keyLobby = SDLK_TAB;
        keyAutoGoal = SDLK_0;
        keyAnyGoal = SDLK_1;
        keyAntiOpMode = SDLK_2;
        keyAntiFakeShot = SDLK_3;
        keyFirstTouchSoft = SDLK_4;
        keyExtendFake = SDLK_5;
        keyAutoSave = SDLK_6;
        keySmartGk = SDLK_7;
        keyPenaltyGk = SDLK_8;
        keyFakeToggle = SDLK_f;
        keyFakeTyping = SDLK_j;
        keyTypingSpam = SDLK_u;
        keyFastFake = SDLK_p; keyFastFakeAlt = SDLK_9;
        keyRealShot = SDLK_n;
        keyAutoShake = SDLK_b;
        keyBallOrbit = SDLK_o;
        keyAvatarSpam = SDLK_i;
        keySlowMove = SDLK_m;
        keyAxisAlign = SDLK_y;
        keyPlayerBlock = SDLK_l;
        keyAutoCorner = SDLK_g;
        keySlide = SDLK_c;
        keySprint = SDLK_v; keySprintAlt = SDLK_e;
        keyDribbleToggle = SDLK_k;
        keyMenuToggle = SDLK_INSERT;
        keyTabNetwork = SDLK_F1;
        keyTabAssist = SDLK_F2;
        keyTabCamera = SDLK_F3;
        keyFieldRotation = SDLK_r;
        keyExtrapDown = SDLK_COMMA; keyExtrapDownAlt = SDLK_LEFTBRACKET;
        keyExtrapUp = SDLK_PERIOD; keyExtrapUpAlt = SDLK_RIGHTBRACKET;
        keyZoomIn = SDLK_EQUALS;
        keyZoomOut = SDLK_MINUS;
        keyTeamColors = SDLK_F4;
        keyPlayerIds = SDLK_F5;
        keyAvatars = SDLK_F6;
        keyLocalHalo = SDLK_F7;
        keyNetGraph = SDLK_F8;
        keyInvisWalls = SDLK_F9;
        keyX88Up = SDLK_UP;
        keyX88Down = SDLK_DOWN;
        keyX88Left = SDLK_LEFT;
        keyX88Right = SDLK_RIGHT;
    }

    // Visuals & Graphics
    bool vsync = false;
    int fpsCap = 240;                 // 60, 120, 144, 240, 500 (uncapped)
    int ballTrailStyle = 1;           // 0: Off, 1: Auto-Team, 2: Neon Comet, 3: Fire Speed, 4: Pure White, 5: Rainbow Ghost
    int pitchTheme = 0;               // 0: Auto, 1: Checkered Grass, 2: Ice Hockey, 3: Midnight Neon, 4: Street Futsal, 5: Royal Gold
    int pitchPattern = 0;             // 0: Stripes, 1: Checker, 2: Grid, 3: Grid+, 4: Dots, 5: Solid
    float pitchGridSize = 75.0f;      // 32 .. 160 world units
    float pitchGridOpacity = 0.22f;   // 0.00 .. 0.85
    bool pitchShowThirds = false;
    bool pitchShowCrosshair = false;
    bool pitchCustomColors = false;
    uint32_t pitchBaseColor = 0x718C5A;
    uint32_t pitchAltColor = 0x698253;
    uint32_t pitchLineColor = 0xC7E6BD;
    bool avatarAnimEnabled = false;
    int avatarAnimPreset = 0;         // 0:Clock, 1:Clock12, 2:Smile, 3:Moon, 4:Hearts, 5:RGB, 6:Custom
    int avatarAnimIntervalMs = 1500;  // 200 .. 10000 ms
    bool avatarAnimPingPong = false;

    // Sound
    float masterVolume = 0.8f;
    bool soundKick = true;
    bool soundGoal = true;
    bool soundChat = true;

    static AppConfig& get() {
        static AppConfig instance;
        return instance;
    }

    void ensureDefaultAuthKey() {
        if (authProfiles.empty()) {
            AuthSigner signer;
            AuthProfile p;
            p.id = "auth_main";
            p.label = "Main Profile";
            p.key = signer.getAuthKeyString();
            authProfiles.push_back(p);
            activeAuthId = p.id;
            save();
        } else {
            bool found = false;
            for (const auto& p : authProfiles) {
                if (p.id == activeAuthId) {
                    found = true;
                    break;
                }
            }
            if (!found && !authProfiles.empty()) {
                activeAuthId = authProfiles[0].id;
                save();
            }
        }
    }

    std::string getActiveAuthKey() const {
        for (const auto& p : authProfiles) {
            if (p.id == activeAuthId) return p.key;
        }
        if (!authProfiles.empty()) return authProfiles[0].key;
        return "";
    }

    std::string getActiveAuthLabel() const {
        for (const auto& p : authProfiles) {
            if (p.id == activeAuthId) return p.label;
        }
        if (!authProfiles.empty()) return authProfiles[0].label;
        return "Unknown";
    }

    bool addAuthKey(const std::string& label, const std::string& keyStr) {
        // Validate key format and cryptographic parsing
        AuthSigner testSigner;
        if (!testSigner.loadFromKey(keyStr)) {
            return false;
        }

        AuthProfile p;
        p.id = "auth_" + std::to_string(std::chrono::system_clock::now().time_since_epoch().count());
        p.label = label.empty() ? ("Profile #" + std::to_string(authProfiles.size() + 1)) : label;
        p.key = keyStr;
        authProfiles.push_back(p);
        save();
        return true;
    }

    bool generateNewAuthKey(const std::string& label) {
        AuthSigner signer;
        AuthProfile p;
        p.id = "auth_" + std::to_string(std::chrono::system_clock::now().time_since_epoch().count());
        p.label = label.empty() ? ("Key #" + std::to_string(authProfiles.size() + 1)) : label;
        p.key = signer.getAuthKeyString();
        authProfiles.push_back(p);
        save();
        return true;
    }

    bool deleteAuthKey(const std::string& id) {
        if (authProfiles.size() <= 1) return false;
        auto it = std::remove_if(authProfiles.begin(), authProfiles.end(), [&](const AuthProfile& p) {
            return p.id == id;
        });
        if (it != authProfiles.end()) {
            authProfiles.erase(it, authProfiles.end());
            if (activeAuthId == id) {
                activeAuthId = authProfiles[0].id;
            }
            save();
            return true;
        }
        return false;
    }

    void setActiveAuth(const std::string& id) {
        for (const auto& p : authProfiles) {
            if (p.id == id) {
                activeAuthId = id;
                save();
                return;
            }
        }
    }

    bool load(const std::string& filePath = "haxball_config.json") {
        std::ifstream file(filePath);
        if (!file.is_open()) {
            ensureDefaultAuthKey();
            save(filePath);
            return false;
        }

        try {
            nlohmann::json j;
            file >> j;

            if (j.contains("playerName") && j["playerName"].is_string())
                playerName = j["playerName"].get<std::string>();
            if (j.contains("playerAvatar") && j["playerAvatar"].is_string())
                playerAvatar = j["playerAvatar"].get<std::string>();
            if (j.contains("playerFlag") && j["playerFlag"].is_string())
                playerFlag = j["playerFlag"].get<std::string>();
            if (j.contains("directRoomId") && j["directRoomId"].is_string())
                directRoomId = j["directRoomId"].get<std::string>();
            if (j.contains("directPassword") && j["directPassword"].is_string())
                directPassword = j["directPassword"].get<std::string>();
            if (j.contains("cfClearance") && j["cfClearance"].is_string())
                cfClearance = j["cfClearance"].get<std::string>();
            if (j.contains("activeAuthId") && j["activeAuthId"].is_string())
                activeAuthId = j["activeAuthId"].get<std::string>();

            if (j.contains("authProfiles") && j["authProfiles"].is_array()) {
                authProfiles.clear();
                for (const auto& item : j["authProfiles"]) {
                    if (item.contains("id") && item.contains("label") && item.contains("key")) {
                        AuthProfile p;
                        p.id = item["id"].get<std::string>();
                        p.label = item["label"].get<std::string>();
                        p.key = item["key"].get<std::string>();
                        authProfiles.push_back(p);
                    }
                }
            }

            if (j.contains("settings") && j["settings"].is_object()) {
                const auto& s = j["settings"];
                if (s.contains("extrapolationMs")) extrapolationMs = s["extrapolationMs"].get<int>();
                if (s.contains("handicapMs")) handicapMs = s["handicapMs"].get<int>();
                if (s.contains("antiFakeShot")) antiFakeShot = s["antiFakeShot"].get<bool>();
                if (s.contains("antiOpMode")) antiOpMode = s["antiOpMode"].get<bool>();
                if (s.contains("autoFakeShot")) autoFakeShot = s["autoFakeShot"].get<bool>();
                if (s.contains("fakeShotExtendEnabled")) fakeShotExtendEnabled = s["fakeShotExtendEnabled"].get<bool>();
                if (s.contains("fakeShotExtendTicks")) fakeShotExtendTicks = std::clamp(s["fakeShotExtendTicks"].get<int>(), 0, 15);
                if (s.contains("socdLastInputPriority")) socdLastInputPriority = s["socdLastInputPriority"].get<bool>();
                if (s.contains("socdDelayTicks")) socdDelayTicks = s["socdDelayTicks"].get<int>();
                if (s.contains("fakeShotIntervalMs")) fakeShotIntervalMs = s["fakeShotIntervalMs"].get<int>();
                if (s.contains("realShotIntervalMs")) realShotIntervalMs = s["realShotIntervalMs"].get<int>();
                if (s.contains("slowSpeedPercent")) slowSpeedPercent = s["slowSpeedPercent"].get<int>();
                if (s.contains("autoShakeEnabled")) autoShakeEnabled = s["autoShakeEnabled"].get<bool>();
                if (s.contains("autoShakeFrequencyTicks")) autoShakeFrequencyTicks = s["autoShakeFrequencyTicks"].get<int>();
                if (s.contains("ballOrbitEnabled")) ballOrbitEnabled = s["ballOrbitEnabled"].get<bool>();
                if (s.contains("ballOrbitDistance")) ballOrbitDistance = s["ballOrbitDistance"].get<int>();
                if (s.contains("playerBlockToggleMode")) playerBlockToggleMode = s["playerBlockToggleMode"].get<bool>();
                if (s.contains("fakeTypingIndicator")) fakeTypingIndicator = s["fakeTypingIndicator"].get<bool>();
                if (s.contains("typingSpammerEnabled")) typingSpammerEnabled = s["typingSpammerEnabled"].get<bool>();
                if (s.contains("typingSpamSpeedMs")) typingSpamSpeedMs = s["typingSpamSpeedMs"].get<int>();
                if (s.contains("firstTouchCushionEnabled")) firstTouchCushionEnabled = s["firstTouchCushionEnabled"].get<bool>();
                if (s.contains("fastFakeEnabled")) fastFakeEnabled = s["fastFakeEnabled"].get<bool>();
                if (s.contains("fastFakeSpeedTicks")) fastFakeSpeedTicks = std::clamp(s["fastFakeSpeedTicks"].get<int>(), 1, 10);
                if (s.contains("autoGoalEnabled")) autoGoalEnabled = s["autoGoalEnabled"].get<bool>();
                if (s.contains("assistAutoGoalEnabled")) assistAutoGoalEnabled = s["assistAutoGoalEnabled"].get<bool>();
                if (s.contains("rsSlideChainEnabled")) rsSlideChainEnabled = s["rsSlideChainEnabled"].get<bool>();
                if (s.contains("rsSprintSlideEnabled")) rsSprintSlideEnabled = s["rsSprintSlideEnabled"].get<bool>();
                if (s.contains("splitExtrapEnabled")) splitExtrapEnabled = s["splitExtrapEnabled"].get<bool>();
                if (s.contains("visualErrorSmoothEnabled")) visualErrorSmoothEnabled = s["visualErrorSmoothEnabled"].get<bool>();
                if (s.contains("tightClockSyncEnabled")) tightClockSyncEnabled = s["tightClockSyncEnabled"].get<bool>();
                if (s.contains("autoGoalAnyGoal")) autoGoalAnyGoal = s["autoGoalAnyGoal"].get<bool>();
                if (s.contains("autoGoalAccuracy")) autoGoalAccuracy = std::clamp(s["autoGoalAccuracy"].get<int>(), 40, 100);
                if (s.contains("autoSaveEnabled")) autoSaveEnabled = s["autoSaveEnabled"].get<bool>();
                if (s.contains("aimLineDistance")) aimLineDistance = std::clamp(s["aimLineDistance"].get<int>(), 20, 300);
                if (s.contains("showLiveAimTrajectory")) showLiveAimTrajectory = s["showLiveAimTrajectory"].get<bool>();
                if (s.contains("accurateAimLine")) accurateAimLine = s["accurateAimLine"].get<bool>();
                if (s.contains("showBallRollTrajectory")) showBallRollTrajectory = s["showBallRollTrajectory"].get<bool>();
                if (s.contains("showGkDangerCone")) showGkDangerCone = s["showGkDangerCone"].get<bool>();
                if (s.contains("showOtherGoalsCone")) showOtherGoalsCone = s["showOtherGoalsCone"].get<bool>();
                if (s.contains("showDesyncGhost")) showDesyncGhost = s["showDesyncGhost"].get<bool>();
                if (s.contains("menuLightMode")) menuLightMode = s["menuLightMode"].get<bool>();
                if (s.contains("menuAccentIdx")) menuAccentIdx = std::clamp(s["menuAccentIdx"].get<int>(), 0, 4);
                if (s.contains("menuOpacity")) menuOpacity = std::clamp(s["menuOpacity"].get<float>(), 0.65f, 1.0f);
                if (s.contains("chatOpacity")) chatOpacity = std::clamp(s["chatOpacity"].get<float>(), 0.0f, 1.0f);
                if (s.contains("showX88Hud")) showX88Hud = s["showX88Hud"].get<bool>();
                if (s.contains("x88Position")) x88Position = std::clamp(s["x88Position"].get<int>(), 0, 3);
                if (s.contains("chatPosition")) chatPosition = std::clamp(s["chatPosition"].get<int>(), 0, 3);
                if (s.contains("x88ActiveOnly")) x88ActiveOnly = s["x88ActiveOnly"].get<bool>();
                if (s.contains("x88ShowHotkeys")) x88ShowHotkeys = s["x88ShowHotkeys"].get<bool>();
                if (s.contains("x88ShowHeader")) x88ShowHeader = s["x88ShowHeader"].get<bool>();
                if (s.contains("x88ShowValues")) x88ShowValues = s["x88ShowValues"].get<bool>();
                if (s.contains("x88AlwaysShowValues")) x88AlwaysShowValues = s["x88AlwaysShowValues"].get<bool>();
                if (s.contains("x88ItemMask")) x88ItemMask = s["x88ItemMask"].get<uint64_t>();
                if (s.contains("x88Opacity")) x88Opacity = std::clamp(s["x88Opacity"].get<float>(), 0.30f, 1.0f);
                if (s.contains("x88Scale")) x88Scale = std::clamp(s["x88Scale"].get<float>(), 0.70f, 1.60f);
                auto loadKey = [&](const char* k, int& dst) {
                    if (s.contains(k) && s[k].is_number_integer()) dst = s[k].get<int>();
                };
                loadKey("keyMoveUp", keyMoveUp); loadKey("keyMoveUpAlt", keyMoveUpAlt);
                loadKey("keyMoveDown", keyMoveDown); loadKey("keyMoveDownAlt", keyMoveDownAlt);
                loadKey("keyMoveLeft", keyMoveLeft); loadKey("keyMoveLeftAlt", keyMoveLeftAlt);
                loadKey("keyMoveRight", keyMoveRight); loadKey("keyMoveRightAlt", keyMoveRightAlt);
                loadKey("keyKick", keyKick); loadKey("keyKickAlt1", keyKickAlt1);
                loadKey("keyKickAlt2", keyKickAlt2); loadKey("keyKickAlt3", keyKickAlt3);
                loadKey("keyChat", keyChat); loadKey("keyChatAlt", keyChatAlt);
                loadKey("keyLobby", keyLobby);
                loadKey("keyAutoGoal", keyAutoGoal); loadKey("keyAnyGoal", keyAnyGoal);
                loadKey("keyAntiOpMode", keyAntiOpMode); loadKey("keyAntiFakeShot", keyAntiFakeShot);
                loadKey("keyFirstTouchSoft", keyFirstTouchSoft); loadKey("keyExtendFake", keyExtendFake);
                loadKey("keyAutoSave", keyAutoSave); loadKey("keySmartGk", keySmartGk);
                loadKey("keyPenaltyGk", keyPenaltyGk); loadKey("keyFakeToggle", keyFakeToggle);
                loadKey("keyFakeTyping", keyFakeTyping); loadKey("keyTypingSpam", keyTypingSpam);
                loadKey("keyFastFake", keyFastFake); loadKey("keyFastFakeAlt", keyFastFakeAlt);
                loadKey("keyRealShot", keyRealShot); loadKey("keyAutoShake", keyAutoShake);
                loadKey("keyBallOrbit", keyBallOrbit); loadKey("keyAvatarSpam", keyAvatarSpam);
                loadKey("keySlowMove", keySlowMove); loadKey("keyAxisAlign", keyAxisAlign);
                loadKey("keyPlayerBlock", keyPlayerBlock); loadKey("keyAutoCorner", keyAutoCorner);
                loadKey("keySlide", keySlide); loadKey("keySprint", keySprint);
                loadKey("keySprintAlt", keySprintAlt); loadKey("keyDribbleToggle", keyDribbleToggle);
                loadKey("keyMenuToggle", keyMenuToggle); loadKey("keyTabNetwork", keyTabNetwork);
                loadKey("keyTabAssist", keyTabAssist); loadKey("keyTabCamera", keyTabCamera);
                loadKey("keyFieldRotation", keyFieldRotation);
                loadKey("keyExtrapDown", keyExtrapDown); loadKey("keyExtrapDownAlt", keyExtrapDownAlt);
                loadKey("keyExtrapUp", keyExtrapUp); loadKey("keyExtrapUpAlt", keyExtrapUpAlt);
                loadKey("keyZoomIn", keyZoomIn); loadKey("keyZoomOut", keyZoomOut);
                loadKey("keyTeamColors", keyTeamColors); loadKey("keyPlayerIds", keyPlayerIds);
                loadKey("keyAvatars", keyAvatars); loadKey("keyLocalHalo", keyLocalHalo);
                loadKey("keyNetGraph", keyNetGraph); loadKey("keyInvisWalls", keyInvisWalls);
                loadKey("keyX88Up", keyX88Up); loadKey("keyX88Down", keyX88Down);
                loadKey("keyX88Left", keyX88Left); loadKey("keyX88Right", keyX88Right);
                if (s.contains("vsync")) vsync = s["vsync"].get<bool>();
                if (s.contains("fpsCap")) fpsCap = s["fpsCap"].get<int>();
                if (s.contains("ballTrailStyle")) ballTrailStyle = s["ballTrailStyle"].get<int>();
                if (s.contains("pitchTheme")) pitchTheme = s["pitchTheme"].get<int>();
                if (s.contains("pitchPattern")) pitchPattern = std::clamp(s["pitchPattern"].get<int>(), 0, 5);
                if (s.contains("pitchGridSize")) pitchGridSize = std::clamp(s["pitchGridSize"].get<float>(), 32.0f, 160.0f);
                if (s.contains("pitchGridOpacity")) pitchGridOpacity = std::clamp(s["pitchGridOpacity"].get<float>(), 0.0f, 0.85f);
                if (s.contains("pitchShowThirds")) pitchShowThirds = s["pitchShowThirds"].get<bool>();
                if (s.contains("pitchShowCrosshair")) pitchShowCrosshair = s["pitchShowCrosshair"].get<bool>();
                if (s.contains("pitchCustomColors")) pitchCustomColors = s["pitchCustomColors"].get<bool>();
                if (s.contains("pitchBaseColor")) pitchBaseColor = s["pitchBaseColor"].get<uint32_t>();
                if (s.contains("pitchAltColor")) pitchAltColor = s["pitchAltColor"].get<uint32_t>();
                if (s.contains("pitchLineColor")) pitchLineColor = s["pitchLineColor"].get<uint32_t>();
                if (s.contains("avatarAnimEnabled")) avatarAnimEnabled = s["avatarAnimEnabled"].get<bool>();
                if (s.contains("avatarAnimPreset")) avatarAnimPreset = std::clamp(s["avatarAnimPreset"].get<int>(), 0, 15);
                if (s.contains("avatarAnimIntervalMs")) avatarAnimIntervalMs = std::clamp(s["avatarAnimIntervalMs"].get<int>(), 100, 10000);
                if (s.contains("avatarAnimPingPong")) avatarAnimPingPong = s["avatarAnimPingPong"].get<bool>();
                if (s.contains("masterVolume")) masterVolume = s["masterVolume"].get<float>();
                if (s.contains("soundKick")) soundKick = s["soundKick"].get<bool>();
                if (s.contains("soundGoal")) soundGoal = s["soundGoal"].get<bool>();
                if (s.contains("soundChat")) soundChat = s["soundChat"].get<bool>();
            }

            ensureDefaultAuthKey();
            return true;
        } catch (const std::exception& e) {
            std::cerr << "[AppConfig] Error parsing config file: " << e.what() << std::endl;
            ensureDefaultAuthKey();
            save(filePath);
            return false;
        }
    }

    bool save(const std::string& filePath = "haxball_config.json") const {
        try {
            nlohmann::json j;
            j["playerName"] = playerName;
            j["playerAvatar"] = playerAvatar;
            j["playerFlag"] = playerFlag;
            j["directRoomId"] = directRoomId;
            j["directPassword"] = directPassword;
            j["cfClearance"] = cfClearance;
            j["activeAuthId"] = activeAuthId;

            nlohmann::json profilesArr = nlohmann::json::array();
            for (const auto& p : authProfiles) {
                profilesArr.push_back({
                    {"id", p.id},
                    {"label", p.label},
                    {"key", p.key}
                });
            }
            j["authProfiles"] = profilesArr;

            nlohmann::json s;
            s["extrapolationMs"] = extrapolationMs;
            s["handicapMs"] = handicapMs;
            s["antiFakeShot"] = antiFakeShot;
            s["antiOpMode"] = antiOpMode;
            s["autoFakeShot"] = autoFakeShot;
            s["fakeShotExtendEnabled"] = fakeShotExtendEnabled;
            s["fakeShotExtendTicks"] = fakeShotExtendTicks;
            s["socdLastInputPriority"] = socdLastInputPriority;
            s["socdDelayTicks"] = socdDelayTicks;
            s["fakeShotIntervalMs"] = fakeShotIntervalMs;
            s["realShotIntervalMs"] = realShotIntervalMs;
            s["slowSpeedPercent"] = slowSpeedPercent;
            s["autoShakeEnabled"] = autoShakeEnabled;
            s["autoShakeFrequencyTicks"] = autoShakeFrequencyTicks;
            s["ballOrbitEnabled"] = ballOrbitEnabled;
            s["ballOrbitDistance"] = ballOrbitDistance;
            s["playerBlockToggleMode"] = playerBlockToggleMode;
            s["fakeTypingIndicator"] = fakeTypingIndicator;
            s["typingSpammerEnabled"] = typingSpammerEnabled;
            s["typingSpamSpeedMs"] = typingSpamSpeedMs;
            s["firstTouchCushionEnabled"] = firstTouchCushionEnabled;
            s["fastFakeEnabled"] = fastFakeEnabled;
            s["fastFakeSpeedTicks"] = fastFakeSpeedTicks;
            s["autoGoalEnabled"] = autoGoalEnabled;
            s["assistAutoGoalEnabled"] = assistAutoGoalEnabled;
            s["rsSlideChainEnabled"] = rsSlideChainEnabled;
            s["rsSprintSlideEnabled"] = rsSprintSlideEnabled;
            s["splitExtrapEnabled"] = splitExtrapEnabled;
            s["visualErrorSmoothEnabled"] = visualErrorSmoothEnabled;
            s["tightClockSyncEnabled"] = tightClockSyncEnabled;
            s["autoGoalAnyGoal"] = autoGoalAnyGoal;
            s["autoGoalAccuracy"] = autoGoalAccuracy;
            s["autoSaveEnabled"] = autoSaveEnabled;
            s["aimLineDistance"] = aimLineDistance;
            s["showLiveAimTrajectory"] = showLiveAimTrajectory;
            s["accurateAimLine"] = accurateAimLine;
            s["showBallRollTrajectory"] = showBallRollTrajectory;
            s["showGkDangerCone"] = showGkDangerCone;
            s["showOtherGoalsCone"] = showOtherGoalsCone;
            s["showDesyncGhost"] = showDesyncGhost;
            s["menuLightMode"] = menuLightMode;
            s["menuAccentIdx"] = menuAccentIdx;
            s["menuOpacity"] = menuOpacity;
            s["chatOpacity"] = chatOpacity;
            s["showX88Hud"] = showX88Hud;
            s["x88Position"] = x88Position;
            s["chatPosition"] = chatPosition;
            s["x88ActiveOnly"] = x88ActiveOnly;
            s["x88ShowHotkeys"] = x88ShowHotkeys;
            s["x88ShowHeader"] = x88ShowHeader;
            s["x88ShowValues"] = x88ShowValues;
            s["x88AlwaysShowValues"] = x88AlwaysShowValues;
            s["x88ItemMask"] = x88ItemMask;
            s["x88Opacity"] = x88Opacity;
            s["x88Scale"] = x88Scale;
            s["keyMoveUp"] = keyMoveUp; s["keyMoveUpAlt"] = keyMoveUpAlt;
            s["keyMoveDown"] = keyMoveDown; s["keyMoveDownAlt"] = keyMoveDownAlt;
            s["keyMoveLeft"] = keyMoveLeft; s["keyMoveLeftAlt"] = keyMoveLeftAlt;
            s["keyMoveRight"] = keyMoveRight; s["keyMoveRightAlt"] = keyMoveRightAlt;
            s["keyKick"] = keyKick; s["keyKickAlt1"] = keyKickAlt1;
            s["keyKickAlt2"] = keyKickAlt2; s["keyKickAlt3"] = keyKickAlt3;
            s["keyChat"] = keyChat; s["keyChatAlt"] = keyChatAlt;
            s["keyLobby"] = keyLobby;
            s["keyAutoGoal"] = keyAutoGoal; s["keyAnyGoal"] = keyAnyGoal;
            s["keyAntiOpMode"] = keyAntiOpMode; s["keyAntiFakeShot"] = keyAntiFakeShot;
            s["keyFirstTouchSoft"] = keyFirstTouchSoft; s["keyExtendFake"] = keyExtendFake;
            s["keyAutoSave"] = keyAutoSave; s["keySmartGk"] = keySmartGk;
            s["keyPenaltyGk"] = keyPenaltyGk; s["keyFakeToggle"] = keyFakeToggle;
            s["keyFakeTyping"] = keyFakeTyping; s["keyTypingSpam"] = keyTypingSpam;
            s["keyFastFake"] = keyFastFake; s["keyFastFakeAlt"] = keyFastFakeAlt;
            s["keyRealShot"] = keyRealShot; s["keyAutoShake"] = keyAutoShake;
            s["keyBallOrbit"] = keyBallOrbit; s["keyAvatarSpam"] = keyAvatarSpam;
            s["keySlowMove"] = keySlowMove; s["keyAxisAlign"] = keyAxisAlign;
            s["keyPlayerBlock"] = keyPlayerBlock; s["keyAutoCorner"] = keyAutoCorner;
            s["keySlide"] = keySlide; s["keySprint"] = keySprint;
            s["keySprintAlt"] = keySprintAlt; s["keyDribbleToggle"] = keyDribbleToggle;
            s["keyMenuToggle"] = keyMenuToggle; s["keyTabNetwork"] = keyTabNetwork;
            s["keyTabAssist"] = keyTabAssist; s["keyTabCamera"] = keyTabCamera;
            s["keyFieldRotation"] = keyFieldRotation;
            s["keyExtrapDown"] = keyExtrapDown; s["keyExtrapDownAlt"] = keyExtrapDownAlt;
            s["keyExtrapUp"] = keyExtrapUp; s["keyExtrapUpAlt"] = keyExtrapUpAlt;
            s["keyZoomIn"] = keyZoomIn; s["keyZoomOut"] = keyZoomOut;
            s["keyTeamColors"] = keyTeamColors; s["keyPlayerIds"] = keyPlayerIds;
            s["keyAvatars"] = keyAvatars; s["keyLocalHalo"] = keyLocalHalo;
            s["keyNetGraph"] = keyNetGraph; s["keyInvisWalls"] = keyInvisWalls;
            s["keyX88Up"] = keyX88Up; s["keyX88Down"] = keyX88Down;
            s["keyX88Left"] = keyX88Left; s["keyX88Right"] = keyX88Right;
            s["vsync"] = vsync;
            s["fpsCap"] = fpsCap;
            s["ballTrailStyle"] = ballTrailStyle;
            s["pitchTheme"] = pitchTheme;
            s["pitchPattern"] = pitchPattern;
            s["pitchGridSize"] = pitchGridSize;
            s["pitchGridOpacity"] = pitchGridOpacity;
            s["pitchShowThirds"] = pitchShowThirds;
            s["pitchShowCrosshair"] = pitchShowCrosshair;
            s["pitchCustomColors"] = pitchCustomColors;
            s["pitchBaseColor"] = pitchBaseColor;
            s["pitchAltColor"] = pitchAltColor;
            s["pitchLineColor"] = pitchLineColor;
            s["avatarAnimEnabled"] = avatarAnimEnabled;
            s["avatarAnimPreset"] = avatarAnimPreset;
            s["avatarAnimIntervalMs"] = avatarAnimIntervalMs;
            s["avatarAnimPingPong"] = avatarAnimPingPong;
            s["masterVolume"] = masterVolume;
            s["soundKick"] = soundKick;
            s["soundGoal"] = soundGoal;
            s["soundChat"] = soundChat;
            j["settings"] = s;

            std::ofstream file(filePath);
            if (!file.is_open()) return false;
            file << j.dump(4);
            return true;
        } catch (const std::exception& e) {
            std::cerr << "[AppConfig] Error saving config file: " << e.what() << std::endl;
            return false;
        }
    }
};

} // namespace haxball

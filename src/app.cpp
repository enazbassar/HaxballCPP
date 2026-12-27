#include "app.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <chrono>
#include <thread>
#include <random>
#include <csignal>
#include <atomic>
#ifdef _WIN32
#include <windows.h>
#include <mmsystem.h>
#endif

namespace {
std::atomic<bool> gSignalQuit{false};
void handleQuitSignal(int) {
    gSignalQuit.store(true, std::memory_order_relaxed);
}

std::shared_ptr<haxball::Stadium> loadLdcRealSoccerStadium() {
    const std::string hbsAscii = "assets/ldc_real_soccer.hbs";
    const std::string liveHbs = "LDC-Real-Soccer-live.hbs";
    const std::string hbsFile = "LDC-Real-Soccer-\xCA\x9C\xE1\xB4\x80x\xE1\xB4\x8D\xE1\xB4\x8F\xE1\xB4\x85s.\xE1\xB4\x84\xE1\xB4\x8F\xE1\xB4\x8D_6a6399b7c92aa.hbs";
    std::vector<std::string> candidates = {
        hbsAscii, "../" + hbsAscii,
        liveHbs, "../" + liveHbs,
        hbsFile, "../" + hbsFile
    };
    if (char* basePath = SDL_GetBasePath()) {
        std::string bp(basePath);
        SDL_free(basePath);
        candidates.push_back(bp + hbsAscii);
        candidates.push_back(bp + "../" + hbsAscii);
        candidates.push_back(bp + liveHbs);
        candidates.push_back(bp + "../" + liveHbs);
        candidates.push_back(bp + hbsFile);
        candidates.push_back(bp + "../" + hbsFile);
    }
    for (const auto& p : candidates) {
        if (auto st = haxball::Stadium::loadFromHbsFile(p)) {
            return st;
        }
    }
    return haxball::Stadium::createBig();
}
} // namespace

namespace haxball {

uint32_t App::resolveSOCD(uint32_t rawMask) {
    const auto& cfg = AppConfig::get();
    if (!cfg.socdLastInputPriority) {
        return rawMask;
    }

    uint32_t resolved = rawMask;

    // 1. Vertical Axis: Up (1) vs Down (2)
    bool upHeld = (rawMask & 1u) != 0;
    bool downHeld = (rawMask & 2u) != 0;
    if (upHeld && downHeld) {
        // Both held simultaneously: Last-Input Priority wins
        if (pressTimeUp > pressTimeDown) {
            resolved &= ~2u; // Up was pressed later -> cancel Down
        } else if (pressTimeDown > pressTimeUp) {
            resolved &= ~1u; // Down was pressed later -> cancel Up
        }
    }

    // 2. Horizontal Axis: Left (4) vs Right (8)
    bool leftHeld = (rawMask & 4u) != 0;
    bool rightHeld = (rawMask & 8u) != 0;
    if (leftHeld && rightHeld) {
        // Both held simultaneously: Last-Input Priority wins
        if (pressTimeLeft > pressTimeRight) {
            resolved &= ~8u; // Left was pressed later -> cancel Right
        } else if (pressTimeRight > pressTimeLeft) {
            resolved &= ~4u; // Right was pressed later -> cancel Left
        }
    }

    // 3. Tick-Delay Transition:
    // When performing a quick juke (reversing direction), if socdDelayTicks > 0,
    // hold neutral (v=0 braking pivot) for the configured ticks
    if (socdHoldTicksRemainingX > 0) {
        resolved &= ~12u; // Strip 4 & 8 during pivot hold
    }
    if (socdHoldTicksRemainingY > 0) {
        resolved &= ~3u;  // Strip 1 & 2 during pivot hold
    }

    return resolved;
}

App::App() {}

App::~App() {
    flushPendingConfigSave(true);
    client.disconnect();
    cockpitMenu.shutdown();
    if (sdlRenderer) SDL_DestroyRenderer(sdlRenderer);
    if (window) SDL_DestroyWindow(window);
    SDL_Quit();
#ifdef _WIN32
    timeEndPeriod(1);
#endif
}

bool App::init(const std::string& autoRoom, bool autoSandbox, bool isTest, bool isVerbose, bool autoLocal25D, bool autoBot5v5, bool autoWatch5v5, const std::string& autoWatchDrill) {
#ifdef _WIN32
    timeBeginPeriod(1);
#endif
    this->testMode = isTest;
    this->verbose = isVerbose;
    this->testTimer = 0.0;
    this->connectedTestTimer = 0.0;

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_TIMER) != 0) {
        std::cerr << "[App] Failed to init SDL: " << SDL_GetError() << std::endl;
        return false;
    }

    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");
    SDL_SetHint(SDL_HINT_RENDER_BATCHING, "1");

    window = SDL_CreateWindow(
        "Haxball C++ Client",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        1280, 720,
        SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE
    );
    if (!window) {
        std::cerr << "[App] Failed to create window: " << SDL_GetError() << std::endl;
        return false;
    }

    const auto& startupCfg = AppConfig::get();
    gameRenderer.settings.vsync = startupCfg.vsync;

    Uint32 renderFlags = SDL_RENDERER_ACCELERATED;
    if (gameRenderer.settings.vsync) {
        renderFlags |= SDL_RENDERER_PRESENTVSYNC;
    }
    sdlRenderer = SDL_CreateRenderer(window, -1, renderFlags);
    if (!sdlRenderer) {
        sdlRenderer = SDL_CreateRenderer(window, -1, 0);
    }
    if (!sdlRenderer) {
        std::cerr << "[App] Failed to create renderer: " << SDL_GetError() << std::endl;
        return false;
    }

    std::string fontPath = "assets/fonts/font.ttf";
    auto fileExists = [](const char* p) {
        if (FILE* f = std::fopen(p, "rb")) { std::fclose(f); return true; }
        return false;
    };
    if (!fileExists(fontPath.c_str())) {
        if (fileExists("../assets/fonts/font.ttf")) {
            fontPath = "../assets/fonts/font.ttf";
        } else {
            fontPath = "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf";
        }
    }
    if (!browser.init(sdlRenderer, fontPath)) {
        std::cerr << "[App] Failed to init RoomBrowser UI" << std::endl;
        return false;
    }

    if (!gameRenderer.init(sdlRenderer, fontPath)) {
        std::cerr << "[App] Failed to init GameRenderer" << std::endl;
        return false;
    }

    if (cockpitMenu.init(window, sdlRenderer)) {
        gameRenderer.useImGuiDashboard = true;
    }

    connectingFont.init(sdlRenderer, fontPath, 22.0f);

    sound.init();

    // Setup initial settings from persistent config
    const auto& initCfg = AppConfig::get();
    gameRenderer.settings.extrapolationMs = initCfg.extrapolationMs;
    gameRenderer.settings.handicapMs = initCfg.handicapMs;
    gameRenderer.settings.vsync = initCfg.vsync;
    gameRenderer.settings.fpsCap = initCfg.fpsCap;
    gameRenderer.settings.ballTrailStyle = initCfg.ballTrailStyle;
    gameRenderer.settings.pitchTheme = initCfg.pitchTheme;
    gameRenderer.settings.pitchPattern = std::clamp(initCfg.pitchPattern, 0, 5);
    gameRenderer.settings.pitchGridSize = std::clamp(initCfg.pitchGridSize, 32.0f, 160.0f);
    gameRenderer.settings.pitchGridOpacity = std::clamp(initCfg.pitchGridOpacity, 0.0f, 0.85f);
    gameRenderer.settings.pitchShowThirds = initCfg.pitchShowThirds;
    gameRenderer.settings.pitchShowCrosshair = initCfg.pitchShowCrosshair;
    gameRenderer.settings.pitchCustomColors = initCfg.pitchCustomColors;
    gameRenderer.settings.pitchBaseColor = initCfg.pitchBaseColor;
    gameRenderer.settings.pitchAltColor = initCfg.pitchAltColor;
    gameRenderer.settings.pitchLineColor = initCfg.pitchLineColor;
    gameRenderer.settings.avatarAnimEnabled = initCfg.avatarAnimEnabled;
    gameRenderer.settings.avatarAnimPreset = std::clamp(initCfg.avatarAnimPreset, 0, 15);
    gameRenderer.settings.avatarAnimIntervalMs = std::clamp(initCfg.avatarAnimIntervalMs, 100, 10000);
    gameRenderer.settings.avatarAnimPingPong = initCfg.avatarAnimPingPong;
    gameRenderer.assistant.antiFakeShotFilter = initCfg.antiFakeShot;
    gameRenderer.assistant.antiOpMode = initCfg.antiOpMode;
    gameRenderer.assistant.fakeShotEnabled = initCfg.autoFakeShot;
    gameRenderer.assistant.fakeShotExtendEnabled = initCfg.fakeShotExtendEnabled;
    gameRenderer.assistant.fakeShotExtendTicks = std::clamp(initCfg.fakeShotExtendTicks, 0, 15);
    gameRenderer.assistant.fakeShotIntervalMs = initCfg.fakeShotIntervalMs;
    gameRenderer.assistant.realShotIntervalMs = initCfg.realShotIntervalMs;
    gameRenderer.assistant.slowSpeedPercent = initCfg.slowSpeedPercent;
    gameRenderer.assistant.autoShakeEnabled = true;
    gameRenderer.assistant.autoShakeFrequencyTicks = initCfg.autoShakeFrequencyTicks;
    gameRenderer.assistant.ballOrbitEnabled = true;
    gameRenderer.assistant.ballOrbitDistance = initCfg.ballOrbitDistance;
    gameRenderer.assistant.playerBlockToggleMode = initCfg.playerBlockToggleMode;
    gameRenderer.assistant.fakeTypingActive = initCfg.fakeTypingIndicator;
    gameRenderer.assistant.typingSpamEnabled = initCfg.typingSpammerEnabled;
    gameRenderer.assistant.typingSpamSpeedMs = initCfg.typingSpamSpeedMs;
    gameRenderer.assistant.firstTouchCushionEnabled = initCfg.firstTouchCushionEnabled;
    gameRenderer.assistant.fastFakeEnabled = true;
    gameRenderer.assistant.fastFakeSpeedTicks = initCfg.fastFakeSpeedTicks;
    gameRenderer.assistant.realShotEnabled = true;
    gameRenderer.assistant.autoGoalEnabled = initCfg.autoGoalEnabled;
    gameRenderer.assistant.assistAutoGoalEnabled = initCfg.assistAutoGoalEnabled;
    gameRenderer.assistant.rsSlideChainEnabled = initCfg.rsSlideChainEnabled;
    gameRenderer.assistant.rsSprintSlideEnabled = initCfg.rsSprintSlideEnabled;
    gameRenderer.assistant.autoGoalAnyGoal = initCfg.autoGoalAnyGoal;
    gameRenderer.assistant.autoGoalAccuracy = std::clamp(initCfg.autoGoalAccuracy, 30, 100);
    gameRenderer.assistant.autoSaveEnabled = initCfg.autoSaveEnabled;
    gameRenderer.assistant.aimLineDistance = std::clamp(initCfg.aimLineDistance, 20, 300);
    gameRenderer.assistant.showLiveAimTrajectory = initCfg.showLiveAimTrajectory;
    gameRenderer.assistant.accurateAimLine = initCfg.accurateAimLine;
    gameRenderer.assistant.showBallRollTrajectory = initCfg.showBallRollTrajectory;
    gameRenderer.assistant.showGkDangerCone = initCfg.showGkDangerCone;
    gameRenderer.assistant.showOtherGoalsCone = initCfg.showOtherGoalsCone;
    gameRenderer.settings.showDesyncGhost = initCfg.showDesyncGhost;
    gameRenderer.settings.splitExtrapEnabled = initCfg.splitExtrapEnabled;
    gameRenderer.settings.visualErrorSmoothEnabled = initCfg.visualErrorSmoothEnabled;
    gameRenderer.settings.tightClockSyncEnabled = initCfg.tightClockSyncEnabled;
    cockpitMenu.lightMode = initCfg.menuLightMode;
    cockpitMenu.accentIdx = initCfg.menuAccentIdx;
    cockpitMenu.menuOpacity = initCfg.menuOpacity;
    cockpitMenu.showX88Hud = initCfg.showX88Hud;
    cockpitMenu.x88Position = initCfg.x88Position;
    gameRenderer.chatPosition = std::clamp(initCfg.chatPosition, 0, 3);
    cockpitMenu.x88ActiveOnly = initCfg.x88ActiveOnly;
    cockpitMenu.x88ShowHotkeys = initCfg.x88ShowHotkeys;
    cockpitMenu.x88ShowHeader = initCfg.x88ShowHeader;
    cockpitMenu.x88ShowValues = initCfg.x88ShowValues;
    cockpitMenu.x88AlwaysShowValues = initCfg.x88AlwaysShowValues;
    cockpitMenu.x88ItemMask = initCfg.x88ItemMask;
    cockpitMenu.x88Opacity = initCfg.x88Opacity;
    cockpitMenu.x88Scale = initCfg.x88Scale;
    sound.setMasterVolume(initCfg.masterVolume);

    // Setup client callbacks
    client.setExtrapolationMs(initCfg.extrapolationMs);
    client.setHandicapMs(initCfg.handicapMs);
    client.setAntiFakeShot(initCfg.antiFakeShot);
    client.setAntiOpMode(initCfg.antiOpMode);
    client.setSplitExtrap(initCfg.splitExtrapEnabled);
    client.setVisualErrorSmooth(initCfg.visualErrorSmoothEnabled);
    client.setTightClockSync(initCfg.tightClockSyncEnabled);
    client.setAuthKey(initCfg.getActiveAuthKey());

    client.onConnected = [this]() {
        std::lock_guard<std::mutex> lock(clientEventMutex);
        ClientUiEvent ev;
        ev.type = ClientUiEvent::Type::Connected;
        pendingClientEvents.push_back(std::move(ev));
    };

    client.onDisconnected = [this](const std::string& reason) {
        std::lock_guard<std::mutex> lock(clientEventMutex);
        ClientUiEvent ev;
        ev.type = ClientUiEvent::Type::Disconnected;
        ev.text = reason;
        pendingClientEvents.push_back(std::move(ev));
    };

    client.onInstaRejoinStatus = [this](const std::string& msg, uint32_t color) {
        std::lock_guard<std::mutex> lock(clientEventMutex);
        ClientUiEvent ev;
        ev.type = ClientUiEvent::Type::Announcement;
        ev.text = msg;
        ev.color = color;
        ev.style = 1;
        ev.sound = 0;
        pendingClientEvents.push_back(std::move(ev));
    };

    client.onChatReceived = [this](const std::string& sender, int team, bool isAdmin, const std::string& msg) {
        std::lock_guard<std::mutex> lock(clientEventMutex);
        if (pendingClientEvents.size() < 512) {
            ClientUiEvent ev;
            ev.type = ClientUiEvent::Type::Chat;
            ev.sender = sender;
            ev.text = msg;
            ev.team = team;
            ev.isAdmin = isAdmin;
            pendingClientEvents.push_back(std::move(ev));
        }
    };

    client.onAnnouncement = [this](const AnnouncementMsg& ann) {
        std::lock_guard<std::mutex> lock(clientEventMutex);
        if (pendingClientEvents.size() < 512) {
            ClientUiEvent ev;
            ev.type = ClientUiEvent::Type::Announcement;
            ev.text = ann.text;
            ev.color = ann.color;
            ev.style = ann.style;
            ev.sound = ann.sound;
            pendingClientEvents.push_back(std::move(ev));
        }
    };

    client.onKickSound = [this]() {
        sound.play(SoundEffect::Kick);
    };
    client.onGoalSound = [this](int) {
        sound.play(SoundEffect::Goal);
        std::lock_guard<std::mutex> lock(clientEventMutex);
        ClientUiEvent ev;
        ev.type = ClientUiEvent::Type::GoalReset;
        pendingClientEvents.push_back(std::move(ev));
    };
    client.onPlayerBallKick = [this](const BallKickEvent& ev) {
        gameRenderer.assistant.onAuthoritativePlayerKick(ev);
    };
    client.onServerBallSpeedSet = [this](uint32_t tick, const Vec2& vel) {
        gameRenderer.assistant.onAuthoritativeBallSpeedSet(tick, vel);
    };

    fpsTimer = SDL_GetTicks();

    if (autoLocal25D) {
        startLocal25D();
    } else if (autoBot5v5) {
        startBotMatch5v5(false);
    } else if (!autoWatchDrill.empty()) {
        startDrillWatch(autoWatchDrill);
    } else if (autoWatch5v5) {
        startBotMatch5v5(true);
    } else if (autoSandbox) {
        startSandbox();
    } else if (!autoRoom.empty()) {
        startMultiplayer(autoRoom);
    }

    return true;
}

void App::startMultiplayer(const std::string& roomId, const std::string& password) {
    if (roomId.empty()) return;
    state = AppState::Connecting;
    gameRenderer.showRoomMenu = false;
    gameRenderer.isChatOpen = false;
    gameRenderer.gambleBot.stop();
    sandboxGamblePending = false;
    currentKeyMask = 0;
    lastAssistantServerFrame = 0xFFFFFFFFu;
    frameRenderWorld.reset();
    frameRealWorld.reset();
    gameRenderer.assistant.resetTickSync();

    std::string cleanId = roomId;
    size_t qPos = cleanId.find("?c=");
    if (qPos != std::string::npos) cleanId = cleanId.substr(qPos + 3);
    size_t ampPos = cleanId.find('&');
    if (ampPos != std::string::npos) cleanId = cleanId.substr(0, ampPos);

    client.setVerbose(verbose);
    client.connect(cleanId, browser.getPlayerName(), browser.getPlayerFlag(), browser.getPlayerAvatar(), password, browser.getActiveAuthKey());
}

void App::startSandbox() {
    botMatch5v5Mode = false;
    botMatchBrains.clear();
    sandboxWorld = std::make_shared<World>(Stadium::createClassic());
    sandboxWorld->roomName = "Practice Sandbox";
    sandboxWorld->addPlayer(1, browser.getPlayerName(), browser.getPlayerFlag(), browser.getPlayerAvatar());
    if (auto* p1 = sandboxWorld->getPlayer(1)) p1->admin = true;
    sandboxWorld->setPlayerTeam(1, 1);

    // Practice teammates & defender with emoji avatars for testing F2 Tactical Pass & Goal Shot Assist
    sandboxWorld->addPlayer(2, "Winger #1 ⚡", "es", "⚡");
    sandboxWorld->setPlayerTeam(2, 1);
    sandboxWorld->addPlayer(3, "Pivot #2 🔥", "br", "🔥");
    sandboxWorld->setPlayerTeam(3, 1);
    sandboxWorld->addPlayer(4, "Keeper Bot 🥶", "de", "🥶");
    sandboxWorld->setPlayerTeam(4, 2);

    if (auto* p1 = sandboxWorld->getPlayer(1)) {
        if (p1->discIndex >= 0 && p1->discIndex < static_cast<int>(sandboxWorld->discs.size())) {
            sandboxWorld->discs[p1->discIndex].pos = Vec2(28.0, 14.0);
        }
    }
    if (auto* p2 = sandboxWorld->getPlayer(2)) {
        if (p2->discIndex >= 0 && p2->discIndex < static_cast<int>(sandboxWorld->discs.size())) {
            sandboxWorld->discs[p2->discIndex].pos = Vec2(120.0, -95.0);
            sandboxWorld->discs[p2->discIndex].speed = Vec2(1.2, 0.2);
        }
    }
    if (auto* p3 = sandboxWorld->getPlayer(3)) {
        if (p3->discIndex >= 0 && p3->discIndex < static_cast<int>(sandboxWorld->discs.size())) {
            sandboxWorld->discs[p3->discIndex].pos = Vec2(95.0, 95.0);
        }
    }
    if (auto* p4 = sandboxWorld->getPlayer(4)) {
        if (p4->discIndex >= 0 && p4->discIndex < static_cast<int>(sandboxWorld->discs.size())) {
            sandboxWorld->discs[p4->discIndex].pos = Vec2(335.0, 20.0);
        }
    }

    sandboxWorld->onKick = [this]() {
        sound.play(SoundEffect::Kick);
    };
    sandboxWorld->onGoal = [this](int) {
        sound.play(SoundEffect::Goal);
        gameRenderer.assistant.onMatchReset();
    };
    sandboxWorld->onPlayerBallKick = [this](const BallKickEvent& ev) {
        gameRenderer.assistant.onAuthoritativePlayerKick(ev);
    };
    gameRenderer.assistant.resetMatchPowerTracking("Practice Sandbox");

    sandboxRenderWorld = std::make_shared<World>(sandboxWorld->cloneState());
    sandboxHistory.clear();

    state = AppState::Sandbox;
    penaltyPracticeMode = false;
    cornerPracticeMode = false;
    gameRenderer.assistant.penaltyGkEnabled = false;
    gameRenderer.assistant.smartGkEnabled = false;
    gameRenderer.showRoomMenu = false;
    gameRenderer.isChatOpen = false;
    gameRenderer.gambleBot.stop();
    sandboxGamblePending = false;
    currentKeyMask = 0;
    lastAssistantServerFrame = 0xFFFFFFFFu;
    frameRenderWorld.reset();
    frameRealWorld.reset();
    gameRenderer.assistant.resetTickSync();
    gameRenderer.addAnnouncement("Sandbox Mode! [F1] Esports | [F2] Tactical Sliders | [F3] Visuals & Emoji | [F] Fake Shot | [R] Rotate", 0x88FF99, 1);
}

void App::startBotMatch5v5(bool watchOnly) {
    auto st = loadLdcRealSoccerStadium();

    sandboxWorld = std::make_shared<World>(st);
    sandboxWorld->roomName = watchOnly ? "6v6 Self-Play Live Viewer (Red=Trained vs Blue=Baseline)"
                                       : "6v6 Real Soccer Bot Match";
    sandboxWorld->scoreLimit = 0;
    sandboxWorld->timeLimit = 0;

    penaltyPracticeMode = false;
    cornerPracticeMode = false;
    local25DMode = false;
    botMatch5v5Mode = true;
    botMatchWatchOnly = watchOnly;
    drillWatchMode.clear();
    botMatchBrains.clear();
    botMatchLoadedGen = -1;
    botMatchReloadTick = 0;

    // Player 1 = Human user (plays on Red in --5v5, or Spectators in --watch; press Tab anytime to switch!)
    sandboxWorld->addPlayer(1, browser.getPlayerName(), browser.getPlayerFlag(), browser.getPlayerAvatar());
    if (auto* p1 = sandboxWorld->getPlayer(1)) p1->admin = true;
    sandboxWorld->setPlayerTeam(1, watchOnly ? 0 : 1);

    BotGenome trainedGenome{};
    bool hasTrained = trainedGenome.loadFromFile("pro_bot_genome_v4.json") ||
                      trainedGenome.loadFromFile("pro_bot_genome.json");
    if (hasTrained) botMatchLoadedGen = trainedGenome.generation;
    BotGenome baselineGenome{};

    static constexpr BotRole kRoles[6] = {
        BotRole::GK, BotRole::DEF, BotRole::DEF, BotRole::MID, BotRole::MID, BotRole::ST
    };
    static constexpr LanePref kLanes[6] = {
        LanePref::Center, LanePref::Top, LanePref::Bottom, LanePref::Top, LanePref::Bottom, LanePref::Center
    };
    static const char* kRoleNames[6] = {"GK", "LB", "RB", "LM", "RM", "ST"};
    static const char* kRoleAv[6] = {"1", "3", "4", "7", "8", "9"};

    uint32_t nextId = 2;
    // Red bots (5 if human is playing on Red, 6 if watching AI vs AI)
    int redBotCount = watchOnly ? 6 : 5;
    for (int i = 0; i < redBotCount; ++i) {
        uint32_t id = nextId++;
        std::string bName = std::string(watchOnly ? "AI-" : "Bot-") + kRoleNames[i];
        sandboxWorld->addPlayer(id, bName, "lt", kRoleAv[i]);
        sandboxWorld->setPlayerTeam(id, 1);
        ProBotBrain brain;
        brain.cfg.genome = hasTrained ? trainedGenome : baselineGenome;
        brain.cfg.allowRsPowers = true;
        brain.setRole(kRoles[i], kLanes[i]);
        botMatchBrains.emplace_back(id, std::move(brain));
    }

    // Blue bots (6 full roles)
    for (int i = 0; i < 6; ++i) {
        uint32_t id = nextId++;
        std::string bName = std::string(watchOnly ? "Base-" : "Opp-") + kRoleNames[i];
        sandboxWorld->addPlayer(id, bName, "de", kRoleAv[i]);
        sandboxWorld->setPlayerTeam(id, 2);
        ProBotBrain brain;
        brain.cfg.genome = (!watchOnly && hasTrained) ? trainedGenome : baselineGenome;
        brain.cfg.allowRsPowers = true;
        brain.setRole(kRoles[i], kLanes[i]);
        botMatchBrains.emplace_back(id, std::move(brain));
    }

    sandboxWorld->startGame();
    sandboxWorld->matchState = 1;
    botMatchRules.onAnnounce = [this](const std::string& msg, uint32_t col) {
        gameRenderer.addAnnouncement(msg, col, 0);
    };
    botMatchRules.reset(*sandboxWorld);

    // Place open-play formation for --watch / --5v5 (avoids static center kickoff)
    static const Vec2 kRedSpawn[6] = {{-1060, 0}, {-620, -230}, {-620, 230}, {-240, -190}, {-220, 190}, {-40, 20}};
    static const Vec2 kBluSpawn[6] = {{ 1060, 0}, { 620, -230}, { 620, 230}, { 240, -190}, { 220, 190}, { 40, -20}};
    if (!sandboxWorld->discs.empty()) {
        // Spawn ball slightly off-center in open play so action starts immediately
        sandboxWorld->discs[0].pos = Vec2(0.0, 95.0);
        sandboxWorld->discs[0].speed = Vec2(0.0, 0.0);
    }
    int rIdx = 0, bIdx = 0;
    for (const auto& p : sandboxWorld->players) {
        if (p.discIndex < 0 || p.discIndex >= (int)sandboxWorld->discs.size()) continue;
        if (p.team == 1 && rIdx < 6) {
            sandboxWorld->discs[p.discIndex].pos = kRedSpawn[watchOnly ? rIdx : (p.id == 1 ? 5 : rIdx++)];
            if (watchOnly) rIdx++;
        } else if (p.team == 2 && bIdx < 6) {
            sandboxWorld->discs[p.discIndex].pos = kBluSpawn[bIdx++];
        }
    }

    sandboxWorld->onKick = [this]() { sound.play(SoundEffect::Kick); };
    sandboxWorld->onGoal = [this](int) {
        sound.play(SoundEffect::Goal);
        gameRenderer.assistant.onMatchReset();
        botMatchRules.onGoal(*sandboxWorld);
        for (auto& kv : botMatchBrains) kv.second.reset();
    };
    sandboxWorld->onPlayerBallKick = [this](const BallKickEvent& ev) {
        botMatchRules.onBallKicked(*sandboxWorld, ev);
        gameRenderer.assistant.onAuthoritativePlayerKick(ev);
    };
    gameRenderer.assistant.resetMatchPowerTracking(sandboxWorld->roomName);
    sandboxRenderWorld = std::make_shared<World>(sandboxWorld->cloneState());
    sandboxHistory.clear();
    state = AppState::Sandbox;
    gameRenderer.showRoomMenu = false;
    gameRenderer.isChatOpen = false;
    gameRenderer.settings.cameraMode = watchOnly ? 2 : 0; // 2: Ball Lock for AI watch, 0: Default for player

    std::string banner = watchOnly
        ? "5v5 Self-Play Live Viewer! Red=Trained (auto hot-reloads pro_bot_genome.json) vs Blue=Baseline. Press [Tab] to join!"
        : "5v5 Real Soccer Bot Match! You + 4 AI teammates vs 5 AI opponents. Press [Tab] to switch teams!";
    gameRenderer.addAnnouncement(banner, 0x38BDF8, 1);
    if (hasTrained) {
        gameRenderer.addAnnouncement("Loaded Self-Play Genome Gen #" + std::to_string(botMatchLoadedGen), 0x86EFAC, 0);
    }
}

void App::startDrillWatch(const std::string& mode) {
    auto st = loadLdcRealSoccerStadium();

    sandboxWorld = std::make_shared<World>(st);
    sandboxWorld->roomName = "Live Drill Viewer (" + mode + ") - Hot-Reloads pro_bot_genome_v4.json";
    sandboxWorld->scoreLimit = 0;
    sandboxWorld->timeLimit = 0;

    penaltyPracticeMode = false;
    cornerPracticeMode = false;
    local25DMode = false;
    botMatch5v5Mode = true;
    botMatchWatchOnly = true;
    drillWatchMode = mode;
    drillWatchTick = 0;
    drillWatchRound = 0;
    botMatchBrains.clear();
    botMatchLoadedGen = -1;
    botMatchReloadTick = 0;

    // Player 1 = Spectator viewer (press Tab anytime to jump in!)
    sandboxWorld->addPlayer(1, browser.getPlayerName(), browser.getPlayerFlag(), browser.getPlayerAvatar());
    if (auto* p1 = sandboxWorld->getPlayer(1)) p1->admin = true;
    sandboxWorld->setPlayerTeam(1, 0);

    BotGenome g{};
    if (g.loadFromFile("pro_bot_genome_v4.json") || g.loadFromFile("pro_bot_genome.json")) {
        botMatchLoadedGen = g.generation;
    }

    auto addBot = [&](uint32_t id, const std::string& name, int team, const char* av, BotRole role, LanePref lane) {
        sandboxWorld->addPlayer(id, name, team == 1 ? "lt" : "de", av);
        sandboxWorld->setPlayerTeam(id, team);
        ProBotBrain b;
        b.cfg.genome = g;
        b.cfg.allowRsPowers = true;
        b.setRole(role, lane);
        botMatchBrains.emplace_back(id, std::move(b));
    };

    if (mode == "intercept" || mode == "curve") {
        addBot(2, "AI-MID", 1, "8", BotRole::MID, LanePref::Center);
        addBot(3, "AI-ST",  1, "9", BotRole::ST,  LanePref::Center);
        addBot(4, "OPP",    2, "4", BotRole::DEF, LanePref::Center);
    } else if (mode == "st") {
        addBot(2, "AI-ST",  1, "9", BotRole::ST,  LanePref::Center);
        addBot(3, "AI-MID", 1, "8", BotRole::MID, LanePref::Bottom);
        addBot(4, "OPP-GK", 2, "1", BotRole::GK,  LanePref::Center);
        addBot(5, "OPP-DF", 2, "4", BotRole::DEF, LanePref::Top);
    } else {
        // Default: GK Gauntlet (all angles & scenarios!)
        addBot(2, "AI-GK",  1, "1", BotRole::GK,  LanePref::Center);
        addBot(3, "AI-DEF", 1, "3", BotRole::DEF, LanePref::Bottom);
        addBot(4, "ATT-1",  2, "9", BotRole::ST,  LanePref::Center);
        addBot(5, "ATT-2",  2, "10", BotRole::MID, LanePref::Top);
    }

    sandboxWorld->startGame();
    sandboxWorld->onKick = [this]() { sound.play(SoundEffect::Kick); };
    sandboxWorld->onGoal = [this](int) {
        sound.play(SoundEffect::Goal);
        botMatchRules.onGoal(*sandboxWorld);
        if (drillWatchTick < 240) drillWatchTick = 240; // Advance to next drill 1s after goal
    };
    sandboxWorld->onPlayerBallKick = [this](const BallKickEvent& ev) {
        botMatchRules.onBallKicked(*sandboxWorld, ev);
        gameRenderer.assistant.onAuthoritativePlayerKick(ev);
    };
    gameRenderer.assistant.resetMatchPowerTracking(sandboxWorld->roomName);
    sandboxRenderWorld = std::make_shared<World>(sandboxWorld->cloneState());
    sandboxHistory.clear();
    state = AppState::Sandbox;
    gameRenderer.showRoomMenu = false;
    gameRenderer.isChatOpen = false;
    gameRenderer.settings.cameraMode = 2;
    resetDrillWatchScenario();
}

void App::resetDrillWatchScenario() {
    if (!sandboxWorld || sandboxWorld->discs.empty()) return;
    World& w = *sandboxWorld;
    w.matchState = 1;
    w.goalTickCounter = 0;
    botMatchRules.reset(w);
    for (auto& kv : botMatchBrains) kv.second.reset();

    double bgW = (w.stadium && w.stadium->bgWidth > 100.0) ? w.stadium->bgWidth : 1150.0;
    double goalHalfW = 124.0;
    if (w.stadium && !w.stadium->goals.empty()) {
        goalHalfW = std::max(20.0, 0.5 * std::abs(w.stadium->goals[0].p1.y - w.stadium->goals[0].p0.y));
    }
    auto uRange = [](double lo, double hi) {
        return lo + (static_cast<double>(std::rand()) / static_cast<double>(RAND_MAX)) * (hi - lo);
    };
    auto setP = [&](uint32_t pid, Vec2 pos, Vec2 vel = Vec2(0, 0)) {
        if (auto* p = w.getPlayer(pid); p && p->discIndex >= 0) {
            w.discs[p->discIndex].pos = pos;
            w.discs[p->discIndex].speed = vel;
            w.discs[p->discIndex].gravity = Vec2(0, 0);
        }
    };

    int r = drillWatchRound++;
    double sideSign = (r % 2 == 0) ? 1.0 : -1.0;
    drillWatchTick = 0;

    if (drillWatchMode == "intercept" || drillWatchMode == "curve") {
        double myX = uRange(-300.0, 200.0), myY = uRange(-200.0, 200.0);
        setP(2, Vec2(myX, myY));
        setP(3, Vec2(myX + uRange(280.0, 440.0), -sideSign * uRange(90.0, 230.0)));
        setP(4, Vec2(myX + uRange(210.0, 360.0), sideSign * uRange(40.0, 180.0)));
        double ang = uRange(0.0, 6.2831853), dist = uRange(260.0, 460.0);
        Vec2 bStart(std::clamp(myX + std::cos(ang) * dist, -bgW + 140.0, bgW - 140.0),
                    std::clamp(myY + std::sin(ang) * dist, -460.0, 460.0));
        Vec2 dir(myX + uRange(-120.0, 120.0) - bStart.x, myY + uRange(-120.0, 120.0) - bStart.y);
        double dLen = std::max(1.0, dir.length()), bSpd = uRange(4.5, 8.6);
        w.discs[0].pos = bStart;
        w.discs[0].speed = Vec2(dir.x / dLen * bSpd, dir.y / dLen * bSpd);
        double px = -(dir.y / dLen), py = (dir.x / dLen);
        double gMag = sideSign * uRange(0.04, 0.13);
        w.discs[0].gravity = Vec2(px * gMag, py * gMag);
        gameRenderer.addAnnouncement("Intercept Drill #" + std::to_string(r + 1) + ": All-Angle Curved Ball", 0x38BDF8, 0);
    } else if (drillWatchMode == "st") {
        int type = r % 4;
        setP(4, Vec2(bgW - 80.0, uRange(-35.0, 35.0)));
        const char* names[4] = {"1v1 Breakaway vs GK", "1v1 vs DEF + GK", "2v2 Final-Third Attack", "Wide Wing Cut-In"};
        double bx = bgW - uRange(460.0, 660.0), by = sideSign * uRange(50.0, type == 3 ? 380.0 : 180.0);
        w.discs[0].pos = Vec2(bx, by);
        w.discs[0].speed = Vec2(1.6, -sideSign * 0.4);
        setP(2, Vec2(bx - 26.0, by + sideSign * 10.0), Vec2(1.8, 0.0));
        setP(3, Vec2(bx - 120.0, -sideSign * 150.0));
        setP(5, Vec2(type == 0 ? (bgW - 760.0) : (bx + 150.0), sideSign * 90.0));
        gameRenderer.addAnnouncement(std::string("ST Drill #") + std::to_string(r + 1) + ": " + names[type], 0xF59E0B, 0);
    } else {
        int type = r % 7;
        setP(2, Vec2(-bgW + 75.0, uRange(-35.0, 35.0)));
        setP(3, Vec2(-bgW + 520.0, -sideSign * 260.0));
        const char* names[7] = {
            "1v1 Central Breakaway", "Angled Wing Cut-In", "Curved Long Shot + Rebound",
            "Driven Box Cross + Far Post", "2v1 Box Overload", "20-50 deg Post-Angle Snipe", "Back-Pass Under Press"
        };
        if (type == 0) {
            double bx = -bgW + uRange(520.0, 660.0), by = uRange(-110.0, 110.0);
            w.discs[0].pos = Vec2(bx, by); w.discs[0].speed = Vec2(-2.2, 0.0);
            setP(4, Vec2(bx + 26.0, by), Vec2(-2.5, 0.0)); setP(5, Vec2(200.0, 0.0));
        } else if (type == 1) {
            double bx = -bgW + uRange(420.0, 560.0), by = sideSign * uRange(240.0, 360.0);
            w.discs[0].pos = Vec2(bx, by); w.discs[0].speed = Vec2(-2.0, -sideSign * 1.1);
            setP(4, Vec2(bx + 24.0, by + sideSign * 16.0), Vec2(-2.2, -sideSign * 1.0));
            setP(5, Vec2(-bgW + 560.0, -sideSign * 110.0));
        } else if (type == 2 || type == 5) {
            double angDeg = (type == 5) ? uRange(20.0, 50.0) : uRange(5.0, 65.0);
            double angRad = angDeg * (3.14159265358979323846 / 180.0);
            double dist = uRange(320.0, 620.0);
            double bx = -bgW + std::cos(angRad) * dist;
            double by = std::clamp(sideSign * (goalHalfW * (type == 5 ? 1.0 : 0.4) + std::sin(angRad) * dist), -500.0, 500.0);
            double tgtY = ((r / 7) % 2 == 0 ? sideSign : -sideSign) * uRange(goalHalfW * 0.50, goalHalfW * 0.90);
            Vec2 dir(-bgW - bx, tgtY - by); double len = std::max(1.0, dir.length()), spd = uRange(7.0, 9.5);
            w.discs[0].pos = Vec2(bx, by); w.discs[0].speed = Vec2(dir.x / len * spd, dir.y / len * spd);
            double px = -(dir.y / len), py = (dir.x / len);
            double gMag = -sideSign * uRange(0.04, 0.11);
            w.discs[0].gravity = Vec2(px * gMag, py * gMag);
            setP(4, Vec2(bx + 32.0, by + sideSign * 16.0), Vec2(-2.0, 0.0));
            setP(5, Vec2(-bgW + 330.0, -sideSign * 120.0));
        } else if (type == 3) {
            double bx = -bgW + uRange(190.0, 310.0), by = sideSign * uRange(300.0, 410.0);
            w.discs[0].pos = Vec2(bx, by); w.discs[0].speed = Vec2(uRange(-0.8, 0.4), -sideSign * uRange(5.8, 8.0));
            setP(4, Vec2(bx + 20.0, by + sideSign * 22.0));
            setP(5, Vec2(-bgW + 210.0, -sideSign * uRange(70.0, 150.0)), Vec2(-1.2, sideSign * 0.8));
        } else if (type == 4) {
            double bx = -bgW + uRange(430.0, 550.0), by = sideSign * uRange(90.0, 210.0);
            w.discs[0].pos = Vec2(bx, by); w.discs[0].speed = Vec2(-1.8, 0.0);
            setP(3, Vec2(-bgW + 310.0, -sideSign * 90.0));
            setP(4, Vec2(bx + 25.0, by), Vec2(-2.0, 0.0));
            setP(5, Vec2(bx - 40.0, -sideSign * 140.0), Vec2(-2.0, 0.0));
        } else {
            double bx = -bgW + uRange(280.0, 390.0), by = sideSign * uRange(80.0, 180.0);
            w.discs[0].pos = Vec2(bx, by); w.discs[0].speed = Vec2(-2.6, -sideSign * 0.4);
            setP(3, Vec2(-bgW + 420.0, -sideSign * 280.0));
            setP(4, Vec2(bx + 150.0, by), Vec2(-2.8, 0.0)); setP(5, Vec2(200.0, 0.0));
        }
        gameRenderer.addAnnouncement(std::string("GK Drill #") + std::to_string(r + 1) + ": " + names[type], 0x86EFAC, 0);
    }
}

void App::resetPenaltyRound() {
    if (!sandboxWorld || !penaltyPracticeMode) return;
    sandboxWorld->matchState = 1;
    sandboxWorld->goalTickCounter = 0;
    sandboxWorld->pauseTickCounter = 0;

    // Exact LDC Real Soccer penalty spot (right side: x=935, y=0)
    // Solid immovable ball (cMask = 63, invMass = 0) so player collides with it without moving it;
    // invMass is restored to stadium ball invMass (1.235) on the exact tick the shooter kicks!
    if (!sandboxWorld->discs.empty()) {
        sandboxWorld->discs[0].pos = Vec2(935.0, 0.0);
        sandboxWorld->discs[0].speed = Vec2(0.0, 0.0);
        sandboxWorld->discs[0].cMask = 63;
        sandboxWorld->discs[0].invMass = 0.0;
    }
    // Player 1 (User): Red penalty taker positioned behind the spot for continuous run-up
    if (auto* p1 = sandboxWorld->getPlayer(1)) {
        p1->input = 0;
        p1->isKicking = false;
        p1->kickCooldown = 0;
        if (p1->discIndex >= 0 && p1->discIndex < (int)sandboxWorld->discs.size()) {
            sandboxWorld->discs[p1->discIndex].pos = Vec2(820.0, 0.0);
            sandboxWorld->discs[p1->discIndex].speed = Vec2(0.0, 0.0);
        }
    }
    // Player 2 (Bot GK): Blue goalkeeper glued to the exact LDC goal line (x=1150, y=0)
    if (auto* p2 = sandboxWorld->getPlayer(2)) {
        p2->input = 0;
        p2->isKicking = false;
        p2->kickCooldown = 0;
        if (p2->discIndex >= 0 && p2->discIndex < (int)sandboxWorld->discs.size()) {
            sandboxWorld->discs[p2->discIndex].pos = Vec2(1150.0, 0.0);
            sandboxWorld->discs[p2->discIndex].speed = Vec2(0.0, 0.0);
        }
    }

    penaltyRoundTicks = 0;
    penaltyPostKickTicks = 0;
    penaltyResetDelayTicks = 0;
    penaltyKickTaken = false;
    penaltyGkTouched = false;
    penaltyRoundFinished = false;
    penaltyRunupStarted = false;
    penaltyStopTicks = 0;
    penaltyBotLastMask = 0;
    sandboxHistory.clear();
    if (sandboxRenderWorld) {
        *sandboxRenderWorld = sandboxWorld->cloneState();
    }
}

void App::startPenaltyPractice() {
    auto st = loadLdcRealSoccerStadium();

    sandboxWorld = std::make_shared<World>(st);
    sandboxWorld->roomName = "LDC Penalty Practice";
    sandboxWorld->scoreLimit = 0;
    sandboxWorld->timeLimit = 0;
    sandboxWorld->addPlayer(1, browser.getPlayerName(), browser.getPlayerFlag(), browser.getPlayerAvatar());
    if (auto* p1 = sandboxWorld->getPlayer(1)) p1->admin = true;
    sandboxWorld->setPlayerTeam(1, 1);

    sandboxWorld->addPlayer(2, "GK Bot", "nl", "🧤");
    sandboxWorld->setPlayerTeam(2, 2);

    penaltyPracticeMode = true;
    cornerPracticeMode = false;
    penaltyGoals = 0;
    penaltySaves = 0;
    penaltyMisses = 0;

    sandboxWorld->onKick = [this]() {
        sound.play(SoundEffect::Kick);
    };
    sandboxWorld->onGoal = [this](int scoringTeam) {
        sound.play(SoundEffect::Goal);
        gameRenderer.assistant.onMatchReset();
        if (penaltyPracticeMode && !penaltyRoundFinished) {
            penaltyRoundFinished = true;
            penaltyResetDelayTicks = 75;
            if (scoringTeam == 1) {
                penaltyGoals++;
                gameRenderer.addAnnouncement(
                    "⚽ GOAL!  (Goals: " + std::to_string(penaltyGoals) +
                    " | Saved: " + std::to_string(penaltySaves) +
                    " | Missed: " + std::to_string(penaltyMisses) + ")",
                    0x34D399, 1);
            }
        }
    };
    sandboxWorld->onPlayerBallKick = [this](const BallKickEvent& ev) {
        gameRenderer.assistant.onAuthoritativePlayerKick(ev);
        if (penaltyPracticeMode) {
            if (ev.playerId == 1) {
                penaltyKickTaken = true;
                penaltyPostKickTicks = 0;
                if (sandboxWorld && !sandboxWorld->discs.empty()) {
                    sandboxWorld->discs[0].cMask = 63; // Restore full collision once shot!
                }
            } else if (ev.playerId == 2) {
                penaltyGkTouched = true;
            }
        }
    };

    gameRenderer.assistant.resetMatchPowerTracking("LDC Penalty Practice");
    gameRenderer.assistant.resetTickSync();
    gameRenderer.assistant.penaltyGkEnabled = false; // User shoots; Bot GK uses the same engine!
    gameRenderer.assistant.smartGkEnabled = false;

    sandboxRenderWorld = std::make_shared<World>(sandboxWorld->cloneState());
    resetPenaltyRound();

    state = AppState::Sandbox;
    gameRenderer.showRoomMenu = false;
    gameRenderer.isChatOpen = false;
    gameRenderer.gambleBot.stop();
    sandboxGamblePending = false;
    currentKeyMask = 0;
    lastAssistantServerFrame = 0xFFFFFFFFu;
    frameRenderWorld.reset();
    frameRealWorld.reset();
    gameRenderer.addAnnouncement("🥅 LDC Penalty Practice! Beat the GK Bot (10s/shot) | [Backspace] Reset | [8] Toggle GK Auto-Saver", 0x38BDF8, 1);
}

void App::resetCornerRound() {
    if (!sandboxWorld || !cornerPracticeMode) return;
    sandboxWorld->matchState = 1;
    sandboxWorld->goalTickCounter = 0;
    sandboxWorld->pauseTickCounter = 0;
    gameRenderer.assistant.cancelAutoCorner();

    double cy = cornerPracticeTop ? -1.0 : 1.0;
    // Exact LDC Real Soccer corner post spot (Right side: x=1140, y=±590)
    if (!sandboxWorld->discs.empty()) {
        sandboxWorld->discs[0].pos = Vec2(1140.0, cy * 590.0);
        sandboxWorld->discs[0].speed = Vec2(0.0, 0.0);
        sandboxWorld->discs[0].gravity = Vec2(0.0, 0.0);
        sandboxWorld->discs[0].color = 0xFFFFFF;
        sandboxWorld->discs[0].cMask = 63;
        sandboxWorld->discs[0].invMass = 0.0; // Frozen until kicked!
    }
    // Player 1 (User): Red corner taker positioned right next to the corner ball
    if (auto* p1 = sandboxWorld->getPlayer(1)) {
        p1->input = 0; p1->isKicking = false; p1->kickCooldown = 0;
        if (p1->discIndex >= 0 && p1->discIndex < (int)sandboxWorld->discs.size()) {
            sandboxWorld->discs[p1->discIndex].pos = Vec2(1182.0, cy * 572.0);
            sandboxWorld->discs[p1->discIndex].speed = Vec2(0.0, 0.0);
        }
    }
    // Player 2 (Blue GK Bot) on goal line
    if (auto* p2 = sandboxWorld->getPlayer(2)) {
        p2->input = 0; p2->isKicking = false; p2->kickCooldown = 0;
        if (p2->discIndex >= 0 && p2->discIndex < (int)sandboxWorld->discs.size()) {
            sandboxWorld->discs[p2->discIndex].pos = Vec2(1145.0, cy * 35.0);
            sandboxWorld->discs[p2->discIndex].speed = Vec2(0.0, 0.0);
        }
    }
    // Player 3 (Red Striker in the box — prime target for Pass Optimal Teammate!)
    if (auto* p3 = sandboxWorld->getPlayer(3)) {
        p3->input = 0; p3->isKicking = false; p3->kickCooldown = 0;
        if (p3->discIndex >= 0 && p3->discIndex < (int)sandboxWorld->discs.size()) {
            sandboxWorld->discs[p3->discIndex].pos = Vec2(945.0, -cy * 55.0);
            sandboxWorld->discs[p3->discIndex].speed = Vec2(0.0, 0.0);
        }
    }
    // Player 4 (Red Midfielder near penalty spot)
    if (auto* p4 = sandboxWorld->getPlayer(4)) {
        p4->input = 0; p4->isKicking = false; p4->kickCooldown = 0;
        if (p4->discIndex >= 0 && p4->discIndex < (int)sandboxWorld->discs.size()) {
            sandboxWorld->discs[p4->discIndex].pos = Vec2(885.0, cy * 115.0);
            sandboxWorld->discs[p4->discIndex].speed = Vec2(0.0, 0.0);
        }
    }
    // Player 5 (Blue Defender marking near post)
    if (auto* p5 = sandboxWorld->getPlayer(5)) {
        p5->input = 0; p5->isKicking = false; p5->kickCooldown = 0;
        if (p5->discIndex >= 0 && p5->discIndex < (int)sandboxWorld->discs.size()) {
            sandboxWorld->discs[p5->discIndex].pos = Vec2(1025.0, cy * 75.0);
            sandboxWorld->discs[p5->discIndex].speed = Vec2(0.0, 0.0);
        }
    }

    cornerPracticeKickTaken = false;
    cornerPracticeRoundFinished = false;
    cornerPracticeChargeTicks = 0;
    cornerPracticePostKickTicks = 0;
    cornerPracticeResetDelayTicks = 0;
    cornerCurveTicks = 0;
    cornerBallGravity = Vec2(0.0, 0.0);
    sandboxHistory.clear();
    if (sandboxRenderWorld) {
        *sandboxRenderWorld = sandboxWorld->cloneState();
    }
}

void App::startCornerPractice() {
    auto st = loadLdcRealSoccerStadium();

    sandboxWorld = std::make_shared<World>(st);
    sandboxWorld->roomName = "LDC Corner Training";
    sandboxWorld->scoreLimit = 0;
    sandboxWorld->timeLimit = 0;

    sandboxWorld->addPlayer(1, browser.getPlayerName(), browser.getPlayerFlag(), browser.getPlayerAvatar());
    if (auto* p1 = sandboxWorld->getPlayer(1)) p1->admin = true;
    sandboxWorld->setPlayerTeam(1, 1);

    sandboxWorld->addPlayer(2, "GK Bot", "nl", "🧤");
    sandboxWorld->setPlayerTeam(2, 2);

    sandboxWorld->addPlayer(3, "Striker", "br", "🎯");
    sandboxWorld->setPlayerTeam(3, 1);

    sandboxWorld->addPlayer(4, "Mid", "es", "⚡");
    sandboxWorld->setPlayerTeam(4, 1);

    sandboxWorld->addPlayer(5, "CB", "it", "🛡️");
    sandboxWorld->setPlayerTeam(5, 2);

    penaltyPracticeMode = false;
    cornerPracticeMode = true;
    cornerPracticeTop = false;
    cornerPracticeGoals = 0;
    cornerPracticeAttempts = 0;

    sandboxWorld->onKick = [this]() {
        sound.play(SoundEffect::Kick);
    };
    sandboxWorld->onGoal = [this](int scoringTeam) {
        sound.play(SoundEffect::Goal);
        gameRenderer.assistant.onMatchReset();
        if (cornerPracticeMode && !cornerPracticeRoundFinished) {
            cornerPracticeRoundFinished = true;
            cornerPracticeResetDelayTicks = 80;
            if (scoringTeam == 1) {
                cornerPracticeGoals++;
                gameRenderer.addAnnouncement(
                    "⚽ OLYMPIC CORNER GOAL! (" + std::to_string(cornerPracticeGoals) + " / " +
                    std::to_string(std::max(1, cornerPracticeAttempts)) + ")",
                    0x34D399, 1);
            }
        }
    };
    sandboxWorld->onPlayerBallKick = [this](const BallKickEvent& ev) {
        gameRenderer.assistant.onAuthoritativePlayerKick(ev);
        if (cornerPracticeMode && ev.playerId == 1 && !cornerPracticeKickTaken) {
            cornerPracticeKickTaken = true;
            cornerPracticePostKickTicks = 0;
            cornerPracticeAttempts++;
            if (sandboxWorld && !sandboxWorld->discs.empty()) {
                auto& bD = sandboxWorld->discs[0];
                bD.cMask = 63;
                // Apply EXACT LDC Real Soccer invMass power charge from cornertest.hbr2!
                double chargedInvM = std::min(2.0683, 1.235 + cornerPracticeChargeTicks * (1.0 / 120.0));
                double powerRatio = chargedInvM / 1.235;
                bD.speed.x *= powerRatio;
                bD.speed.y *= powerRatio;
                // Exact JJRS/LDC tangential Magnus Curve (|g0| ~ 0.126 at strong whip, *= 0.735 per 6 ticks!)
                if (const auto* p1 = sandboxWorld->getPlayer(1)) {
                    if (p1->discIndex >= 0 && p1->discIndex < (int)sandboxWorld->discs.size()) {
                        const auto& p1D = sandboxWorld->discs[p1->discIndex];
                        double perpX = -ev.kickNormal.y;
                        double perpY =  ev.kickNormal.x;
                        double vTang = p1D.speed.x * perpX + p1D.speed.y * perpY;
                        double curveStrength = std::clamp(-vTang * 0.075, -0.145, 0.145);
                        cornerBallGravity = Vec2(perpX * curveStrength, perpY * curveStrength);
                        bD.gravity = cornerBallGravity;
                        cornerCurveTicks = 120;
                    }
                }
                bD.color = 0xFFFFFF;
            }
        }
    };

    gameRenderer.assistant.resetMatchPowerTracking("LDC Corner Training");
    gameRenderer.assistant.resetTickSync();
    gameRenderer.assistant.penaltyGkEnabled = false;
    gameRenderer.assistant.smartGkEnabled = false;

    sandboxRenderWorld = std::make_shared<World>(sandboxWorld->cloneState());
    resetCornerRound();

    state = AppState::Sandbox;
    gameRenderer.showRoomMenu = false;
    gameRenderer.isChatOpen = false;
    gameRenderer.gambleBot.stop();
    sandboxGamblePending = false;
    currentKeyMask = 0;
    lastAssistantServerFrame = 0xFFFFFFFFu;
    frameRenderWorld.reset();
    frameRealWorld.reset();
    gameRenderer.addAnnouncement("🚩 LDC Corner Training! [G] Auto Corner | [Backspace] Reset | [Shift+Backspace] Flip Top/Bottom", 0xFB923C, 1);
}

void App::startLocal25D() {
    local25DServer = std::make_unique<HaxballServer>();
    local25DGame = std::make_unique<RealSoccer25D>();

    auto& w = local25DServer->getWorld();
    w = World(RealSoccer25D::createStadium());
    w.roomName = "Super 2.5D Real Soccer (Local)";
    w.scoreLimit = 5;
    w.timeLimit = 7;
    w.startGame();

    w.addPlayer(1, browser.getPlayerName(), browser.getPlayerFlag(), browser.getPlayerAvatar());
    if (auto* p1 = w.getPlayer(1)) p1->admin = true;
    w.setPlayerTeam(1, 1);
    if (auto* p1 = w.getPlayer(1)) {
        if (p1->discIndex >= 0 && p1->discIndex < static_cast<int>(w.discs.size())) {
            w.discs[p1->discIndex].pos = Vec2(-140.0, 0.0);
        }
    }

    // Wire local loopback so private per-player HUDs & announcements render directly on screen!
    local25DServer->onLocalTargetedDiscUpdate = [this](uint32_t targetPlayerId, int32_t discId, bool isPlayer, const DiscPropUpdate& props) {
        if (targetPlayerId != 1 || !local25DServer) return;
        std::optional<float> fp[10] = {
            props.x, props.y, props.xspeed, props.yspeed, props.xgravity,
            props.ygravity, props.radius, props.bCoef, props.invMass, props.damping
        };
        std::optional<int32_t> ip[3] = { props.color, props.cMask, props.cGroup };
        local25DServer->getWorld().setDiscProperties(discId, isPlayer, fp, ip);
    };
    local25DServer->onLocalAnnouncement = [this](const std::string& msg, uint32_t color, uint8_t style, uint8_t snd) {
        gameRenderer.addAnnouncement(msg, color, style);
        if (snd == 2) sound.play(SoundEffect::Goal);
    };

    local25DGame->attach(*local25DServer);
    w.onGoal = [this](int scoringTeam) {
        if (local25DServer && local25DServer->onGoal) {
            local25DServer->onGoal(scoringTeam);
        }
    };

    // Aliasing shared_ptr to local25DServer->getWorld() (valid while local25DServer lives)
    sandboxWorld = std::shared_ptr<World>(&local25DServer->getWorld(), [](World*) {});
    sandboxRenderWorld = std::make_shared<World>(sandboxWorld->cloneState());
    sandboxHistory.clear();

    penaltyPracticeMode = false;
    cornerPracticeMode = false;
    local25DMode = true;
    state = AppState::Sandbox;
    gameRenderer.showRoomMenu = false;
    gameRenderer.isChatOpen = false;
    currentKeyMask = 0;
    lastAssistantServerFrame = 0xFFFFFFFFu;
    frameRenderWorld.reset();
    frameRealWorld.reset();
    gameRenderer.addAnnouncement(
        "⚽ Local 2.5D Real Soccer! [Tap X = Jump | Hold X (off-ball) = 1.5x Sprint | Hold X (on ball) = Charge 2.5D Shot]",
        0x7BF1A8, 1
    );
}

void App::leaveToBrowser() {
    client.disconnect();
    sandboxWorld.reset();
    sandboxRenderWorld.reset();
    sandboxHistory.clear();
    local25DMode = false;
    local25DGame.reset();
    local25DServer.reset();
    penaltyPracticeMode = false;
    cornerPracticeMode = false;
    gameRenderer.assistant.penaltyGkEnabled = false;
    gameRenderer.assistant.smartGkEnabled = false;
    frameRenderWorld.reset();
    frameRealWorld.reset();
    lastAssistantServerFrame = 0xFFFFFFFFu;
    gameRenderer.assistant.resetTickSync();
    gameRenderer.gambleBot.stop();
    sandboxGamblePending = false;
    state = AppState::Browser;
    gameRenderer.showRoomMenu = false;
    gameRenderer.isChatOpen = false;
    browser.refresh();
}

void App::syncSettingsToConfig(bool immediate) {
    auto& cfg = AppConfig::get();
    cfg.extrapolationMs = gameRenderer.settings.extrapolationMs;
    cfg.handicapMs = gameRenderer.settings.handicapMs;
    cfg.vsync = gameRenderer.settings.vsync;
    cfg.fpsCap = gameRenderer.settings.fpsCap;
    cfg.ballTrailStyle = gameRenderer.settings.ballTrailStyle;
    cfg.pitchTheme = gameRenderer.settings.pitchTheme;
    cfg.pitchPattern = std::clamp(gameRenderer.settings.pitchPattern, 0, 5);
    cfg.pitchGridSize = std::clamp(gameRenderer.settings.pitchGridSize, 32.0f, 160.0f);
    cfg.pitchGridOpacity = std::clamp(gameRenderer.settings.pitchGridOpacity, 0.0f, 0.85f);
    cfg.pitchShowThirds = gameRenderer.settings.pitchShowThirds;
    cfg.pitchShowCrosshair = gameRenderer.settings.pitchShowCrosshair;
    cfg.pitchCustomColors = gameRenderer.settings.pitchCustomColors;
    cfg.pitchBaseColor = gameRenderer.settings.pitchBaseColor;
    cfg.pitchAltColor = gameRenderer.settings.pitchAltColor;
    cfg.pitchLineColor = gameRenderer.settings.pitchLineColor;
    cfg.avatarAnimEnabled = gameRenderer.settings.avatarAnimEnabled;
    cfg.avatarAnimPreset = std::clamp(gameRenderer.settings.avatarAnimPreset, 0, 15);
    cfg.avatarAnimIntervalMs = std::clamp(gameRenderer.settings.avatarAnimIntervalMs, 100, 10000);
    cfg.avatarAnimPingPong = gameRenderer.settings.avatarAnimPingPong;
    cfg.antiFakeShot = gameRenderer.assistant.antiFakeShotFilter;
    cfg.antiOpMode = gameRenderer.assistant.antiOpMode;
    cfg.autoFakeShot = gameRenderer.assistant.fakeShotEnabled;
    cfg.fakeShotExtendEnabled = gameRenderer.assistant.fakeShotExtendEnabled;
    cfg.fakeShotExtendTicks = std::clamp(gameRenderer.assistant.fakeShotExtendTicks, 0, 15);
    cfg.fakeShotIntervalMs = gameRenderer.assistant.fakeShotIntervalMs;
    cfg.realShotIntervalMs = gameRenderer.assistant.realShotIntervalMs;
    cfg.slowSpeedPercent = gameRenderer.assistant.slowSpeedPercent;
    cfg.autoShakeEnabled = gameRenderer.assistant.autoShakeEnabled;
    cfg.autoShakeFrequencyTicks = gameRenderer.assistant.autoShakeFrequencyTicks;
    cfg.ballOrbitEnabled = gameRenderer.assistant.ballOrbitEnabled;
    cfg.ballOrbitDistance = gameRenderer.assistant.ballOrbitDistance;
    cfg.playerBlockToggleMode = gameRenderer.assistant.playerBlockToggleMode;
    cfg.fakeTypingIndicator = gameRenderer.assistant.fakeTypingActive;
    cfg.typingSpammerEnabled = gameRenderer.assistant.typingSpamEnabled;
    cfg.typingSpamSpeedMs = gameRenderer.assistant.typingSpamSpeedMs;
    cfg.firstTouchCushionEnabled = gameRenderer.assistant.firstTouchCushionEnabled;
    cfg.fastFakeEnabled = gameRenderer.assistant.fastFakeEnabled;
    cfg.fastFakeSpeedTicks = gameRenderer.assistant.fastFakeSpeedTicks;
    cfg.autoGoalEnabled = gameRenderer.assistant.autoGoalEnabled;
    cfg.assistAutoGoalEnabled = gameRenderer.assistant.assistAutoGoalEnabled;
    cfg.rsSlideChainEnabled = gameRenderer.assistant.rsSlideChainEnabled;
    cfg.rsSprintSlideEnabled = gameRenderer.assistant.rsSprintSlideEnabled;
    cfg.autoGoalAnyGoal = gameRenderer.assistant.autoGoalAnyGoal;
    cfg.autoGoalAccuracy = std::clamp(gameRenderer.assistant.autoGoalAccuracy, 30, 100);
    cfg.autoSaveEnabled = gameRenderer.assistant.autoSaveEnabled;
    cfg.aimLineDistance = std::clamp(gameRenderer.assistant.aimLineDistance, 20, 300);
    cfg.showLiveAimTrajectory = gameRenderer.assistant.showLiveAimTrajectory;
    cfg.accurateAimLine = gameRenderer.assistant.accurateAimLine;
    cfg.showBallRollTrajectory = gameRenderer.assistant.showBallRollTrajectory;
    cfg.showGkDangerCone = gameRenderer.assistant.showGkDangerCone;
    cfg.showOtherGoalsCone = gameRenderer.assistant.showOtherGoalsCone;
    cfg.showDesyncGhost = gameRenderer.settings.showDesyncGhost;
    cfg.splitExtrapEnabled = gameRenderer.settings.splitExtrapEnabled;
    cfg.visualErrorSmoothEnabled = gameRenderer.settings.visualErrorSmoothEnabled;
    cfg.tightClockSyncEnabled = gameRenderer.settings.tightClockSyncEnabled;
    cfg.menuLightMode = cockpitMenu.lightMode;
    cfg.menuAccentIdx = cockpitMenu.accentIdx;
    cfg.menuOpacity = cockpitMenu.menuOpacity;
    cfg.showX88Hud = cockpitMenu.showX88Hud;
    cfg.x88Position = cockpitMenu.x88Position;
    cfg.chatPosition = std::clamp(gameRenderer.chatPosition, 0, 3);
    cfg.x88ActiveOnly = cockpitMenu.x88ActiveOnly;
    cfg.x88ShowHotkeys = cockpitMenu.x88ShowHotkeys;
    cfg.x88ShowHeader = cockpitMenu.x88ShowHeader;
    cfg.x88ShowValues = cockpitMenu.x88ShowValues;
    cfg.x88AlwaysShowValues = cockpitMenu.x88AlwaysShowValues;
    cfg.x88ItemMask = cockpitMenu.x88ItemMask;
    cfg.x88Opacity = cockpitMenu.x88Opacity;
    cfg.x88Scale = cockpitMenu.x88Scale;
    if (immediate) {
        cfg.save();
        configSaveDirty = false;
    } else {
        configSaveDirty = true;
        configDirtySince = std::chrono::steady_clock::now();
    }
}

void App::flushPendingConfigSave(bool force) {
    if (!configSaveDirty) return;
    if (!force) {
        auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - configDirtySince).count();
        if (elapsedMs < 400) return;
    }
    AppConfig::get().save();
    configSaveDirty = false;
}

void App::syncTextInputState() {
#ifdef _WIN32
    // On Windows, stop SDL text input during active gameplay so Windows IME never buffers/eats hotkeys.
    // On macOS, avoid toggling SDL_StartTextInput/SDL_StopTextInput dynamically because Cocoa adds/removes
    // an NSTextInputClient subview over the Metal layer, causing a visible 1-frame flicker on chat open/close!
    bool wantText = (state == AppState::Browser) ||
                    gameRenderer.isChatOpen ||
                    (gameRenderer.showSettingsPanel && cockpitMenu.wantsTextInput());
    if (wantText != sdlTextInputActive) {
        if (wantText) SDL_StartTextInput();
        else SDL_StopTextInput();
        sdlTextInputActive = wantText;
    }
#endif
}

void App::handleOverlayAction(OverlayAction action) {
    if (action == OverlayAction::None) return;

    if (action == OverlayAction::LeaveRoom) {
        leaveToBrowser();
        return;
    }
    if (action == OverlayAction::ToggleVSync) {
        SDL_RenderSetVSync(sdlRenderer, gameRenderer.settings.vsync ? 1 : 0);
        syncSettingsToConfig();
        return;
    }
    if (action == OverlayAction::ExtrapolationChanged) {
        client.setExtrapolationMs(gameRenderer.settings.extrapolationMs);
        client.setHandicapMs(gameRenderer.settings.handicapMs);
        syncSettingsToConfig();
        return;
    }
    if (action == OverlayAction::AssistanceChanged) {
        client.setAntiFakeShot(gameRenderer.assistant.antiFakeShotFilter);
        client.setAntiOpMode(gameRenderer.assistant.antiOpMode);
        client.setSplitExtrap(gameRenderer.settings.splitExtrapEnabled);
        client.setVisualErrorSmooth(gameRenderer.settings.visualErrorSmoothEnabled);
        client.setTightClockSync(gameRenderer.settings.tightClockSyncEnabled);
        syncSettingsToConfig();
        return;
    }
    if (action == OverlayAction::AvatarChanged) {
        if (!gameRenderer.settings.pendingAvatarChange.empty()) {
            std::string av = gameRenderer.settings.pendingAvatarChange;
            gameRenderer.settings.pendingAvatarChange.clear();
            gameRenderer.settings.avatarAnimEnabled = false;
            browser.setPlayerAvatar(av);
            if (state == AppState::Multiplayer) {
                client.setAvatar(av);
            } else if (state == AppState::Sandbox && sandboxWorld) {
                if (auto* p = sandboxWorld->getPlayer(1)) p->avatar = av;
            }
            gameRenderer.addAnnouncement("Player Avatar updated to: " + av, 0xFFE270, 1);
            syncSettingsToConfig();
        }
        return;
    }

    if (state == AppState::Multiplayer) {
        switch (action) {
            case OverlayAction::JoinRed:        client.setTeam(1); break;
            case OverlayAction::JoinSpectators: client.setTeam(0); break;
            case OverlayAction::JoinBlue:       client.setTeam(2); break;
            case OverlayAction::StartStopGame: {
                auto w = client.getAuthoritativeWorld();
                if (w && w->hasMatch) client.stopGame();
                else client.startGame();
                break;
            }
            case OverlayAction::PauseResumeGame: client.pauseGame(); break;
            case OverlayAction::AutoTeams:       client.autoTeams(); break;
            default: break;
        }
    } else if (state == AppState::Sandbox && sandboxWorld) {
        switch (action) {
            case OverlayAction::JoinRed:        sandboxWorld->setPlayerTeam(1, 1); break;
            case OverlayAction::JoinSpectators: sandboxWorld->setPlayerTeam(1, 0); break;
            case OverlayAction::JoinBlue:       sandboxWorld->setPlayerTeam(1, 2); break;
            case OverlayAction::StartStopGame:
                if (sandboxWorld->hasMatch) sandboxWorld->stopGame();
                else sandboxWorld->startGame();
                break;
            case OverlayAction::PauseResumeGame:
                sandboxWorld->pauseResumeGame(sandboxWorld->pauseTickCounter != 120);
                break;
            case OverlayAction::AutoTeams:
                sandboxWorld->autoTeams();
                break;
            default: break;
        }
    }
}

static void deletePreviousWordUTF8(std::string& s) {
    if (s.empty()) return;

    auto popOneUTF8Char = [](std::string& str) {
        if (str.empty()) return;
        while (!str.empty() && (static_cast<unsigned char>(str.back()) & 0xC0) == 0x80) {
            str.pop_back();
        }
        if (!str.empty()) str.pop_back();
    };

    // 1. Skip / delete trailing spaces and tabs
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) {
        s.pop_back();
    }

    // 2. Delete non-whitespace until next space or start of string
    while (!s.empty() && s.back() != ' ' && s.back() != '\t') {
        popOneUTF8Char(s);
    }
}

void App::handleEvents() {
    int screenW = 1280, screenH = 720;
    SDL_GetRendererOutputSize(sdlRenderer, &screenW, &screenH);
    int winW = 1280, winH = 720;
    SDL_GetWindowSize(window, &winW, &winH);

    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        if (event.type == SDL_QUIT) {
            isRunning = false;
            return;
        }
        if (event.type == SDL_KEYDOWN &&
            ((event.key.keysym.sym == SDLK_q && (event.key.keysym.mod & KMOD_GUI)) ||
             (event.key.keysym.sym == SDLK_F4 && (event.key.keysym.mod & KMOD_ALT)))) {
            isRunning = false;
            return;
        }
        if (event.type == SDL_WINDOWEVENT && event.window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
            rawPhysicalMask = 0;
            currentKeyMask = 0;
            socdHoldTicksRemainingX = 0;
            socdHoldTicksRemainingY = 0;
            gameRenderer.assistant.holdingRealShotKey = false;
            gameRenderer.assistant.holdingSlowKey = false;
            gameRenderer.assistant.holdingShakeKey = false;
            gameRenderer.assistant.holdingOrbitKey = false;
            gameRenderer.assistant.holdingFastFakeKey = false;
            gameRenderer.assistant.holdingAxisAlignKey = false;
            gameRenderer.assistant.holdingPlayerBlockKey = false;
        }

        SDL_Event rawEvent = event;

        // Remap window coordinates to renderer coordinates for high-DPI scaling
        if (winW > 0 && winH > 0 && (winW != screenW || winH != screenH)) {
            float scaleX = (float)screenW / (float)winW;
            float scaleY = (float)screenH / (float)winH;
            if (event.type == SDL_MOUSEBUTTONDOWN || event.type == SDL_MOUSEBUTTONUP) {
                event.button.x = (Sint32)(event.button.x * scaleX);
                event.button.y = (Sint32)(event.button.y * scaleY);
            } else if (event.type == SDL_MOUSEMOTION) {
                event.motion.x = (Sint32)(event.motion.x * scaleX);
                event.motion.y = (Sint32)(event.motion.y * scaleY);
            }
        }

        if (state == AppState::Browser) {
            auto action = browser.handleEvent(event, screenW, screenH);
            if (action == BrowserAction::JoinSelectedRoom) {
                startMultiplayer(browser.getSelectedRoomId(), browser.getRoomPassword());
            } else if (action == BrowserAction::JoinDirectId) {
                startMultiplayer(browser.getDirectRoomId(), browser.getRoomPassword());
            } else if (action == BrowserAction::StartSandbox) {
                startSandbox();
            } else if (action == BrowserAction::StartPenaltyPractice) {
                startPenaltyPractice();
            } else if (action == BrowserAction::StartCornerPractice) {
                startCornerPractice();
            } else if (action == BrowserAction::QuitApp) {
                isRunning = false;
                return;
            } else if (action == BrowserAction::StartLocal25D) {
                startLocal25D();
            } else if (action == BrowserAction::OpenReplayAnalyzer) {
                replayAnalyzer.refreshFileList();
                state = AppState::Replay;
            } else if (action == BrowserAction::SettingsChanged) {
                const auto& cfg = AppConfig::get();
                gameRenderer.settings.extrapolationMs = cfg.extrapolationMs;
                gameRenderer.settings.handicapMs = cfg.handicapMs;
                gameRenderer.settings.vsync = cfg.vsync;
                gameRenderer.settings.fpsCap = cfg.fpsCap;
                gameRenderer.settings.ballTrailStyle = cfg.ballTrailStyle;
                gameRenderer.settings.pitchTheme = cfg.pitchTheme;
                gameRenderer.settings.pitchPattern = std::clamp(cfg.pitchPattern, 0, 5);
                gameRenderer.settings.pitchGridSize = std::clamp(cfg.pitchGridSize, 32.0f, 160.0f);
                gameRenderer.settings.pitchGridOpacity = std::clamp(cfg.pitchGridOpacity, 0.0f, 0.85f);
                gameRenderer.settings.pitchShowThirds = cfg.pitchShowThirds;
                gameRenderer.settings.pitchShowCrosshair = cfg.pitchShowCrosshair;
                gameRenderer.settings.pitchCustomColors = cfg.pitchCustomColors;
                gameRenderer.settings.pitchBaseColor = cfg.pitchBaseColor;
                gameRenderer.settings.pitchAltColor = cfg.pitchAltColor;
                gameRenderer.settings.pitchLineColor = cfg.pitchLineColor;
                gameRenderer.settings.avatarAnimEnabled = cfg.avatarAnimEnabled;
                gameRenderer.settings.avatarAnimPreset = std::clamp(cfg.avatarAnimPreset, 0, 15);
                gameRenderer.settings.avatarAnimIntervalMs = std::clamp(cfg.avatarAnimIntervalMs, 100, 10000);
                gameRenderer.settings.avatarAnimPingPong = cfg.avatarAnimPingPong;
                gameRenderer.assistant.antiFakeShotFilter = cfg.antiFakeShot;
                gameRenderer.assistant.antiOpMode = cfg.antiOpMode;
                gameRenderer.assistant.fakeShotEnabled = cfg.autoFakeShot;
                gameRenderer.assistant.fakeShotIntervalMs = cfg.fakeShotIntervalMs;
                gameRenderer.assistant.realShotIntervalMs = cfg.realShotIntervalMs;
                gameRenderer.assistant.slowSpeedPercent = cfg.slowSpeedPercent;
                gameRenderer.assistant.autoShakeEnabled = cfg.autoShakeEnabled;
                gameRenderer.assistant.autoShakeFrequencyTicks = cfg.autoShakeFrequencyTicks;
                gameRenderer.assistant.ballOrbitEnabled = cfg.ballOrbitEnabled;
                gameRenderer.assistant.ballOrbitDistance = cfg.ballOrbitDistance;
                gameRenderer.assistant.playerBlockToggleMode = cfg.playerBlockToggleMode;
                gameRenderer.assistant.fakeTypingActive = cfg.fakeTypingIndicator;
                gameRenderer.assistant.typingSpamEnabled = cfg.typingSpammerEnabled;
                gameRenderer.assistant.typingSpamSpeedMs = cfg.typingSpamSpeedMs;
                gameRenderer.assistant.firstTouchCushionEnabled = cfg.firstTouchCushionEnabled;
                gameRenderer.assistant.fastFakeEnabled = cfg.fastFakeEnabled;
                gameRenderer.assistant.fastFakeSpeedTicks = cfg.fastFakeSpeedTicks;
                gameRenderer.settings.showDesyncGhost = cfg.showDesyncGhost;
                sound.setMasterVolume(cfg.masterVolume);
                client.setExtrapolationMs(cfg.extrapolationMs);
                client.setHandicapMs(cfg.handicapMs);
                client.setAntiFakeShot(cfg.antiFakeShot);
                client.setAntiOpMode(cfg.antiOpMode);
                client.setAuthKey(cfg.getActiveAuthKey());
                SDL_RenderSetVSync(sdlRenderer, cfg.vsync ? 1 : 0);
            }
        } else if (state == AppState::Replay) {
            if (cockpitMenu.isInitialized()) {
                cockpitMenu.processEvent(rawEvent, true);
            }
            if (event.type == SDL_KEYDOWN && event.key.keysym.sym == SDLK_ESCAPE) {
                replayAnalyzer.unload();
                state = AppState::Browser;
            }
        } else if (state == AppState::Connecting) {
            if (event.type == SDL_KEYDOWN && event.key.keysym.sym == SDLK_ESCAPE) {
                leaveToBrowser();
            }
        } else if (state == AppState::Multiplayer || state == AppState::Sandbox) {
            if ((gameRenderer.showSettingsPanel || gameRenderer.showCornerPopup || gameRenderer.showChatCopyModal) && cockpitMenu.isInitialized()) {
                if (gameRenderer.showCornerPopup && event.type == SDL_KEYDOWN && event.key.repeat == 0) {
                    auto sym = event.key.keysym.sym;
                    if (sym == SDLK_ESCAPE || AppConfig::keyMatches(sym, AppConfig::get().keyAutoCorner)) {
                        gameRenderer.showCornerPopup = false;
                        continue;
                    } else if (sym >= SDLK_1 && sym <= SDLK_6) {
                        int pickIdx = static_cast<int>(sym - SDLK_1);
                        auto& a = gameRenderer.assistant;
                        auto wPtr = (state == AppState::Multiplayer) ? client.getRealExtrapWorld() : sandboxWorld;
                        if (wPtr && !wPtr->discs.empty()) {
                            uint32_t myId = (state == AppState::Multiplayer) ? client.getPlayerId() : 1u;
                            const Player* me = wPtr->getPlayer(myId);
                            int myTeam = me ? me->team : 1;
                            auto spType = TacticalAssistant::detectSetPieceType(*wPtr, myTeam);
                            auto ranked = TacticalAssistant::getRankedSetPieceTeammates(*wPtr, myId, myTeam, spType);

                            struct SpOpt { std::string lbl; int mode; uint32_t tid; bool curve; };
                            std::vector<SpOpt> opts;
                            if (spType == TacticalAssistant::SetPieceType::Corner) {
                                opts.push_back({"Shoot (Curve)", 0, 0, true});
                            } else if (spType == TacticalAssistant::SetPieceType::FreeKick) {
                                opts.push_back({"Shoot (Curve)", 0, 0, true});
                                opts.push_back({"Shoot (Direct)", 1, 0, false});
                            } else if (spType == TacticalAssistant::SetPieceType::GoalKick) {
                                opts.push_back({"Clear (Curve)", 0, 0, true});
                            }
                            bool passCurves = (spType == TacticalAssistant::SetPieceType::Corner);
                            int maxPass = (spType == TacticalAssistant::SetPieceType::ThrowIn) ? 5 : 4;
                            for (size_t i = 0; i < ranked.size() && (int)i < maxPass; ++i) {
                                opts.push_back({"Pass: " + ranked[i].name + " (" + std::to_string(ranked[i].opennessPct) + "% open)", 2, ranked[i].playerId, passCurves});
                            }
                            if (pickIdx >= 0 && pickIdx < (int)opts.size()) {
                                const auto& o = opts[pickIdx];
                                const auto& bPos = wPtr->discs[0].pos;
                                a.activeSetPieceType = spType;
                                a.autoCornerMode = o.mode;
                                a.autoCornerTargetId = o.tid;
                                a.autoCornerUseCurve = o.curve;
                                a.autoCornerGoalSignX = (bPos.x >= 0.0) ? 1 : -1;
                                a.autoCornerSideSignY = (bPos.y >= 0.0) ? 1 : -1;
                                a.autoCornerSpinSign  = (bPos.y >= 0.0) ? 1 : -1;
                                a.autoCornerStage = 1;
                                a.autoCornerTicks = 0;
                                a.autoCornerChargeTicks = 0;
                                gameRenderer.showCornerPopup = false;
                                gameRenderer.addAnnouncement(std::string("🎯 ") + TacticalAssistant::getSetPieceLabel(spType) + ": " + o.lbl, 0x34D399, 1);
                            }
                        }
                        continue;
                    }
                }
                if (cockpitMenu.processEvent(rawEvent, true)) {
                    // Never allow a swallowed SDL_KEYUP to leave movement/kick stuck in rawPhysicalMask
                    if (event.type == SDL_KEYUP) {
                        const auto& cfg = AppConfig::get();
                        const SDL_Keycode sym = AppConfig::resolveKeycode(event.key.keysym);
                        if (AppConfig::keyMatchesAny(sym, cfg.keyMoveUp, cfg.keyMoveUpAlt)) rawPhysicalMask &= ~1u;
                        if (AppConfig::keyMatchesAny(sym, cfg.keyMoveDown, cfg.keyMoveDownAlt)) rawPhysicalMask &= ~2u;
                        if (AppConfig::keyMatchesAny(sym, cfg.keyMoveLeft, cfg.keyMoveLeftAlt)) rawPhysicalMask &= ~4u;
                        if (AppConfig::keyMatchesAny(sym, cfg.keyMoveRight, cfg.keyMoveRightAlt)) rawPhysicalMask &= ~8u;
                        if (AppConfig::keyMatchesAny(sym, cfg.keyKick, cfg.keyKickAlt1, cfg.keyKickAlt2, cfg.keyKickAlt3)) rawPhysicalMask &= ~16u;
                        currentKeyMask = resolveSOCD(rawPhysicalMask);
                    }
                    continue;
                }
            }

            if (event.type == SDL_MOUSEBUTTONDOWN && event.button.button == SDL_BUTTON_LEFT) {
                auto w = (state == AppState::Multiplayer) ? client.getAuthoritativeWorld() : sandboxWorld;
                if (w) {
                    uint32_t myId = (state == AppState::Multiplayer) ? client.getPlayerId() : 1;
                    bool isSandbox = (state == AppState::Sandbox);
                    auto act = gameRenderer.handleOverlayClick(event.button.x, event.button.y, screenW, screenH, *w, myId, isSandbox);
                    if (act != OverlayAction::None) {
                        handleOverlayAction(act);
                        continue;
                    }
                    if (gameRenderer.assistant.manualTriggerEnabled && !gameRenderer.isChatOpen) {
                        gameRenderer.assistant.manualTriggerPoint = gameRenderer.screenToWorld(
                            Vec2(static_cast<double>(event.button.x), static_cast<double>(event.button.y)), screenW, screenH);
                        gameRenderer.assistant.manualTriggerHasPoint = true;
                    }
                }
            } else if (event.type == SDL_MOUSEBUTTONDOWN && event.button.button == SDL_BUTTON_RIGHT) {
                if (gameRenderer.assistant.manualTriggerEnabled && !gameRenderer.isChatOpen) {
                    gameRenderer.assistant.manualTriggerHasPoint = false;
                    gameRenderer.assistant.manualTriggerAligned = false;
                }
            } else if (event.type == SDL_MOUSEMOTION && (event.motion.state & SDL_BUTTON_LMASK) != 0) {
                auto act = gameRenderer.handleOverlayDrag(event.motion.x, event.motion.y, screenW, screenH);
                if (act != OverlayAction::None) {
                    handleOverlayAction(act);
                    continue;
                }
            }

            if (gameRenderer.isChatOpen) {
                if (event.type == SDL_TEXTINPUT) {
                    if (gameRenderer.chatInputBuffer.size() < 140) {
                        gameRenderer.chatInputBuffer += event.text.text;
                    }
                } else if (event.type == SDL_KEYDOWN) {
                    if ((event.key.keysym.sym == SDLK_RETURN || event.key.keysym.sym == SDLK_KP_ENTER) && event.key.repeat == 0) {
                        if (gameRenderer.hasChatAutocomplete()) {
                            gameRenderer.acceptChatAutocomplete();
                            continue;
                        }
                        if (!gameRenderer.chatInputBuffer.empty()) {
                            const std::string& msg = gameRenderer.chatInputBuffer;
                            bool handledLocalCmd = false;
                            if (msg.rfind("/extrapolation", 0) == 0 || msg.rfind("/extrap", 0) == 0) {
                                size_t sp = msg.find(' ');
                                if (sp != std::string::npos) {
                                    try {
                                        int val = std::clamp(std::stoi(msg.substr(sp + 1)), -200, 500);
                                        gameRenderer.settings.extrapolationMs = val;
                                        client.setExtrapolationMs(val);
                                        gameRenderer.addAnnouncement("Extrapolation set to " + std::to_string(val) + " ms", 0x70E6FF, 1);
                                        handledLocalCmd = true;
                                    } catch (...) {}
                                }
                            } else if (msg.rfind("/handicap", 0) == 0) {
                                size_t sp = msg.find(' ');
                                if (sp != std::string::npos) {
                                    try {
                                        int val = std::clamp(std::stoi(msg.substr(sp + 1)), 0, 300);
                                        gameRenderer.settings.handicapMs = val;
                                        client.setHandicapMs(val);
                                        gameRenderer.addAnnouncement("Ping Handicap set to " + std::to_string(val) + " ms", 0x70E6FF, 1);
                                        handledLocalCmd = true;
                                    } catch (...) {}
                                }
                            } else if (msg.rfind("/avatar", 0) == 0) {
                                size_t sp = msg.find(' ');
                                if (sp != std::string::npos && sp + 1 < msg.size()) {
                                    std::string av = FontRenderer::clipUTF8Codepoints(msg.substr(sp + 1), 2);
                                    gameRenderer.settings.avatarAnimEnabled = false;
                                    browser.setPlayerAvatar(av);
                                    if (state == AppState::Multiplayer) client.setAvatar(av);
                                    else if (sandboxWorld) {
                                        if (auto* p = sandboxWorld->getPlayer(1)) p->avatar = av;
                                    }
                                    gameRenderer.addAnnouncement("Avatar set to: " + av, 0xFFE270, 1);
                                    syncSettingsToConfig();
                                    handledLocalCmd = true;
                                }
                            } else if (msg.rfind("/avanim", 0) == 0) {
                                std::vector<std::string> tokens;
                                {
                                    std::string cur;
                                    for (char ch : msg) {
                                        if (ch == ' ') {
                                            if (!cur.empty()) { tokens.push_back(cur); cur.clear(); }
                                        } else {
                                            cur.push_back(ch);
                                        }
                                    }
                                    if (!cur.empty()) tokens.push_back(cur);
                                }
                                auto& st = gameRenderer.settings;
                                if (tokens.size() == 1) {
                                    st.avatarAnimEnabled = !st.avatarAnimEnabled;
                                    gameRenderer.addAnnouncement(
                                        st.avatarAnimEnabled
                                            ? (std::string("Avatar Anim: ON — ") + EsportsSettings::getAvatarAnimPresetName(st.avatarAnimPreset))
                                            : "Avatar Anim: OFF",
                                        st.avatarAnimEnabled ? 0x34D399 : 0x94A3B8, 1);
                                } else if (tokens[1] == "off") {
                                    st.avatarAnimEnabled = false;
                                    gameRenderer.addAnnouncement("Avatar Anim: OFF", 0x94A3B8, 1);
                                } else if (tokens[1] == "moon" || tokens[1] == "cycle") {
                                    st.avatarAnimPreset = 0; st.avatarAnimEnabled = true;
                                    gameRenderer.addAnnouncement("Avatar Anim: Moon Cycle", 0x34D399, 1);
                                } else if (tokens[1] == "sweep" || tokens[1] == "knight") {
                                    st.avatarAnimPreset = 1; st.avatarAnimEnabled = true;
                                    gameRenderer.addAnnouncement("Avatar Anim: Moon Sweep (Back & Forth)", 0x34D399, 1);
                                } else if (tokens[1] == "pulse") {
                                    st.avatarAnimPreset = 2; st.avatarAnimEnabled = true;
                                    gameRenderer.addAnnouncement("Avatar Anim: Moon Pulse (Dark <-> Full)", 0x34D399, 1);
                                } else if (tokens[1] == "faces") {
                                    st.avatarAnimPreset = 3; st.avatarAnimEnabled = true;
                                    gameRenderer.addAnnouncement("Avatar Anim: Moon Faces (🌜🌚🌛🌝)", 0x34D399, 1);
                                } else if (tokens[1] == "scan" || tokens[1] == "scanner") {
                                    st.avatarAnimPreset = 4; st.avatarAnimEnabled = true;
                                    gameRenderer.addAnnouncement("Avatar Anim: Scanner Bar", 0x34D399, 1);
                                } else if (tokens[1] == "point" || tokens[1] == "pointer") {
                                    st.avatarAnimPreset = 5; st.avatarAnimEnabled = true;
                                    gameRenderer.addAnnouncement("Avatar Anim: Pointer Spin (👆👉👇👈)", 0x34D399, 1);
                                } else if (tokens[1] == "count" || tokens[1] == "fingers") {
                                    st.avatarAnimPreset = 6; st.avatarAnimEnabled = true;
                                    gameRenderer.addAnnouncement("Avatar Anim: Finger Count (✊☝️✌️🤟🖖🖐️)", 0x34D399, 1);
                                } else if (tokens[1] == "smile") {
                                    st.avatarAnimPreset = 7; st.avatarAnimEnabled = true;
                                    gameRenderer.addAnnouncement("Avatar Anim: Smile (😀😃😄😁😆😉)", 0x34D399, 1);
                                } else if (tokens[1] == "wave") {
                                    st.avatarAnimPreset = 8; st.avatarAnimEnabled = true;
                                    gameRenderer.addAnnouncement("Avatar Anim: Hand Wave (👋🤚✋🖐️✋🤚)", 0x34D399, 1);
                                } else if (tokens[1] == "hands" || tokens[1] == "hand") {
                                    st.avatarAnimPreset = 9; st.avatarAnimEnabled = true;
                                    gameRenderer.addAnnouncement("Avatar Anim: Hands (20 Emojis)", 0x34D399, 1);
                                } else if (tokens[1] == "kurd" || tokens[1] == "kurdistan") {
                                    st.avatarAnimPreset = 10; st.avatarAnimEnabled = true;
                                    gameRenderer.addAnnouncement("Avatar Anim: Kurdistan (🔴☀️🟢)", 0x34D399, 1);
                                } else if (tokens[1] == "earth" || tokens[1] == "globe") {
                                    st.avatarAnimPreset = 11; st.avatarAnimEnabled = true;
                                    gameRenderer.addAnnouncement("Avatar Anim: Earth (🌍🌎🌏)", 0x34D399, 1);
                                } else if (tokens[1] == "arrows" || tokens[1] == "spin") {
                                    st.avatarAnimPreset = 12; st.avatarAnimEnabled = true;
                                    gameRenderer.addAnnouncement("Avatar Anim: Arrows Spin (⬆️↗️➡️↘️⬇️↙️⬅️↖️)", 0x34D399, 1);
                                } else if (tokens[1] == "move" || tokens[1] == "dir") {
                                    st.avatarAnimPreset = 13; st.avatarAnimEnabled = true;
                                    gameRenderer.addAnnouncement("Avatar Anim: Arrows Follow Movement", 0x34D399, 1);
                                } else if (tokens[1] == "rev" || tokens[1] == "reverse") {
                                    st.avatarAnimPreset = 14; st.avatarAnimEnabled = true;
                                    gameRenderer.addAnnouncement("Avatar Anim: Arrows Reversed Movement (Troll)", 0x34D399, 1);
                                } else if (tokens[1] == "bounce") {
                                    st.avatarAnimPingPong = !st.avatarAnimPingPong;
                                    gameRenderer.addAnnouncement(st.avatarAnimPingPong ? "Avatar Anim Bounce: ON (↔)" : "Avatar Anim Bounce: OFF (Loop)", 0x38BDF8, 1);
                                } else if (tokens.size() == 2 && (std::isdigit(static_cast<unsigned char>(tokens[1][0])) || tokens[1][0] == '.')) {
                                    try {
                                        float sec = std::stof(tokens[1]);
                                        st.avatarAnimIntervalMs = std::clamp(static_cast<int>(std::round(sec * 1000.0f)), 100, 10000);
                                        char ibuf[48];
                                        std::snprintf(ibuf, sizeof(ibuf), "Avatar Anim Speed: %.1fs", st.avatarAnimIntervalMs / 1000.0f);
                                        gameRenderer.addAnnouncement(ibuf, 0x38BDF8, 1);
                                    } catch (...) {}
                                } else if (tokens.size() >= 3) {
                                    st.avatarAnimCustomFrames.clear();
                                    for (size_t i = 1; i < tokens.size(); ++i) {
                                        st.avatarAnimCustomFrames.push_back(FontRenderer::clipUTF8Codepoints(tokens[i], 2));
                                    }
                                    st.avatarAnimPreset = 15;
                                    st.avatarAnimEnabled = true;
                                    avatarAnimLastPreset = -1; // force restart on new custom sequence
                                    gameRenderer.addAnnouncement("Avatar Anim: Custom (" + std::to_string(st.avatarAnimCustomFrames.size()) + " frames)", 0x34D399, 1);
                                }
                                syncSettingsToConfig();
                                handledLocalCmd = true;
                            } else if (msg.rfind("/fakeping", 0) == 0 || msg.rfind("/fp", 0) == 0) {
                                std::vector<std::string> tokens;
                                {
                                    std::string cur;
                                    for (char ch : msg) {
                                        if (ch == ' ') {
                                            if (!cur.empty()) { tokens.push_back(cur); cur.clear(); }
                                        } else {
                                            cur.push_back(ch);
                                        }
                                    }
                                    if (!cur.empty()) tokens.push_back(cur);
                                }
                                auto parseFakePingU32 = [](const std::string& s) -> uint32_t {
                                    if (!s.empty() && s[0] == '-') {
                                        long long v = std::stoll(s);
                                        if (v < static_cast<long long>(INT32_MIN)) v = static_cast<long long>(INT32_MIN);
                                        return static_cast<uint32_t>(static_cast<int32_t>(v));
                                    }
                                    unsigned long long v = std::stoull(s);
                                    if (v > static_cast<unsigned long long>(UINT32_MAX)) return UINT32_MAX;
                                    return static_cast<uint32_t>(v);
                                };
                                if (tokens.size() <= 1 || tokens[1] == "off" || tokens[1] == "reset" || tokens[1] == "none") {
                                    client.setFakePingMs(std::nullopt);
                                    gameRenderer.addAnnouncement("Fake Ping: OFF (usage: /fp -69 | /fp flash [-69 666 420] | /fp rand [min max] | /fp wave [min max] | /fp count [start end] | /fp speed [ms])", 0x94A3B8, 1);
                                    handledLocalCmd = true;
                                } else if (tokens[1] == "flash" || tokens[1] == "flasher") {
                                    std::vector<uint32_t> seq;
                                    for (size_t i = 2; i < tokens.size(); ++i) {
                                        try { seq.push_back(parseFakePingU32(tokens[i])); } catch (...) {}
                                    }
                                    if (seq.empty()) seq = {9999, 666, 420, 69};
                                    client.setFakePingFlash(seq);
                                    std::string listStr;
                                    for (size_t i = 0; i < seq.size(); ++i) {
                                        if (i > 0) listStr += " -> ";
                                        listStr += std::to_string(static_cast<int32_t>(seq[i]));
                                    }
                                    gameRenderer.addAnnouncement("Fake Ping FLASHER: " + listStr, 0xFACC15, 1);
                                    handledLocalCmd = true;
                                } else if (tokens[1] == "rand" || tokens[1] == "random") {
                                    uint32_t lo = 10, hi = 999;
                                    try {
                                        if (tokens.size() >= 3) lo = parseFakePingU32(tokens[2]);
                                        if (tokens.size() >= 4) hi = parseFakePingU32(tokens[3]);
                                    } catch (...) {}
                                    client.setFakePingRange(HaxballClient::FakePingMode::Random, lo, hi);
                                    gameRenderer.addAnnouncement("Fake Ping RANDOM: " + std::to_string(static_cast<int32_t>(lo)) + " .. " + std::to_string(static_cast<int32_t>(hi)) + " ms", 0xFACC15, 1);
                                    handledLocalCmd = true;
                                } else if (tokens[1] == "wave") {
                                    uint32_t lo = 10, hi = 500;
                                    try {
                                        if (tokens.size() >= 3) lo = parseFakePingU32(tokens[2]);
                                        if (tokens.size() >= 4) hi = parseFakePingU32(tokens[3]);
                                    } catch (...) {}
                                    client.setFakePingRange(HaxballClient::FakePingMode::Wave, lo, hi);
                                    gameRenderer.addAnnouncement("Fake Ping WAVE: " + std::to_string(static_cast<int32_t>(lo)) + " <-> " + std::to_string(static_cast<int32_t>(hi)) + " ms", 0x38BDF8, 1);
                                    handledLocalCmd = true;
                                } else if (tokens[1] == "count") {
                                    uint32_t lo = 0, hi = 1000;
                                    try {
                                        if (tokens.size() >= 3) lo = parseFakePingU32(tokens[2]);
                                        if (tokens.size() >= 4) hi = parseFakePingU32(tokens[3]);
                                    } catch (...) {}
                                    client.setFakePingRange(HaxballClient::FakePingMode::Count, lo, hi);
                                    gameRenderer.addAnnouncement("Fake Ping COUNT: " + std::to_string(static_cast<int32_t>(lo)) + " -> " + std::to_string(static_cast<int32_t>(hi)) + " ms", 0x34D399, 1);
                                    handledLocalCmd = true;
                                } else if (tokens[1] == "speed" && tokens.size() >= 3) {
                                    try {
                                        int spd = std::clamp(std::stoi(tokens[2]), 150, 2000);
                                        client.setFakePingIntervalMs(spd);
                                        gameRenderer.addAnnouncement("Fake Ping Speed: " + std::to_string(spd) + " ms", 0x38BDF8, 1);
                                        handledLocalCmd = true;
                                    } catch (...) {}
                                } else {
                                    try {
                                        uint32_t val = parseFakePingU32(tokens[1]);
                                        client.setFakePingMs(val);
                                        gameRenderer.addAnnouncement("Fake Ping set to: " + std::to_string(static_cast<int32_t>(val)) + " ms (visible to everyone, 0 real lag)", 0xFACC15, 1);
                                        handledLocalCmd = true;
                                    } catch (...) {}
                                }
                            } else if (msg == "/clear") {
                                gameRenderer.clearChat();
                                handledLocalCmd = true;
                            } else if (msg.rfind("/chatpos", 0) == 0) {
                                int nextPos = (gameRenderer.chatPosition + 1) % 4;
                                if (msg.find("bl") != std::string::npos) nextPos = 0;
                                else if (msg.find("tl") != std::string::npos) nextPos = 1;
                                else if (msg.find("br") != std::string::npos) nextPos = 2;
                                else if (msg.find("tr") != std::string::npos) nextPos = 3;
                                gameRenderer.chatPosition = nextPos;
                                syncSettingsToConfig();
                                static constexpr const char* kPosNames[4] = {"Bottom-Left", "Top-Left", "Bottom-Right", "Top-Right"};
                                gameRenderer.addAnnouncement(std::string("Chat Position: ") + kPosNames[nextPos], 0x38BDF8, 1);
                                handledLocalCmd = true;
                            } else if (msg.rfind("/slidelog", 0) == 0) {
                                bool clearF = (msg.find("clear") != std::string::npos);
                                bool nextState = clearF ? true : !client.isSlideLogEnabled();
                                client.setSlideLogEnabled(nextState, clearF);
                                gameRenderer.addAnnouncement(
                                    nextState
                                        ? (clearF ? "Slide WebRTC Monitor: CLEARED & ON (slide_telemetry.log)" : "Slide WebRTC Monitor: ON (writing slide_telemetry.log)")
                                        : "Slide WebRTC Monitor: OFF",
                                    nextState ? 0x34D399 : 0x94A3B8, 1);
                                handledLocalCmd = true;
                            } else if (msg.rfind("/preticks", 0) == 0) {
                                size_t sp = msg.find(' ');
                                if (sp != std::string::npos) {
                                    try {
                                        int v = std::clamp(std::stoi(msg.substr(sp + 1)), 0, 40);
                                        gameRenderer.assistant.rsSlidePreTicks = v;
                                        gameRenderer.addAnnouncement("Slide Pre-Charge Ticks: " + std::to_string(v) + (v == 0 ? " (OFF)" : " ticks"), 0x38BDF8, 1);
                                        handledLocalCmd = true;
                                    } catch (...) {}
                                }
                            } else if (msg.rfind("/slideticks", 0) == 0) {
                                size_t sp = msg.find(' ');
                                if (sp != std::string::npos) {
                                    try {
                                        int v = std::clamp(std::stoi(msg.substr(sp + 1)), 10, 50);
                                        gameRenderer.assistant.rsSlideFollowTicks = v;
                                        gameRenderer.addAnnouncement("Slide #2 Follow-Up Ticks: " + std::to_string(v) + " ticks", 0x38BDF8, 1);
                                        handledLocalCmd = true;
                                    } catch (...) {}
                                }
                            } else if (msg == "/antiop" || msg == "/antiopmode") {
                                gameRenderer.assistant.antiOpMode = !gameRenderer.assistant.antiOpMode;
                                client.setAntiOpMode(gameRenderer.assistant.antiOpMode);
        client.setSplitExtrap(gameRenderer.settings.splitExtrapEnabled);
        client.setVisualErrorSmooth(gameRenderer.settings.visualErrorSmoothEnabled);
        client.setTightClockSync(gameRenderer.settings.tightClockSyncEnabled);
                                syncSettingsToConfig();
                                gameRenderer.addAnnouncement(
                                    gameRenderer.assistant.antiOpMode
                                        ? "Anti-OPMode: ON (opponents rendered smoothly at 0ms while you keep high extrap)"
                                        : "Anti-OPMode: OFF",
                                    gameRenderer.assistant.antiOpMode ? 0x34D399 : 0x94A3B8, 1);
                                handledLocalCmd = true;
                            } else if (msg.rfind("/gamble", 0) == 0 || msg.rfind("/gb", 0) == 0 || msg.rfind("/spin", 0) == 0) {
                                std::vector<std::string> tokens;
                                {
                                    std::string cur;
                                    for (char ch : msg) {
                                        if (ch == ' ') {
                                            if (!cur.empty()) { tokens.push_back(cur); cur.clear(); }
                                        } else {
                                            cur.push_back(ch);
                                        }
                                    }
                                    if (!cur.empty()) tokens.push_back(cur);
                                }
                                auto& gb = gameRenderer.gambleBot;
                                bool isSpinCmd = (msg.rfind("/spin", 0) == 0);
                                if (isSpinCmd) {
                                    gb.setGameType(AutoGambleBot::GameType::Spin);
                                }
                                if (tokens.size() == 1) {
                                    gb.toggle();
                                } else {
                                    std::string sub = AutoGambleBot::toLower(tokens[1]);
                                    if (sub == "off" || sub == "stop") {
                                        gb.stop();
                                    } else if (sub == "status" || sub == "stats") {
                                        gameRenderer.addAnnouncement(
                                            std::string("🎰 ") + gb.getGameName() + " Bot: " + (gb.enabled ? "ON" : "OFF") +
                                            " (" + gb.getStrategyName() + ")" +
                                            " | Base: " + std::to_string(gb.baseBet) +
                                            " | Mult: " + AutoGambleBot::formatMult(gb.lossMultiplier) +
                                            " | Max: " + std::to_string(gb.getEffectiveMaxBet()) +
                                            (gb.gameType == AutoGambleBot::GameType::Roulette ? (" | Color: " + AutoGambleBot::toUpper(gb.color)) : "") +
                                            " | Delay: " + AutoGambleBot::formatFloat1(gb.delaySec) + "s | " +
                                            gb.formatSummary(),
                                            0x38BDF8, 1);
                                    } else if (sub == "reset") {
                                        gb.resetStats();
                                        gameRenderer.addAnnouncement("🎰 Gamble Bot stats reset (Next bet: " + std::to_string(gb.currentBet) + ")", 0x38BDF8, 1);
                                    } else if (sub == "help") {
                                        gameRenderer.addAnnouncement("🎰 /gamble [opt|rev|normal|auto|red|black|200|1.5x] | /spin [1000|opt|rev|normal|1.5x] | /gamble tp <5000> | sl <3000>", 0xFACC15, 1);
                                    } else if (sub == "mode" && tokens.size() >= 3) {
                                        std::string m = AutoGambleBot::toLower(tokens[2]);
                                        if (m == "spin" || m == "slots" || m == "slot") {
                                            gb.setGameType(AutoGambleBot::GameType::Spin);
                                            gameRenderer.addAnnouncement("🎰 Game set to SPIN (!spin, min 1000)", 0x34D399, 1);
                                        } else if (m == "roulette" || m == "wheel") {
                                            gb.setGameType(AutoGambleBot::GameType::Roulette);
                                            gameRenderer.addAnnouncement("🎰 Game set to ROULETTE (!gamble, min 200)", 0x34D399, 1);
                                        } else if (m == "opt" || m == "optimal" || m == "smart") {
                                            gb.setStrategy(AutoGambleBot::Strategy::Optimal);
                                            gameRenderer.addAnnouncement(std::string("🎰 Gamble Mode set to ") + gb.getStrategyName(), 0x34D399, 1);
                                        } else if (m == "rev" || m == "reverse" || m == "paroli") {
                                            gb.setStrategy(AutoGambleBot::Strategy::ReverseMartingale);
                                            gameRenderer.addAnnouncement(std::string("🎰 Gamble Mode set to ") + gb.getStrategyName(), 0x34D399, 1);
                                        } else {
                                            gb.setStrategy(AutoGambleBot::Strategy::Martingale);
                                            gameRenderer.addAnnouncement(std::string("🎰 Gamble Mode set to ") + gb.getStrategyName(), 0x34D399, 1);
                                        }
                                    } else if ((sub == "tp" || sub == "profit" || sub == "takeprofit") && tokens.size() >= 3) {
                                        try {
                                            gb.takeProfit = std::max(0, std::stoi(tokens[2]));
                                            gameRenderer.addAnnouncement(
                                                gb.takeProfit > 0
                                                    ? ("🎰 Take-Profit target set to +" + std::to_string(gb.takeProfit))
                                                    : "🎰 Take-Profit target: OFF",
                                                0x34D399, 1);
                                        } catch (...) {}
                                    } else if ((sub == "sl" || sub == "stoploss") && tokens.size() >= 3) {
                                        try {
                                            gb.stopLoss = std::max(0, std::stoi(tokens[2]));
                                            gameRenderer.addAnnouncement(
                                                gb.stopLoss > 0
                                                    ? ("🎰 Stop-Loss limit set to -" + std::to_string(gb.stopLoss))
                                                    : "🎰 Stop-Loss limit: OFF",
                                                0x34D399, 1);
                                        } catch (...) {}
                                    } else if (sub == "base" && tokens.size() >= 3) {
                                        try {
                                            gb.setBaseBet(std::stoi(tokens[2]));
                                            gameRenderer.addAnnouncement("🎰 Base bet set to " + std::to_string(gb.baseBet), 0x34D399, 1);
                                        } catch (...) {}
                                    } else if ((sub == "mult" || sub == "multiplier" || sub == "x" || sub == "inc" || sub == "increase") && tokens.size() >= 3) {
                                        try {
                                            std::string s = AutoGambleBot::toLower(tokens[2]);
                                            if (!s.empty() && (s.back() == 'x')) s.pop_back();
                                            if (!s.empty() && (s.front() == 'x')) s.erase(s.begin());
                                            gb.setLossMultiplier(std::stof(s));
                                            gameRenderer.addAnnouncement("🎰 Bet multiplier set to " + AutoGambleBot::formatMult(gb.lossMultiplier), 0x34D399, 1);
                                        } catch (...) {}
                                    } else if (sub == "color" && tokens.size() >= 3) {
                                        gb.setColor(tokens[2]);
                                        gameRenderer.addAnnouncement("🎰 Bet color set to " + AutoGambleBot::toUpper(gb.color), 0x34D399, 1);
                                    } else if (sub == "delay" && tokens.size() >= 3) {
                                        try {
                                            gb.setDelaySec(std::stof(tokens[2]));
                                            gameRenderer.addAnnouncement("🎰 Gamble delay set to " + AutoGambleBot::formatFloat1(gb.delaySec) + "s", 0x34D399, 1);
                                        } catch (...) {}
                                    } else if (sub == "max" && tokens.size() >= 3) {
                                        try {
                                            gb.setMaxBet(std::stoi(tokens[2]));
                                            gameRenderer.addAnnouncement("🎰 Max bet cap set to " + std::to_string(gb.getEffectiveMaxBet()) + " (server max 10000)", 0x34D399, 1);
                                        } catch (...) {}
                                    } else {
                                        // Flexible start syntax: /gamble or /spin [opt|rev|normal|flat] [auto|red|black] [bet] [1.5x]
                                        if (!isSpinCmd) {
                                            gb.setGameType(AutoGambleBot::GameType::Roulette);
                                        }
                                        size_t startIdx = (sub == "start" || sub == "on") ? 2 : 1;
                                        for (size_t i = startIdx; i < tokens.size(); ++i) {
                                            std::string tk = AutoGambleBot::toLower(tokens[i]);
                                            if (tk == "spin" || tk == "slots" || tk == "slot") {
                                                gb.setGameType(AutoGambleBot::GameType::Spin);
                                            } else if (tk == "roulette" || tk == "wheel") {
                                                gb.setGameType(AutoGambleBot::GameType::Roulette);
                                            } else if (tk == "auto" || tk == "a" || tk == "red" || tk == "r" || tk == "black" || tk == "b") {
                                                gb.setColor(tk);
                                            } else if (tk == "flat") {
                                                gb.setStrategy(AutoGambleBot::Strategy::ReverseMartingale);
                                                gb.setLossMultiplier(1.0f);
                                            } else if (tk == "opt" || tk == "optimal" || tk == "smart") {
                                                gb.setStrategy(AutoGambleBot::Strategy::Optimal);
                                            } else if (tk == "rev" || tk == "reverse" || tk == "paroli") {
                                                gb.setStrategy(AutoGambleBot::Strategy::ReverseMartingale);
                                            } else if (tk == "normal" || tk == "martingale" || tk == "mart") {
                                                gb.setStrategy(AutoGambleBot::Strategy::Martingale);
                                            } else if ((!tk.empty() && (tk.back() == 'x' || tk.front() == 'x')) || tk.find('.') != std::string::npos) {
                                                try {
                                                    std::string s = tk;
                                                    if (!s.empty() && s.back() == 'x') s.pop_back();
                                                    if (!s.empty() && s.front() == 'x') s.erase(s.begin());
                                                    gb.setLossMultiplier(std::stof(s));
                                                } catch (...) {}
                                            } else {
                                                try {
                                                    int val = std::stoi(tk);
                                                    if (val > 0) gb.setBaseBet(val);
                                                } catch (...) {}
                                            }
                                        }
                                        gb.start();
                                    }
                                }
                                std::string notice;
                                uint32_t noticeCol = 0xFACC15;
                                if (gb.consumeNotice(notice, noticeCol)) {
                                    gameRenderer.addAnnouncement(notice, noticeCol, 1);
                                }
                                handledLocalCmd = true;
                            } else if (msg.rfind("/ragequit", 0) == 0 || msg.rfind("/rq", 0) == 0) {
                                std::string farewell = "bye";
                                size_t sp = msg.find(' ');
                                if (sp != std::string::npos && sp + 1 < msg.size()) {
                                    farewell = msg.substr(sp + 1);
                                }
                                if (state == AppState::Multiplayer) {
                                    client.sendChat(farewell);
                                    leaveToBrowser();
                                } else {
                                    leaveToBrowser();
                                }
                                handledLocalCmd = true;
                            }
                            if (!handledLocalCmd) {
                                if (state == AppState::Multiplayer) {
                                    client.sendChat(msg);
                                } else {
                                    gameRenderer.addChatMessage(browser.getPlayerName(), msg, 0xFF9E8A, 1);
                                    triggerSandboxGamble(msg);
                                }
                            }
                            gameRenderer.chatInputBuffer.clear();
                        }
                        gameRenderer.isChatOpen = false;
                        gameRenderer.chatScrollOffset = 0;
                        if (state == AppState::Multiplayer) {
                            client.sendChatIndicator(gameRenderer.assistant.fakeTypingActive);
                        }
                    } else if (event.key.keysym.sym == SDLK_ESCAPE) {
                        gameRenderer.isChatOpen = false;
                        gameRenderer.chatScrollOffset = 0;
                        if (state == AppState::Multiplayer) {
                            client.sendChatIndicator(gameRenderer.assistant.fakeTypingActive);
                        }
                    } else if (event.key.keysym.sym == SDLK_BACKSPACE && !gameRenderer.chatInputBuffer.empty()) {
                        bool ctrlHeld = (SDL_GetModState() & (KMOD_CTRL | KMOD_GUI)) != 0;
                        if (ctrlHeld) {
                            deletePreviousWordUTF8(gameRenderer.chatInputBuffer);
                        } else {
                            std::string& s = gameRenderer.chatInputBuffer;
                            while (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xC0) == 0x80) {
                                s.pop_back();
                            }
                            if (!s.empty()) s.pop_back();
                        }
                    } else if (event.key.keysym.sym == SDLK_v && (SDL_GetModState() & (KMOD_CTRL | KMOD_GUI))) {
                        if (SDL_HasClipboardText()) {
                            char* clip = SDL_GetClipboardText();
                            if (clip) {
                                gameRenderer.chatInputBuffer += clip;
                                if (gameRenderer.chatInputBuffer.size() > 140) {
                                    gameRenderer.chatInputBuffer = gameRenderer.chatInputBuffer.substr(0, 140);
                                }
                                SDL_free(clip);
                            }
                        }
                    } else if (event.key.keysym.sym == SDLK_PAGEUP) {
                        gameRenderer.scrollChat(5);
                    } else if (event.key.keysym.sym == SDLK_PAGEDOWN) {
                        gameRenderer.scrollChat(-5);
                    } else if (event.key.keysym.sym == SDLK_TAB) {
                        if (gameRenderer.hasChatAutocomplete()) {
                            bool shiftHeld = (SDL_GetModState() & KMOD_SHIFT) != 0;
                            gameRenderer.moveChatAutocomplete(shiftHeld ? -1 : 1);
                        }
                    } else if (event.key.keysym.sym == SDLK_UP) {
                        if (gameRenderer.hasChatAutocomplete()) {
                            gameRenderer.moveChatAutocomplete(-1);
                        } else {
                            gameRenderer.scrollChat(1);
                        }
                    } else if (event.key.keysym.sym == SDLK_DOWN) {
                        if (gameRenderer.hasChatAutocomplete()) {
                            gameRenderer.moveChatAutocomplete(1);
                        } else {
                            gameRenderer.scrollChat(-1);
                        }
                    } else if (event.key.keysym.sym == SDLK_HOME && (SDL_GetModState() & (KMOD_CTRL | KMOD_GUI))) {
                        gameRenderer.scrollChat(999);
                    } else if (event.key.keysym.sym == SDLK_END && (SDL_GetModState() & (KMOD_CTRL | KMOD_GUI))) {
                        gameRenderer.chatScrollOffset = 0;
                    }
                } else if (event.type == SDL_MOUSEWHEEL) {
                    if (event.wheel.y > 0) {
                        gameRenderer.scrollChat(2);
                    } else if (event.wheel.y < 0) {
                        gameRenderer.scrollChat(-2);
                    }
                }
            } else {
                // Active Gameplay & Esports Hotkeys
                if (event.type == SDL_KEYDOWN) {
                    const SDL_Keycode resolvedSym = AppConfig::resolveKeycode(event.key.keysym);
                    // Inline x88 HUD keyboard editing (Ctrl/Alt + feature key + Arrow keys)
                    if (!gameRenderer.showSettingsPanel && cockpitMenu.isInitialized()) {
                        auto wPtr = (state == AppState::Multiplayer) ? client.getAuthoritativeWorld() : sandboxWorld;
                        OverlayAction x88Act = OverlayAction::None;
                        if (cockpitMenu.handleX88KeyDown(
                                resolvedSym,
                                static_cast<SDL_Keymod>(event.key.keysym.mod),
                                event.key.repeat != 0,
                                gameRenderer,
                                client,
                                wPtr.get(),
                                state == AppState::Multiplayer,
                                x88Act)) {
                            if (x88Act != OverlayAction::None) {
                                handleOverlayAction(x88Act);
                            }
                            continue;
                        }
                    }

                    uint32_t prevMask = currentKeyMask;
                    uint64_t nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now().time_since_epoch()).count();
                    int extrapStep = (SDL_GetModState() & KMOD_SHIFT) ? 25 : 5;
                    const auto& cfg = AppConfig::get();
                    const SDL_Keycode sym = resolvedSym;
                    const bool isNewPress = (event.key.repeat == 0);

                    // 1. Movement & Kick (supports multiple bindings + full rebinding/unbinding!)
                    bool handledCore = false;
                    if (AppConfig::keyMatchesAny(sym, cfg.keyMoveUp, cfg.keyMoveUpAlt)) {
                        if (!(rawPhysicalMask & 1u)) {
                            pressTimeUp = nowNs;
                            if ((rawPhysicalMask & 2u) && cfg.socdDelayTicks > 0) {
                                socdHoldTicksRemainingY = cfg.socdDelayTicks;
                            }
                        }
                        rawPhysicalMask |= 1u;
                        handledCore = true;
                    }
                    if (AppConfig::keyMatchesAny(sym, cfg.keyMoveDown, cfg.keyMoveDownAlt)) {
                        if (!(rawPhysicalMask & 2u)) {
                            pressTimeDown = nowNs;
                            if ((rawPhysicalMask & 1u) && cfg.socdDelayTicks > 0) {
                                socdHoldTicksRemainingY = cfg.socdDelayTicks;
                            }
                        }
                        rawPhysicalMask |= 2u;
                        handledCore = true;
                    }
                    if (AppConfig::keyMatchesAny(sym, cfg.keyMoveLeft, cfg.keyMoveLeftAlt)) {
                        if (!(rawPhysicalMask & 4u)) {
                            pressTimeLeft = nowNs;
                            if ((rawPhysicalMask & 8u) && cfg.socdDelayTicks > 0) {
                                socdHoldTicksRemainingX = cfg.socdDelayTicks;
                            }
                        }
                        rawPhysicalMask |= 4u;
                        handledCore = true;
                    }
                    if (AppConfig::keyMatchesAny(sym, cfg.keyMoveRight, cfg.keyMoveRightAlt)) {
                        if (!(rawPhysicalMask & 8u)) {
                            pressTimeRight = nowNs;
                            if ((rawPhysicalMask & 4u) && cfg.socdDelayTicks > 0) {
                                socdHoldTicksRemainingX = cfg.socdDelayTicks;
                            }
                        }
                        rawPhysicalMask |= 8u;
                        handledCore = true;
                    }
                    if (AppConfig::keyMatchesAny(sym, cfg.keyKick, cfg.keyKickAlt1, cfg.keyKickAlt2, cfg.keyKickAlt3)) {
                        rawPhysicalMask |= 16u;
                        handledCore = true;
                    }

                    // 2. Chat, Lobby, Menu, Assists, Hold Tech, Macros, Camera & Network
                    if (!handledCore) {
                        if (isNewPress && (AppConfig::keyMatchesAny(sym, cfg.keyChat, cfg.keyChatAlt) || sym == SDLK_KP_ENTER)) {
                            if (!gameRenderer.assistant.fakeTypingActive) {
                                rawPhysicalMask = 0;
                                currentKeyMask = 0;
                                socdHoldTicksRemainingX = 0;
                                socdHoldTicksRemainingY = 0;
                                gameRenderer.assistant.holdingRealShotKey = false;
                                gameRenderer.assistant.holdingSlowKey = false;
                                gameRenderer.assistant.holdingShakeKey = false;
                                gameRenderer.assistant.holdingOrbitKey = false;
                                gameRenderer.assistant.holdingAxisAlignKey = false;
                                gameRenderer.assistant.holdingPlayerBlockKey = false;
                                gameRenderer.assistant.cancelMacros();
                                if (state == AppState::Multiplayer) {
                                    client.sendInput(0);
                                    client.sendChatIndicator(true);
                                }
                                gameRenderer.isChatOpen = true;
                            }
                        } else if (AppConfig::keyMatches(sym, cfg.keyRealShot)) {
                            gameRenderer.assistant.holdingRealShotKey = true;
                        } else if (AppConfig::keyMatches(sym, cfg.keySlowMove)) {
                            gameRenderer.assistant.holdingSlowKey = true;
                        } else if (AppConfig::keyMatches(sym, cfg.keyAutoShake)) {
                            gameRenderer.assistant.holdingShakeKey = true;
                        } else if (AppConfig::keyMatches(sym, cfg.keyBallOrbit)) {
                            gameRenderer.assistant.holdingOrbitKey = true;
                        } else if (AppConfig::keyMatches(sym, cfg.keyAxisAlign)) {
                            gameRenderer.assistant.holdingAxisAlignKey = true;
                        } else if (AppConfig::keyMatches(sym, cfg.keyPlayerBlock)) {
                            if (gameRenderer.assistant.playerBlockToggleMode) {
                                if (isNewPress) {
                                    gameRenderer.assistant.holdingPlayerBlockKey = !gameRenderer.assistant.holdingPlayerBlockKey;
                                    gameRenderer.addAnnouncement(
                                        gameRenderer.assistant.holdingPlayerBlockKey
                                            ? "Player Block: ON (Toggle)"
                                            : "Player Block: OFF",
                                        gameRenderer.assistant.holdingPlayerBlockKey ? 0x38BDF8 : 0x94A3B8, 1);
                                }
                            } else {
                                gameRenderer.assistant.holdingPlayerBlockKey = true;
                            }
                        } else if (AppConfig::keyMatches(sym, cfg.keyAutoCorner)) {
                            if (isNewPress) {
                                auto& a = gameRenderer.assistant;
                                if (a.isAutoCornerActive()) {
                                    a.cancelAutoCorner();
                                    gameRenderer.addAnnouncement("🎯 Auto Corner: CANCELLED", 0x94A3B8, 1);
                                } else {
                                    gameRenderer.showCornerPopup = !gameRenderer.showCornerPopup;
                                }
                            }
                        } else if (AppConfig::keyMatchesAny(sym, cfg.keyFastFake, cfg.keyFastFakeAlt)) {
                            if (sym == SDLK_p && (SDL_GetModState() & KMOD_SHIFT) != 0) {
                                if (state == AppState::Multiplayer) {
                                    if (client.isLocalAdmin()) client.pauseGame();
                                } else if (sandboxWorld) {
                                    sandboxWorld->pauseResumeGame(sandboxWorld->pauseTickCounter != 120);
                                }
                            } else {
                                gameRenderer.assistant.holdingFastFakeKey = true;
                            }
                        } else if (AppConfig::keyMatches(sym, cfg.keyFakeTyping)) {
                            if (isNewPress) {
                                gameRenderer.assistant.fakeTypingActive = !gameRenderer.assistant.fakeTypingActive;
                                if (state == AppState::Multiplayer) {
                                    client.sendChatIndicator(gameRenderer.assistant.fakeTypingActive);
                                }
                                gameRenderer.addAnnouncement(
                                    gameRenderer.assistant.fakeTypingActive
                                        ? "💬 Fake Typing Troll: ACTIVE (Showing '...' to everyone while you play!)"
                                        : "💬 Fake Typing Troll: OFF",
                                    gameRenderer.assistant.fakeTypingActive ? 0x38BDF8 : 0x94A3B8, 1);
                                syncSettingsToConfig();
                            }
                        } else if (AppConfig::keyMatches(sym, cfg.keyTypingSpam)) {
                            if (isNewPress) {
                                gameRenderer.assistant.typingSpamEnabled = !gameRenderer.assistant.typingSpamEnabled;
                                if (!gameRenderer.assistant.typingSpamEnabled && state == AppState::Multiplayer) {
                                    client.sendChatIndicator(gameRenderer.assistant.fakeTypingActive);
                                }
                                gameRenderer.addAnnouncement(
                                    gameRenderer.assistant.typingSpamEnabled
                                        ? "⚡ Typing Spammer: ACTIVE (Strobe flashing '...'!)"
                                        : "⚡ Typing Spammer: OFF",
                                    gameRenderer.assistant.typingSpamEnabled ? 0xFACC15 : 0x94A3B8, 1);
                                syncSettingsToConfig();
                            }
                        } else if (AppConfig::keyMatches(sym, cfg.keyAvatarSpam)) {
                            if (isNewPress) {
                                auto& a = gameRenderer.assistant;
                                a.orbitDirection = (a.orbitDirection >= 0) ? -1 : 1;
                                gameRenderer.addAnnouncement(
                                    a.orbitDirection > 0
                                        ? "🌙 Moon Orbit Direction: Counter-Clockwise (↺)"
                                        : "🌙 Moon Orbit Direction: Clockwise (↻)",
                                    0x38BDF8, 1);
                            }
                        } else if (AppConfig::keyMatches(sym, cfg.keyDribbleToggle)) {
                            if (isNewPress && state == AppState::Multiplayer) {
                                client.startInstaRejoin();
                            }
                        } else if (AppConfig::keyMatches(sym, cfg.keySlide)) {
                            if (isNewPress && gameRenderer.assistant.rsHelperEnabled) {
                                if (gameRenderer.assistant.rsSlideChainEnabled) {
                                    if (gameRenderer.assistant.rsDoubleSlideStage == 1 && !gameRenderer.assistant.rsComboSprintToSlide) {
                                        gameRenderer.assistant.cancelMacros();
                                        gameRenderer.addAnnouncement("👟 Double Slide Disarmed", 0x94A3B8, 1);
                                    } else if (!gameRenderer.assistant.isSlideMacroActive()) {
                                        gameRenderer.assistant.triggerDoubleSlideMacro(1, false);
                                        gameRenderer.addAnnouncement("👟 Double Slide ARMED — run at ball!", 0xFACC15, 1);
                                    }
                                } else {
                                    gameRenderer.assistant.triggerSlideMacro();
                                    gameRenderer.addAnnouncement("👟 Slide Triggered!", 0x34D399, 1);
                                }
                            }
                        } else if (AppConfig::keyMatchesAny(sym, cfg.keySprint, cfg.keySprintAlt)) {
                            if (isNewPress) {
                                if ((SDL_GetModState() & KMOD_SHIFT) || (!gameRenderer.assistant.rsRoomDetected && !gameRenderer.assistant.rsHelperEnabled)) {
                                    gameRenderer.settings.cameraMode = (gameRenderer.settings.cameraMode + 1) % 4;
                                } else if (gameRenderer.assistant.rsHelperEnabled) {
                                    gameRenderer.assistant.triggerSprintMacro();
                                    gameRenderer.addAnnouncement("⚡ Sprint Triggered!", 0xFACC15, 1);
                                } else {
                                    gameRenderer.settings.cameraMode = (gameRenderer.settings.cameraMode + 1) % 4;
                                }
                            }
                        } else if (AppConfig::keyMatches(sym, cfg.keyFakeToggle)) {
                            if (isNewPress) {
                                gameRenderer.assistant.fakeShotEnabled = !gameRenderer.assistant.fakeShotEnabled;
                                gameRenderer.addAnnouncement(gameRenderer.assistant.fakeShotEnabled ? "Fake Shot: ENABLED" : "Fake Shot: DISABLED", 0xFFB932, 1);
                                syncSettingsToConfig();
                            }
                        } else if (AppConfig::keyMatches(sym, cfg.keyAutoGoal)) {
                            if (isNewPress) {
                                gameRenderer.assistant.autoGoalEnabled = !gameRenderer.assistant.autoGoalEnabled;
                                syncSettingsToConfig();
                            }
                        } else if (AppConfig::keyMatches(sym, cfg.keyAnyGoal)) {
                            if (isNewPress) {
                                gameRenderer.assistant.autoGoalAnyGoal = !gameRenderer.assistant.autoGoalAnyGoal;
                                syncSettingsToConfig();
                            }
                        } else if (AppConfig::keyMatches(sym, cfg.keyAntiOpMode)) {
                            if (isNewPress) {
                                gameRenderer.assistant.antiOpMode = !gameRenderer.assistant.antiOpMode;
                                client.setAntiOpMode(gameRenderer.assistant.antiOpMode);
                                client.setSplitExtrap(gameRenderer.settings.splitExtrapEnabled);
                                client.setVisualErrorSmooth(gameRenderer.settings.visualErrorSmoothEnabled);
                                client.setTightClockSync(gameRenderer.settings.tightClockSyncEnabled);
                                syncSettingsToConfig();
                            }
                        } else if (AppConfig::keyMatches(sym, cfg.keyAntiFakeShot)) {
                            if (isNewPress) {
                                gameRenderer.assistant.antiFakeShotFilter = !gameRenderer.assistant.antiFakeShotFilter;
                                client.setAntiFakeShot(gameRenderer.assistant.antiFakeShotFilter);
                                syncSettingsToConfig();
                            }
                        } else if (AppConfig::keyMatches(sym, cfg.keyFirstTouchSoft)) {
                            if (isNewPress) {
                                gameRenderer.assistant.firstTouchCushionEnabled = !gameRenderer.assistant.firstTouchCushionEnabled;
                                syncSettingsToConfig();
                            }
                        } else if (AppConfig::keyMatches(sym, cfg.keyExtendFake)) {
                            if (isNewPress) {
                                gameRenderer.assistant.fakeShotExtendEnabled = !gameRenderer.assistant.fakeShotExtendEnabled;
                                syncSettingsToConfig();
                            }
                        } else if (AppConfig::keyMatches(sym, cfg.keyAutoSave)) {
                            if (isNewPress) {
                                gameRenderer.assistant.autoSaveEnabled = !gameRenderer.assistant.autoSaveEnabled;
                                syncSettingsToConfig();
                            }
                        } else if (AppConfig::keyMatches(sym, cfg.keySmartGk)) {
                            if (isNewPress) {
                                gameRenderer.assistant.smartGkEnabled = !gameRenderer.assistant.smartGkEnabled;
                                if (gameRenderer.assistant.smartGkEnabled) {
                                    gameRenderer.assistant.penaltyGkEnabled = false;
                                }
                                gameRenderer.addAnnouncement(
                                    gameRenderer.assistant.smartGkEnabled ? "🧠 Smart GK: ON" : "🧠 Smart GK: OFF",
                                    gameRenderer.assistant.smartGkEnabled ? 0x38BDF8 : 0x94A3B8, 1);
                            }
                        } else if (AppConfig::keyMatches(sym, cfg.keyPenaltyGk)) {
                            if (isNewPress) {
                                gameRenderer.assistant.penaltyGkEnabled = !gameRenderer.assistant.penaltyGkEnabled;
                                if (gameRenderer.assistant.penaltyGkEnabled) {
                                    gameRenderer.assistant.smartGkEnabled = false;
                                }
                                gameRenderer.addAnnouncement(
                                    gameRenderer.assistant.penaltyGkEnabled ? "🧤 Penalty GK Auto-Saver: ON" : "🧤 Penalty GK Auto-Saver: OFF",
                                    gameRenderer.assistant.penaltyGkEnabled ? 0x34D399 : 0x94A3B8, 1);
                            }
                        } else if (sym == SDLK_BACKSPACE && state == AppState::Sandbox && penaltyPracticeMode) {
                            if (isNewPress) resetPenaltyRound();
                        } else if (sym == SDLK_BACKSPACE && state == AppState::Sandbox && cornerPracticeMode) {
                            if (isNewPress) {
                                if (SDL_GetModState() & KMOD_SHIFT) {
                                    cornerPracticeTop = !cornerPracticeTop;
                                    gameRenderer.addAnnouncement(
                                        cornerPracticeTop ? "🚩 Corner Switched: TOP-RIGHT" : "🚩 Corner Switched: BOTTOM-RIGHT",
                                        0xFB923C, 1);
                                }
                                resetCornerRound();
                            }
                        } else if (AppConfig::keyMatches(sym, cfg.keyLobby)) {
                            if (isNewPress) {
                                gameRenderer.assistant.cancelMacros();
                                gameRenderer.showRoomMenu = !gameRenderer.showRoomMenu;
                            }
                        } else if (sym == SDLK_ESCAPE) {
                            if (isNewPress) {
                                gameRenderer.assistant.cancelMacros();
                                if (gameRenderer.showSettingsPanel) {
                                    gameRenderer.showSettingsPanel = false;
                                } else {
                                    gameRenderer.showRoomMenu = !gameRenderer.showRoomMenu;
                                }
                            }
                        } else if (AppConfig::keyMatches(sym, cfg.keyMenuToggle)) {
                            if (isNewPress) {
                                gameRenderer.showSettingsPanel = !gameRenderer.showSettingsPanel;
                            }
                        } else if (AppConfig::keyMatches(sym, cfg.keyTabNetwork)) {
                            if (isNewPress) {
                                if (gameRenderer.showSettingsPanel && gameRenderer.activeMenuTab == 0) {
                                    gameRenderer.showSettingsPanel = false;
                                } else {
                                    gameRenderer.showSettingsPanel = true;
                                    gameRenderer.activeMenuTab = 0;
                                }
                            }
                        } else if (AppConfig::keyMatches(sym, cfg.keyTabAssist)) {
                            if (isNewPress) {
                                if (gameRenderer.showSettingsPanel && gameRenderer.activeMenuTab == 1) {
                                    gameRenderer.showSettingsPanel = false;
                                } else {
                                    gameRenderer.showSettingsPanel = true;
                                    gameRenderer.activeMenuTab = 1;
                                }
                            }
                        } else if (AppConfig::keyMatches(sym, cfg.keyTabCamera)) {
                            if (isNewPress) {
                                if (gameRenderer.showSettingsPanel && gameRenderer.activeMenuTab == 2) {
                                    gameRenderer.showSettingsPanel = false;
                                } else {
                                    gameRenderer.showSettingsPanel = true;
                                    gameRenderer.activeMenuTab = 2;
                                }
                            }
                        } else if (AppConfig::keyMatches(sym, cfg.keyFieldRotation)) {
                            if (isNewPress) {
                                gameRenderer.settings.fieldRotation = (gameRenderer.settings.fieldRotation + 1) % 5;
                                static const char* rotNames[] = {
                                    "0° Horizontal (Standard)",
                                    "90° Vertical ↑ (Red Bottom)",
                                    "180° Flipped Horizontal",
                                    "270° Vertical ↓ (Blue Bottom)",
                                    "Auto Vertical ↑ (Always Attack Up)"
                                };
                                gameRenderer.addAnnouncement(std::string("Field Orientation: ") + rotNames[gameRenderer.settings.fieldRotation] + " (Auto-Adjusted)", 0x70E6FF, 1);
                            }
                        } else if (AppConfig::keyMatches(sym, cfg.keyTeamColors)) {
                            gameRenderer.settings.showTeamColors = !gameRenderer.settings.showTeamColors;
                        } else if (AppConfig::keyMatches(sym, cfg.keyPlayerIds)) {
                            gameRenderer.settings.showPlayerIds = !gameRenderer.settings.showPlayerIds;
                        } else if (AppConfig::keyMatches(sym, cfg.keyAvatars)) {
                            gameRenderer.settings.showAvatars = !gameRenderer.settings.showAvatars;
                        } else if (AppConfig::keyMatches(sym, cfg.keyLocalHalo)) {
                            gameRenderer.settings.showLocalHalo = !gameRenderer.settings.showLocalHalo;
                        } else if (AppConfig::keyMatches(sym, cfg.keyNetGraph)) {
                            gameRenderer.settings.showNetGraph = !gameRenderer.settings.showNetGraph;
                        } else if (AppConfig::keyMatches(sym, cfg.keyInvisWalls)) {
                            gameRenderer.settings.showInvisibleSegments = !gameRenderer.settings.showInvisibleSegments;
                        } else if (AppConfig::keyMatchesAny(sym, cfg.keyExtrapDown, cfg.keyExtrapDownAlt)) {
                            gameRenderer.settings.extrapolationMs = std::clamp(gameRenderer.settings.extrapolationMs - extrapStep, -200, 500);
                            client.setExtrapolationMs(gameRenderer.settings.extrapolationMs);
                        } else if (AppConfig::keyMatchesAny(sym, cfg.keyExtrapUp, cfg.keyExtrapUpAlt)) {
                            gameRenderer.settings.extrapolationMs = std::clamp(gameRenderer.settings.extrapolationMs + extrapStep, -200, 500);
                            client.setExtrapolationMs(gameRenderer.settings.extrapolationMs);
                        } else if (sym == SDLK_p && (SDL_GetModState() & KMOD_SHIFT) != 0) {
                            if (state == AppState::Multiplayer) {
                                if (client.isLocalAdmin()) client.pauseGame();
                            } else if (sandboxWorld) {
                                sandboxWorld->pauseResumeGame(sandboxWorld->pauseTickCounter != 120);
                            }
                        } else if (AppConfig::keyMatches(sym, cfg.keyZoomIn) || sym == SDLK_PLUS || sym == SDLK_KP_PLUS) {
                            gameRenderer.setZoom(gameRenderer.getZoom() + 0.1f);
                        } else if (AppConfig::keyMatches(sym, cfg.keyZoomOut) || sym == SDLK_KP_MINUS) {
                            gameRenderer.setZoom(gameRenderer.getZoom() - 0.1f);
                        }
                    }

                    currentKeyMask = resolveSOCD(rawPhysicalMask);

                    if (state == AppState::Multiplayer && currentKeyMask != prevMask) {
                        client.update();
                        int myTeam = 1;
                        if (auto w = client.getAuthoritativeWorld()) {
                            if (const auto* me = w->getPlayer(client.getPlayerId())) myTeam = me->team;
                        }
                        uint32_t remapped = gameRenderer.remapInputForRotation(currentKeyMask, myTeam);
                        uint32_t targetFrame = client.getTargetFrame();
                        if (auto w = client.getWorld()) {
                            auto realW = client.getRealExtrapWorld();
                            if (targetFrame != lastAssistantServerFrame) {
                                lastAssistantServerFrame = targetFrame;
                                gameRenderer.assistant.currentPingMs = client.getPingMs();
                                gameRenderer.assistant.analyze(*w, realW.get(), client.getPlayerId());
                            }
                            gameRenderer.assistant.currentPingMs = client.getPingMs();
                            remapped = gameRenderer.assistant.computeInputMask(*w, realW.get(), client.getPlayerId(), remapped, client.getLastSentKeyMask(), targetFrame);
                        }
                        uint32_t sendFrame = targetFrame;
                        if (gameRenderer.assistant.forcedReleaseTick == targetFrame &&
                            gameRenderer.assistant.activeKickPulseTick != 0xFFFFFFFFu) {
                            sendFrame = gameRenderer.assistant.activeKickPulseTick + 1;
                        }
                        bool oneTickPulse = gameRenderer.assistant.fakeShotJustPulsed || gameRenderer.assistant.kickJustPulsed;
                        client.sendInput(remapped, sendFrame, oneTickPulse);
                    }
                } else if (event.type == SDL_KEYUP) {
                    uint32_t prevMask = currentKeyMask;
                    const auto& cfg = AppConfig::get();
                    const SDL_Keycode sym = AppConfig::resolveKeycode(event.key.keysym);

                    if (AppConfig::keyMatchesAny(sym, cfg.keyMoveUp, cfg.keyMoveUpAlt)) {
                        rawPhysicalMask &= ~1u;
                        if ((rawPhysicalMask & 2u) && cfg.socdDelayTicks > 0) {
                            socdHoldTicksRemainingY = cfg.socdDelayTicks;
                        }
                    }
                    if (AppConfig::keyMatchesAny(sym, cfg.keyMoveDown, cfg.keyMoveDownAlt)) {
                        rawPhysicalMask &= ~2u;
                        if ((rawPhysicalMask & 1u) && cfg.socdDelayTicks > 0) {
                            socdHoldTicksRemainingY = cfg.socdDelayTicks;
                        }
                    }
                    if (AppConfig::keyMatchesAny(sym, cfg.keyMoveLeft, cfg.keyMoveLeftAlt)) {
                        rawPhysicalMask &= ~4u;
                        if ((rawPhysicalMask & 8u) && cfg.socdDelayTicks > 0) {
                            socdHoldTicksRemainingX = cfg.socdDelayTicks;
                        }
                    }
                    if (AppConfig::keyMatchesAny(sym, cfg.keyMoveRight, cfg.keyMoveRightAlt)) {
                        rawPhysicalMask &= ~8u;
                        if ((rawPhysicalMask & 4u) && cfg.socdDelayTicks > 0) {
                            socdHoldTicksRemainingX = cfg.socdDelayTicks;
                        }
                    }
                    if (AppConfig::keyMatchesAny(sym, cfg.keyKick, cfg.keyKickAlt1, cfg.keyKickAlt2, cfg.keyKickAlt3)) {
                        rawPhysicalMask &= ~16u;
                    }
                    if (AppConfig::keyMatches(sym, cfg.keyRealShot)) {
                        gameRenderer.assistant.holdingRealShotKey = false;
                    }
                    if (AppConfig::keyMatches(sym, cfg.keySlowMove)) {
                        gameRenderer.assistant.holdingSlowKey = false;
                    }
                    if (AppConfig::keyMatches(sym, cfg.keyAutoShake)) {
                        gameRenderer.assistant.holdingShakeKey = false;
                    }
                    if (AppConfig::keyMatches(sym, cfg.keyBallOrbit)) {
                        gameRenderer.assistant.holdingOrbitKey = false;
                    }
                    if (AppConfig::keyMatches(sym, cfg.keyAxisAlign)) {
                        gameRenderer.assistant.holdingAxisAlignKey = false;
                    }
                    if (AppConfig::keyMatches(sym, cfg.keyPlayerBlock)) {
                        if (!gameRenderer.assistant.playerBlockToggleMode) {
                            gameRenderer.assistant.holdingPlayerBlockKey = false;
                        }
                    }
                    if (AppConfig::keyMatchesAny(sym, cfg.keyFastFake, cfg.keyFastFakeAlt)) {
                        gameRenderer.assistant.holdingFastFakeKey = false;
                        gameRenderer.assistant.fastFakeRetreatTicksRemaining = 0;
                    }

                    currentKeyMask = resolveSOCD(rawPhysicalMask);

                    if (state == AppState::Multiplayer && currentKeyMask != prevMask) {
                        client.update();
                        int myTeam = 1;
                        if (auto w = client.getAuthoritativeWorld()) {
                            if (const auto* me = w->getPlayer(client.getPlayerId())) myTeam = me->team;
                        }
                        uint32_t remapped = gameRenderer.remapInputForRotation(currentKeyMask, myTeam);
                        uint32_t targetFrame = client.getTargetFrame();
                        if (auto w = client.getWorld()) {
                            auto realW = client.getRealExtrapWorld();
                            if (targetFrame != lastAssistantServerFrame) {
                                lastAssistantServerFrame = targetFrame;
                                gameRenderer.assistant.currentPingMs = client.getPingMs();
                                gameRenderer.assistant.analyze(*w, realW.get(), client.getPlayerId());
                            }
                            gameRenderer.assistant.currentPingMs = client.getPingMs();
                            remapped = gameRenderer.assistant.computeInputMask(*w, realW.get(), client.getPlayerId(), remapped, client.getLastSentKeyMask(), targetFrame);
                        }
                        uint32_t sendFrame = targetFrame;
                        if (gameRenderer.assistant.forcedReleaseTick == targetFrame &&
                            gameRenderer.assistant.activeKickPulseTick != 0xFFFFFFFFu) {
                            sendFrame = gameRenderer.assistant.activeKickPulseTick + 1;
                        }
                        bool oneTickPulse = gameRenderer.assistant.fakeShotJustPulsed || gameRenderer.assistant.kickJustPulsed;
                        client.sendInput(remapped, sendFrame, oneTickPulse);
                    }
                } else if (event.type == SDL_MOUSEWHEEL) {
                    int mx = 0, my = 0;
                    SDL_GetMouseState(&mx, &my);
                    if (winW > 0 && winH > 0 && (winW != screenW || winH != screenH)) {
                        mx = static_cast<int>(mx * (static_cast<float>(screenW) / winW));
                        my = static_cast<int>(my * (static_cast<float>(screenH) / winH));
                    }
                    float boxX = 14.0f;
                    float boxW = std::min(560.0f, screenW * 0.48f);
                    float chatY = screenH - 180.0f;
                    if (gameRenderer.showRoomMenu) {
                        int delta = (event.wheel.y > 0) ? -2 : ((event.wheel.y < 0) ? 2 : 0);
                        if (delta != 0) gameRenderer.scrollRoomLobby(delta, mx, my, screenW, screenH);
                    } else if (gameRenderer.showSettingsPanel) {
                        gameRenderer.scrollSettingsPanel(-event.wheel.y * 28.0f, screenH);
                    } else if (mx >= boxX && mx <= boxX + boxW && my >= chatY) {
                        if (event.wheel.y > 0) gameRenderer.scrollChat(2);
                        else if (event.wheel.y < 0) gameRenderer.scrollChat(-2);
                    } else {
                        if (event.wheel.y > 0) gameRenderer.setZoom(gameRenderer.getZoom() + 0.08f);
                        else if (event.wheel.y < 0) gameRenderer.setZoom(gameRenderer.getZoom() - 0.08f);
                    }
                }
            }
        }
    }
}

void App::drainClientEvents() {
    std::vector<ClientUiEvent> events;
    {
        std::lock_guard<std::mutex> lock(clientEventMutex);
        if (pendingClientEvents.empty()) return;
        events.swap(pendingClientEvents);
    }

    auto checkCooldownNotice = [this](const std::string& text) {
        if (text.find("Cooldown:") != std::string::npos) {
            int sec = 0;
            const char* p = std::strstr(text.c_str(), "Cooldown:");
            if (p && std::sscanf(p, "Cooldown: %ds", &sec) == 1) {
                gameRenderer.assistant.onCooldownNoticeReceived(sec);
            }
        }
        if (text.find("jakjus") != std::string::npos || text.find("slide") != std::string::npos || text.find("sprint") != std::string::npos) {
            gameRenderer.assistant.rsRoomDetected = true;
        }
    };

    for (const auto& ev : events) {
        switch (ev.type) {
            case ClientUiEvent::Type::Connected: {
                state = AppState::Multiplayer;
                sound.play(SoundEffect::Join);
                initialConnectedFrame = client.getCurrentFrame();
                connectedTestTimer = 0.0;

                auto w = client.getAuthoritativeWorld();
                std::string rName = w ? w->roomName : "Haxball Room";
                lastAssistantServerFrame = 0xFFFFFFFFu;
                gameRenderer.assistant.resetTickSync();
                gameRenderer.assistant.resetMatchPowerTracking(rName);
                gameRenderer.addAnnouncement("Connected to " + rName + "  ([F1] Network | [F2] Assist | [F3] Camera | [R] Rotate)", 0x88FF99, 1);
                break;
            }
            case ClientUiEvent::Type::Disconnected: {
                sound.play(SoundEffect::Leave);
                gameRenderer.gambleBot.stop("disconnected");
                gameRenderer.addAnnouncement("Disconnected: " + ev.text, 0xFF8888, 1);
                state = AppState::Browser;
                break;
            }
            case ClientUiEvent::Type::Chat: {
                sound.play(SoundEffect::Chat);
                checkCooldownNotice(ev.text);
                {
                    std::string myName = browser.getPlayerName();
                    if (auto w = client.getAuthoritativeWorld()) {
                        if (const auto* me = w->getPlayer(client.getPlayerId())) {
                            if (!me->name.empty()) myName = me->name;
                        }
                    }
                    gameRenderer.gambleBot.onServerMessage(ev.text, myName, false);
                }
                uint32_t col = 0xF2F5FA;
                if (ev.isAdmin) col = 0xFFE270;
                else if (ev.team == 1) col = 0xFF9E8A;
                else if (ev.team == 2) col = 0x8AB8FF;
                gameRenderer.addChatMessage(ev.sender, ev.text, col, ev.team, ev.isAdmin);
                break;
            }
            case ClientUiEvent::Type::Announcement: {
                if (ev.sound != 0) {
                    sound.play(SoundEffect::Chat);
                }
                checkCooldownNotice(ev.text);
                {
                    std::string myName = browser.getPlayerName();
                    if (auto w = client.getAuthoritativeWorld()) {
                        if (const auto* me = w->getPlayer(client.getPlayerId())) {
                            if (!me->name.empty()) myName = me->name;
                        }
                    }
                    gameRenderer.gambleBot.onServerMessage(ev.text, myName, false);
                }
                gameRenderer.addAnnouncement(ev.text, ev.color, ev.style);
                break;
            }
            case ClientUiEvent::Type::GoalReset: {
                gameRenderer.assistant.onMatchReset();
                break;
            }
        }
    }
}

void App::processServerTickAssistant(double frameDt) {
    if (state != AppState::Multiplayer || client.getStatus() != ConnectionStatus::Connected) {
        return;
    }

    // Smooth continuous extrapolation blend at full display rate (no 60Hz stepping)
    float targetExtrap = static_cast<float>(gameRenderer.settings.extrapolationMs);
    float smoothAlpha = std::clamp(static_cast<float>(frameDt * 14.0), 0.01f, 1.0f);
    currentSmoothedExtrapolation += (targetExtrap - currentSmoothedExtrapolation) * smoothAlpha;
    client.setExtrapolationMs(currentSmoothedExtrapolation);

    // Server-Tick-Synced Assistant Evaluation:
    // Polls at full loop rate (240-300+ Hz) and executes immediately when Haxball's targetFrame
    // crosses into a new server tick, eliminating up to 16.6ms of local-accumulator phase lag!
    uint32_t targetFrame = client.getTargetFrame();
    if (targetFrame == lastAssistantServerFrame) {
        return;
    }
    lastAssistantServerFrame = targetFrame;

    uint32_t finalMask = currentKeyMask;
    if (auto w = client.getWorld()) {
        auto realW = client.getRealExtrapWorld();
        int myTeam = 1;
        if (const auto* me = w->getPlayer(client.getPlayerId())) myTeam = me->team;
        uint32_t worldManualMask = gameRenderer.remapInputForRotation(currentKeyMask, myTeam);
        gameRenderer.assistant.currentPingMs = client.getPingMs();
        gameRenderer.assistant.analyze(*w, realW.get(), client.getPlayerId());

        finalMask = gameRenderer.assistant.computeInputMask(
            *w, realW.get(), client.getPlayerId(), worldManualMask, client.getLastSentKeyMask(), targetFrame);

        // Cache for render() on this same loop iteration so we don't duplicate physics rollout + analyze()
        frameRenderWorld = std::move(w);
        frameRealWorld = std::move(realW);
    }
    uint32_t sendFrame = targetFrame;
    if (gameRenderer.assistant.forcedReleaseTick == targetFrame &&
        gameRenderer.assistant.activeKickPulseTick != 0xFFFFFFFFu) {
        sendFrame = gameRenderer.assistant.activeKickPulseTick + 1;
    }
    bool oneTickPulse = gameRenderer.assistant.fakeShotJustPulsed || gameRenderer.assistant.kickJustPulsed;
    uint32_t prevSent = client.getLastSentKeyMask();
    client.sendInput(finalMask, sendFrame, oneTickPulse);
    if (finalMask != prevSent) {
        // Rebuild render world on render() so the new localPrediction is reflected immediately
        frameRenderWorld.reset();
        frameRealWorld.reset();
    }
}

void App::triggerSandboxGamble(const std::string& chatMsg) {
    if (state != AppState::Sandbox) return;
    std::string low = AutoGambleBot::toLower(chatMsg);
    if (low.rfind("!gamble ", 0) != 0) return;

    std::istringstream iss(low.substr(8));
    std::string col;
    int64_t amt = 0;
    if (!(iss >> col >> amt)) return;
    if ((col != "red" && col != "black") || amt < AutoGambleBot::kMinBet || amt > AutoGambleBot::kServerMaxBet) return;

    std::string pName = browser.getPlayerName();
    std::string spinMsg = "🎰" + pName + " gambled 🪙" + std::to_string(amt) +
                          " on " + AutoGambleBot::toUpper(col) + "... Wheel is spinning! 🔴⚫🔴⚫";
    gameRenderer.addAnnouncement(spinMsg, 0xFACC15, 1);
    gameRenderer.gambleBot.onServerMessage(spinMsg, pName, true);

    sandboxGamblePending = true;
    sandboxGambleTimer = 0.75f;
    sandboxGambleColor = col;
    sandboxGambleAmount = amt;
}

void App::update(double dt) {
    gameRenderer.assistant.updateTimers(static_cast<float>(dt));

    // Reconcile physical movement/kick state against SDL keyboard state using LIVE AppConfig bindings
    // so custom keybinds (e.g., Arrow keys) work seamlessly and keys never get stuck when opening menus.
    if ((state == AppState::Multiplayer || state == AppState::Sandbox) && !gameRenderer.isChatOpen) {
        int numKeys = 0;
        const Uint8* ks = SDL_GetKeyboardState(&numKeys);
        if (ks && numKeys > 0) {
            const auto& cfg = AppConfig::get();
            auto isBindDown = [&](int bind) -> bool {
                if (bind == 0) return false;
                SDL_Keycode kc = static_cast<SDL_Keycode>(bind);
                SDL_Scancode sc = SDL_GetScancodeFromKey(kc);
                if (sc == SDL_SCANCODE_UNKNOWN) {
                    sc = AppConfig::usFallbackScancode(kc);
                }
                return sc != SDL_SCANCODE_UNKNOWN && static_cast<int>(sc) < numKeys && ks[sc] != 0;
            };

            bool upDown    = isBindDown(cfg.keyMoveUp)    || isBindDown(cfg.keyMoveUpAlt);
            bool downDown  = isBindDown(cfg.keyMoveDown)  || isBindDown(cfg.keyMoveDownAlt);
            bool leftDown  = isBindDown(cfg.keyMoveLeft)  || isBindDown(cfg.keyMoveLeftAlt);
            bool rightDown = isBindDown(cfg.keyMoveRight) || isBindDown(cfg.keyMoveRightAlt);
            bool kickDown  = isBindDown(cfg.keyKick)      || isBindDown(cfg.keyKickAlt1) ||
                             isBindDown(cfg.keyKickAlt2)  || isBindDown(cfg.keyKickAlt3);

            uint32_t prevRaw = rawPhysicalMask;
            if (!upDown)    rawPhysicalMask &= ~1u;
            if (!downDown)  rawPhysicalMask &= ~2u;
            if (!leftDown)  rawPhysicalMask &= ~4u;
            if (!rightDown) rawPhysicalMask &= ~8u;
            if (!kickDown)  rawPhysicalMask &= ~16u;

            if (!gameRenderer.showSettingsPanel && !gameRenderer.showRoomMenu) {
                uint64_t nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now().time_since_epoch()).count();
                if (upDown    && !(rawPhysicalMask & 1u))  { rawPhysicalMask |= 1u;  pressTimeUp = nowNs; }
                if (downDown  && !(rawPhysicalMask & 2u))  { rawPhysicalMask |= 2u;  pressTimeDown = nowNs; }
                if (leftDown  && !(rawPhysicalMask & 4u))  { rawPhysicalMask |= 4u;  pressTimeLeft = nowNs; }
                if (rightDown && !(rawPhysicalMask & 8u))  { rawPhysicalMask |= 8u;  pressTimeRight = nowNs; }
                if (kickDown  && !(rawPhysicalMask & 16u)) { rawPhysicalMask |= 16u; }
            }
            if (rawPhysicalMask != prevRaw) {
                currentKeyMask = resolveSOCD(rawPhysicalMask);
            }
        }
    }

    // Decrement SOCD transition pivot hold ticks if active
    if (socdHoldTicksRemainingX > 0) {
        socdHoldTicksRemainingX--;
        if (socdHoldTicksRemainingX == 0) {
            currentKeyMask = resolveSOCD(rawPhysicalMask);
        }
    }
    if (socdHoldTicksRemainingY > 0) {
        socdHoldTicksRemainingY--;
        if (socdHoldTicksRemainingY == 0) {
            currentKeyMask = resolveSOCD(rawPhysicalMask);
        }
    }

    if (state == AppState::Browser) {
        browser.update(static_cast<float>(dt));
    } else if (state == AppState::Connecting) {
        client.update();
        if (client.getStatus() == ConnectionStatus::Connected) {
            state = AppState::Multiplayer;
        } else if (client.getStatus() == ConnectionStatus::Failed) {
            state = AppState::Browser;
        }
    } else if (state == AppState::Multiplayer) {
        client.update();

        // Handle Typing Bubble Strobe/Spammer (Minimum down to 5ms!)
        if (gameRenderer.assistant.typingSpamEnabled && !gameRenderer.isChatOpen) {
            client.sendChatIndicator(gameRenderer.assistant.typingSpamState);
        }

        updateAvatarAnimator(dt);

        if (cockpitMenu.kitCollector.isRunning()) {
            auto wAuth = client.getAuthoritativeWorld();
            cockpitMenu.kitCollector.update(dt, client, wAuth.get());
        }

        // Auto-Gamble Martingale Bot tick
        {
            std::string gbCmd = gameRenderer.gambleBot.update(static_cast<float>(dt));
            if (!gbCmd.empty() && client.getStatus() == ConnectionStatus::Connected) {
                client.sendChat(gbCmd);
            }
            std::string notice;
            uint32_t noticeCol = 0xFACC15;
            if (gameRenderer.gambleBot.consumeNotice(notice, noticeCol)) {
                gameRenderer.addAnnouncement(notice, noticeCol, 1);
            }
        }

        gameRenderer.update(dt, client.getPingMs());
    } else if (state == AppState::Sandbox) {
        if (sandboxWorld) {
            uint32_t lastMask = 0;
            int myTeam = 1;
            if (auto* p = sandboxWorld->getPlayer(1)) {
                lastMask = p->input;
                myTeam = p->team;
            }
            uint32_t worldManualMask = gameRenderer.remapInputForRotation(currentKeyMask, myTeam);

            gameRenderer.assistant.currentPingMs = 0;
            gameRenderer.assistant.analyze(
                sandboxRenderWorld ? *sandboxRenderWorld : *sandboxWorld,
                sandboxWorld.get(),
                1);

            uint32_t finalMask = local25DMode
                ? worldManualMask
                : gameRenderer.assistant.computeInputMask(
                    sandboxRenderWorld ? *sandboxRenderWorld : *sandboxWorld,
                    sandboxWorld.get(), 1, worldManualMask, lastMask, sandboxWorld->currentTick);

            sandboxWorld->setPlayerInput(1, finalMask);

            // Drive 5v5 Real Soccer AI Bots + authentic LDC rules + live hot-reload of `pro_bot_genome.json`!
            if (botMatch5v5Mode && !botMatchBrains.empty()) {
                botMatchReloadTick++;
                if (botMatchReloadTick >= 180) {
                    botMatchReloadTick = 0;
                    BotGenome fresh{};
                    if ((fresh.loadFromFile("pro_bot_genome_v4.json") || fresh.loadFromFile("pro_bot_genome.json")) &&
                        fresh.generation != botMatchLoadedGen) {
                        botMatchLoadedGen = fresh.generation;
                        for (auto& kv : botMatchBrains) {
                            const Player* bp = sandboxWorld->getPlayer(kv.first);
                            if (!botMatchWatchOnly || (bp && bp->team == 1)) {
                                kv.second.cfg.genome = fresh;
                            }
                        }
                        char buf[128];
                        std::snprintf(buf, sizeof(buf), "Self-Play Hot-Reload: Gen #%d (Fitness %+.2f)", fresh.generation, fresh.fitness);
                        gameRenderer.addAnnouncement(buf, 0x86EFAC, 1);
                    }
                }
                for (auto& kv : botMatchBrains) {
                    bool pulse = false;
                    uint32_t bm = kv.second.computeInput(*sandboxWorld, kv.first, 0, pulse);
                    sandboxWorld->setPlayerInput(kv.first, bm);
                }
                if (!drillWatchMode.empty()) {
                    drillWatchTick++;
                    if (drillWatchTick >= 300) {
                        resetDrillWatchScenario();
                    }
                }
                botMatchRules.preStep(*sandboxWorld);
            }

            // In LDC Penalty Practice, drive Player 2 (GK Bot) using the EXACT SAME Penalty GK engine as [8]!
            if (penaltyPracticeMode) {
                if (penaltyResetDelayTicks > 0) {
                    sandboxWorld->setPlayerInput(2, 0);
                    penaltyResetDelayTicks--;
                    if (penaltyResetDelayTicks == 0) {
                        resetPenaltyRound();
                    }
                } else {
                    uint32_t botMask = gameRenderer.assistant.computePenaltyGkInput(*sandboxWorld, 2);
                    if (!penaltyKickTaken) {
                        botMask &= ~12u; // Vertical movement ONLY on the goal line before shot!
                    }
                    if ((penaltyBotLastMask & 16u) != 0 && (botMask & 16u) != 0) {
                        botMask &= ~16u; // Clean 1-tick kick pulse release
                    }
                    penaltyBotLastMask = botMask;
                    sandboxWorld->setPlayerInput(2, botMask);

                    // If shooter is kicking right now while in range of the pinned ball, restore ball invMass
                    // so the shot launches with 100% exact LDC kick power!
                    if (!penaltyKickTaken && !sandboxWorld->discs.empty()) {
                        if (const auto* p1 = sandboxWorld->getPlayer(1)) {
                            if (p1->discIndex >= 0 && p1->discIndex < (int)sandboxWorld->discs.size()) {
                                const auto& p1D = sandboxWorld->discs[p1->discIndex];
                                const auto& bD = sandboxWorld->discs[0];
                                double gap = std::hypot(bD.pos.x - p1D.pos.x, bD.pos.y - p1D.pos.y) - (bD.radius + p1D.radius);
                                if (p1->isKicking && p1->kickCooldown <= 0 && gap < 4.0) {
                                    double stInvMass = (sandboxWorld->stadium && !sandboxWorld->stadium->discs.empty())
                                        ? sandboxWorld->stadium->discs[0].invMass : 1.235;
                                    sandboxWorld->discs[0].invMass = stInvMass;
                                }
                            }
                        }
                    }
                }
            }

            // In LDC Corner Training: restore ball invMass right on kick & drive power charge + Magnus curve!
            if (cornerPracticeMode) {
                if (cornerPracticeResetDelayTicks > 0) {
                    cornerPracticeResetDelayTicks--;
                    if (cornerPracticeResetDelayTicks == 0) {
                        resetCornerRound();
                    }
                } else if (!cornerPracticeKickTaken && !sandboxWorld->discs.empty()) {
                    if (const auto* p1 = sandboxWorld->getPlayer(1)) {
                        if (p1->discIndex >= 0 && p1->discIndex < (int)sandboxWorld->discs.size()) {
                            const auto& p1D = sandboxWorld->discs[p1->discIndex];
                            auto& bD = sandboxWorld->discs[0];
                            double gap = std::hypot(bD.pos.x - p1D.pos.x, bD.pos.y - p1D.pos.y) - (bD.radius + p1D.radius);
                            if (gap <= 2.2) {
                                cornerPracticeChargeTicks++;
                                bD.color = (cornerPracticeChargeTicks >= 84) ? 0xFF4500 : 0xFACC15;
                            } else {
                                cornerPracticeChargeTicks = 0;
                                bD.color = 0xFFFFFF;
                            }
                            if (p1->isKicking && p1->kickCooldown <= 0 && gap < 4.0) {
                                double stInvMass = (sandboxWorld->stadium && !sandboxWorld->stadium->discs.empty())
                                    ? sandboxWorld->stadium->discs[0].invMass : 1.235;
                                bD.invMass = stInvMass;
                            }
                        }
                    }
                }
            }

            sandboxWorld->step(1.0);
            if (botMatch5v5Mode) {
                botMatchRules.postStep(*sandboxWorld);
            }
            if (local25DMode && local25DServer && local25DGame) {
                sandboxWorld->currentTick++;
                local25DGame->onTick(*local25DServer, *sandboxWorld, sandboxWorld->currentTick);
            }

            // LDC Corner Training post-step: keep ball pinned before kick, decay Magnus curve after kick, auto-reset
            if (cornerPracticeMode && !sandboxWorld->discs.empty()) {
                auto& bD = sandboxWorld->discs[0];
                double cy = cornerPracticeTop ? -1.0 : 1.0;
                if (!cornerPracticeKickTaken && !cornerPracticeRoundFinished) {
                    bD.pos = Vec2(1140.0, cy * 590.0);
                    bD.speed = Vec2(0.0, 0.0);
                    bD.gravity = Vec2(0.0, 0.0);
                    bD.invMass = 0.0;
                } else if (!cornerPracticeRoundFinished) {
                    cornerPracticePostKickTicks++;
                    if (cornerCurveTicks > 0) {
                        cornerCurveTicks--;
                        if ((cornerPracticePostKickTicks % 6) == 0) {
                            cornerBallGravity.x *= 0.735;
                            cornerBallGravity.y *= 0.735;
                        }
                        bD.gravity = cornerBallGravity;
                    } else {
                        bD.gravity = Vec2(0.0, 0.0);
                    }
                    double bSpd = std::hypot(bD.speed.x, bD.speed.y);
                    bool outOfBounds = (bD.pos.x > 1168.0 && std::abs(bD.pos.y) > 128.0) || std::abs(bD.pos.y) > 618.0;
                    if (outOfBounds || cornerPracticePostKickTicks > 210 || (cornerPracticePostKickTicks > 40 && bSpd < 0.15)) {
                        cornerPracticeRoundFinished = true;
                        cornerPracticeResetDelayTicks = 55;
                    }
                }
            }

            // LDC Penalty Practice rules: GK goal-line lock (x=1150), fixed solid ball, 5% min speed, 10s timer
            if (penaltyPracticeMode && !sandboxWorld->discs.empty()) {
                auto& ballD = sandboxWorld->discs[0];
                double bSpd = std::hypot(ballD.speed.x, ballD.speed.y);

                // Keep Bot GK strictly on the goal line (x = 1150, vertical only) until shooter kicks
                if (!penaltyKickTaken && !penaltyRoundFinished) {
                    ballD.pos = Vec2(935.0, 0.0);
                    ballD.speed = Vec2(0.0, 0.0);
                    ballD.invMass = 0.0;

                    if (auto* gkPl = sandboxWorld->getPlayer(2)) {
                        if (gkPl->discIndex >= 0 && gkPl->discIndex < (int)sandboxWorld->discs.size()) {
                            auto& gkD = sandboxWorld->discs[gkPl->discIndex];
                            gkD.pos.x = 1150.0;
                            gkD.speed.x = 0.0;
                        }
                    }

                    // LDC continuous run-up rule: slowing down is allowed, but dropping to <= 5% max speed resets!
                    if (auto* p1 = sandboxWorld->getPlayer(1)) {
                        if (p1->discIndex >= 0 && p1->discIndex < (int)sandboxWorld->discs.size()) {
                            const auto& p1D = sandboxWorld->discs[p1->discIndex];
                            double p1Spd = std::hypot(p1D.speed.x, p1D.speed.y);
                            const auto& pp = sandboxWorld->stadium ? sandboxWorld->stadium->playerPhysics : PlayerPhysics{};
                            double vMax = (pp.damping < 1.0 && pp.damping > 0.5) ? (pp.acceleration / (1.0 - pp.damping)) : 2.97;
                            double minSpeed5Pct = vMax * 0.05;

                            if (!penaltyRunupStarted) {
                                if (p1Spd > vMax * 0.15) {
                                    penaltyRunupStarted = true;
                                    penaltyStopTicks = 0;
                                }
                            } else {
                                if (p1Spd <= minSpeed5Pct) {
                                    penaltyStopTicks++;
                                    if (penaltyStopTicks >= 2) {
                                        gameRenderer.addAnnouncement("⛔ SPEED <= 5%! Penalty reset.", 0xF59E0B, 1);
                                        resetPenaltyRound();
                                    }
                                } else {
                                    penaltyStopTicks = 0;
                                }
                            }
                        }
                    }

                    if (!penaltyRoundFinished) {
                        penaltyRoundTicks++;
                        if (penaltyRoundTicks >= 600) { // 10 seconds max
                            penaltyRoundFinished = true;
                            penaltyResetDelayTicks = 70;
                            penaltyMisses++;
                            gameRenderer.addAnnouncement(
                                "⏱️ TIME UP (10s)!  (Goals: " + std::to_string(penaltyGoals) +
                                " | Saved: " + std::to_string(penaltySaves) +
                                " | Missed: " + std::to_string(penaltyMisses) + ")",
                                0xF59E0B, 1);
                        }
                    }
                } else if (penaltyKickTaken && !penaltyRoundFinished) {
                    penaltyPostKickTicks++;
                    // Detect GK contact / save
                    if (auto* gkPl = sandboxWorld->getPlayer(2)) {
                        if (gkPl->discIndex >= 0 && gkPl->discIndex < (int)sandboxWorld->discs.size()) {
                            const auto& gkD = sandboxWorld->discs[gkPl->discIndex];
                            double gkDist = std::hypot(ballD.pos.x - gkD.pos.x, ballD.pos.y - gkD.pos.y);
                            if (gkDist <= gkD.radius + ballD.radius + 4.5) {
                                penaltyGkTouched = true;
                            }
                        }
                    }

                    bool outWideOrBehind = (ballD.pos.x > 1158.0 && std::abs(ballD.pos.y) > 124.0) || std::abs(ballD.pos.y) > 340.0;
                    bool clearedBack = (penaltyGkTouched && ballD.speed.x < -0.25 && penaltyPostKickTicks > 6);
                    bool stoppedDead = (penaltyPostKickTicks > 25 && bSpd < 0.25) || (penaltyPostKickTicks > 150) || (ballD.pos.x < 850.0);

                    if (outWideOrBehind || clearedBack || stoppedDead) {
                        penaltyRoundFinished = true;
                        penaltyResetDelayTicks = 75;
                        if (penaltyGkTouched) {
                            penaltySaves++;
                            gameRenderer.addAnnouncement(
                                "🧤 SAVED BY GK BOT!  (Goals: " + std::to_string(penaltyGoals) +
                                " | Saved: " + std::to_string(penaltySaves) +
                                " | Missed: " + std::to_string(penaltyMisses) + ")",
                                0x38BDF8, 1);
                        } else {
                            penaltyMisses++;
                            gameRenderer.addAnnouncement(
                                "❌ MISSED!  (Goals: " + std::to_string(penaltyGoals) +
                                " | Saved: " + std::to_string(penaltySaves) +
                                " | Missed: " + std::to_string(penaltyMisses) + ")",
                                0xEF4444, 1);
                        }
                    }
                }
            }

            // Maintain sandboxHistory for negative extrapolation/rewind review (O(1) ring via deque)
            sandboxHistory.push_back(sandboxWorld->cloneState());
            if (sandboxHistory.size() > 60) {
                sandboxHistory.pop_front();
            }

            // Rebuild sandboxRenderWorld based on seamless smoothed extrapolation
            if (!sandboxRenderWorld) {
                sandboxRenderWorld = std::make_shared<World>(sandboxWorld->cloneState());
            }

            float targetExtrap = static_cast<float>(gameRenderer.settings.extrapolationMs);
            float smoothAlpha = std::clamp(static_cast<float>(dt * 14.0), 0.05f, 1.0f);
            currentSmoothedExtrapolation += (targetExtrap - currentSmoothedExtrapolation) * smoothAlpha;

            int extrapTicks = static_cast<int>(std::round(currentSmoothedExtrapolation * 0.06));
            if (extrapTicks > 0) {
                *sandboxRenderWorld = sandboxWorld->cloneState();
                int ticksAhead = std::min(extrapTicks, 60);

                // Anti-fake filter in sandbox:
                // When Anti-Fake Filter is ON, block speculative kicks when realGap >= 4.0u
                // When Anti-Fake Filter is OFF, allow speculative kick so fake shot visual glitch shows!
                if (auto* rp = sandboxRenderWorld->getPlayer(1)) {
                    if (gameRenderer.assistant.antiFakeShotFilter) {
                        double minRealGap = 1e9;
                        if (!sandboxWorld->discs.empty() && rp->discIndex >= 0 && rp->discIndex < (int)sandboxWorld->discs.size()) {
                            const auto& pD = sandboxWorld->discs[rp->discIndex];
                            const auto& bD = sandboxWorld->discs[0];
                            minRealGap = std::hypot(bD.pos.x - pD.pos.x, bD.pos.y - pD.pos.y) - bD.radius - pD.radius;
                        }
                        rp->allowSpeculativeKick = (minRealGap < 4.0);
                    } else {
                        rp->allowSpeculativeKick = true;
                    }
                }

                bool releaseNextTick = gameRenderer.assistant.antiFakeShotFilter &&
                                       (gameRenderer.assistant.fakeShotJustPulsed || gameRenderer.assistant.kickJustPulsed);
                for (int t = 1; t <= ticksAhead; ++t) {
                    uint32_t stepMask = releaseNextTick ? (finalMask & ~16u)
                        : (t == 1 ? finalMask : (finalMask | (sandboxRenderWorld->getPlayer(1) ? (sandboxRenderWorld->getPlayer(1)->input & 16u) : 0u)));
                    sandboxRenderWorld->setPlayerInput(1, stepMask);
                    sandboxRenderWorld->step(1.0);
                }
            } else if (extrapTicks < 0 && !sandboxHistory.empty()) {
                int pastIdx = std::clamp((int)sandboxHistory.size() - 1 + extrapTicks, 0, (int)sandboxHistory.size() - 1);
                *sandboxRenderWorld = sandboxHistory[pastIdx].cloneState();
            } else {
                *sandboxRenderWorld = sandboxWorld->cloneState();
            }
        }
        // Auto-Gamble Martingale Bot tick & offline Sandbox roulette simulator
        {
            std::string gbCmd = gameRenderer.gambleBot.update(static_cast<float>(dt));
            if (!gbCmd.empty()) {
                gameRenderer.addChatMessage(browser.getPlayerName(), gbCmd, 0xFF9E8A, 1);
                triggerSandboxGamble(gbCmd);
            }
            if (sandboxGamblePending) {
                sandboxGambleTimer -= static_cast<float>(dt);
                if (sandboxGambleTimer <= 0.0f) {
                    sandboxGamblePending = false;
                    static std::mt19937 rng{std::random_device{}()};
                    std::uniform_int_distribution<int> dist(0, 1);
                    bool landedRed = (dist(rng) == 0);
                    std::string landedStr = landedRed ? "RED" : "BLACK";
                    bool won = (landedRed && sandboxGambleColor == "red") ||
                               (!landedRed && sandboxGambleColor == "black");
                    std::string pName = browser.getPlayerName();
                    std::string resMsg;
                    uint32_t resCol = 0x34D399;
                    if (won) {
                        resMsg = "🎉Wheel stops on " + landedStr + "! " + pName +
                                 " wins 🪙" + std::to_string(sandboxGambleAmount * 2) + "!";
                        resCol = 0x34D399;
                    } else {
                        resMsg = "😢Wheel stops on " + landedStr + "... " + pName +
                                 " lost 🪙" + std::to_string(sandboxGambleAmount) + "!";
                        resCol = 0xF87171;
                    }
                    gameRenderer.addAnnouncement(resMsg, resCol, 1);
                    gameRenderer.gambleBot.onServerMessage(resMsg, pName, true);
                }
            }
            std::string notice;
            uint32_t noticeCol = 0xFACC15;
            if (gameRenderer.gambleBot.consumeNotice(notice, noticeCol)) {
                gameRenderer.addAnnouncement(notice, noticeCol, 1);
            }
        }

        updateAvatarAnimator(dt);

        if (cockpitMenu.kitCollector.isRunning()) {
            auto wAuth = client.getAuthoritativeWorld();
            cockpitMenu.kitCollector.update(dt, client, wAuth.get());
        }
        gameRenderer.update(dt, 0);
    }

    if (testMode) {
        testTimer += dt;
        if (state == AppState::Multiplayer && client.getStatus() == ConnectionStatus::Connected) {
            connectedTestTimer += dt;
            if (connectedTestTimer >= 5.0) {
                auto w = client.getAuthoritativeWorld();
                uint32_t curFrame = client.getCurrentFrame();
                std::cout << "[TestMode] Connected to '" << (w ? w->roomName : "") << "' | "
                          << "Players: " << (w ? w->players.size() : 0) << " | "
                          << "Discs: " << (w ? w->discs.size() : 0) << " | "
                          << "Stadium: '" << (w && w->stadium ? w->stadium->name : "") << "' ("
                          << (w && w->stadium ? w->stadium->segments.size() : 0) << " segs, "
                          << (w && w->stadium ? w->stadium->joints.size() : 0) << " joints) | "
                          << "Frame advanced: " << initialConnectedFrame << " -> " << curFrame
                          << " (+" << (curFrame - initialConnectedFrame) << " ticks) | "
                          << "Ping: " << client.getPingMs() << "ms | "
                          << "FPS: " << fps << std::endl;
                isRunning = false;
            }
        } else if (state == AppState::Sandbox && testTimer >= 2.5) {
            Vec2 ballPos = (!sandboxWorld->discs.empty()) ? sandboxWorld->discs[0].pos : Vec2(0.0, 0.0);
            Vec2 ballSpd = (!sandboxWorld->discs.empty()) ? sandboxWorld->discs[0].speed : Vec2(0.0, 0.0);
            Vec2 myPos(0.0, 0.0);
            if (auto* p1 = sandboxWorld->getPlayer(1)) {
                if (p1->discIndex >= 0 && p1->discIndex < (int)sandboxWorld->discs.size()) {
                    myPos = sandboxWorld->discs[p1->discIndex].pos;
                }
            }
            std::cout << "[TestMode] Sandbox physics & TacticalAssistant ("
                      << "manualAimPts=" << gameRenderer.assistant.manualAimPath.size()
                      << ", myPos=(" << myPos.x << "," << myPos.y << ")"
                      << ", ballPos=(" << ballPos.x << "," << ballPos.y << ")"
                      << ", ballSpeed=(" << ballSpd.x << "," << ballSpd.y << ")"
                      << ", fakeShot=" << (gameRenderer.assistant.fakeShotEnabled ? "ON" : "OFF")
                      << ") verified! Exiting test." << std::endl;
            isRunning = false;
        } else if (testTimer >= 18.0) {
            std::cerr << "[TestMode] Timed out waiting for connection." << std::endl;
            isRunning = false;
        }
    }
}

void App::render(double frameDt) {
    int screenW = 1280, screenH = 720;
    SDL_GetRendererOutputSize(sdlRenderer, &screenW, &screenH);

    if (state == AppState::Browser) {
        browser.render(sdlRenderer, screenW, screenH);
    } else if (state == AppState::Connecting) {
        SDL_SetRenderDrawColor(sdlRenderer, 16, 20, 28, 255);
        SDL_RenderClear(sdlRenderer);

        GameRenderer::drawRoundedRect(sdlRenderer, screenW * 0.5f - 230.0f, screenH * 0.5f - 70.0f, 460.0f, 140.0f, 10.0f, {24, 30, 44, 245}, {75, 135, 220, 220}, 1.8f);
        connectingFont.drawTextShadow(sdlRenderer, client.getStatusText(), screenW * 0.5f, screenH * 0.5f - 28.0f, {235, 242, 255, 255}, TextAlign::Center);
        connectingFont.drawText(sdlRenderer, "Press ESC to return to Room Browser", screenW * 0.5f, screenH * 0.5f + 22.0f, {145, 165, 190, 255}, TextAlign::Center, 0.72f);
    } else if (state == AppState::Multiplayer) {
        std::shared_ptr<World> w = std::move(frameRenderWorld);
        std::shared_ptr<World> realW = std::move(frameRealWorld);
        if (!w) {
            w = client.getWorld();
            realW = client.getRealExtrapWorld();
            if (w) {
                gameRenderer.assistant.analyze(*w, realW.get(), client.getPlayerId());
            }
        }
        if (w) {
            gameRenderer.renderWorld(sdlRenderer, *w, client.getPlayerId(), client.getPingMs(), client.getMaxPingMs(), fps, frameDt, false, realW.get());
        }
        if ((gameRenderer.showSettingsPanel || gameRenderer.showCornerPopup || gameRenderer.showChatCopyModal || cockpitMenu.shouldRenderOverlay()) && cockpitMenu.isInitialized()) {
            auto act = cockpitMenu.render(gameRenderer, client, w.get(), client.getPingMs(), fps, false, screenW, screenH);
            if (act != OverlayAction::None) handleOverlayAction(act);
        }
    } else if (state == AppState::Sandbox) {
        const World* activeW = sandboxRenderWorld ? sandboxRenderWorld.get() : sandboxWorld.get();
        if (sandboxRenderWorld) {
            gameRenderer.assistant.analyze(*sandboxRenderWorld, sandboxWorld.get(), 1);
            gameRenderer.renderWorld(sdlRenderer, *sandboxRenderWorld, 1, 0, 0, fps, frameDt, true, sandboxWorld.get());
        } else if (sandboxWorld) {
            gameRenderer.assistant.analyze(*sandboxWorld, sandboxWorld.get(), 1);
            gameRenderer.renderWorld(sdlRenderer, *sandboxWorld, 1, 0, 0, fps, frameDt, true, sandboxWorld.get());
        }
        if ((gameRenderer.showSettingsPanel || gameRenderer.showCornerPopup || gameRenderer.showChatCopyModal || cockpitMenu.shouldRenderOverlay()) && cockpitMenu.isInitialized()) {
            auto act = cockpitMenu.render(gameRenderer, client, activeW, 0, fps, true, screenW, screenH);
            if (act != OverlayAction::None) handleOverlayAction(act);
        }
    } else if (state == AppState::Replay) {
        replayAnalyzer.update(static_cast<float>(frameDt));
        if (cockpitMenu.isInitialized()) {
            if (replayAnalyzer.renderAndDrawUI(sdlRenderer, gameRenderer, screenW, screenH)) {
                replayAnalyzer.unload();
                state = AppState::Browser;
            }
        }
    }

    SDL_RenderPresent(sdlRenderer);

    frameCount++;
    Uint32 now = SDL_GetTicks();
    if (now - fpsTimer >= 1000) {
        fps = frameCount;
        frameCount = 0;
        fpsTimer = now;
    }
}

void App::run() {
    using clock = std::chrono::steady_clock;
    auto lastTime = clock::now();
    double accumulator = 0.0;
    const double fixedDt = 1.0 / 60.0;

    std::signal(SIGINT, handleQuitSignal);
    std::signal(SIGTERM, handleQuitSignal);

    while (isRunning && !gSignalQuit.load(std::memory_order_relaxed)) {
        auto currentTime = clock::now();
        double frameTime = std::chrono::duration<double>(currentTime - lastTime).count();
        lastTime = currentTime;

        if (frameTime > 0.25) frameTime = 0.25;
        accumulator += frameTime;

        drainClientEvents();
        handleEvents();
        syncTextInputState();
        flushPendingConfigSave(false);

        // High-frequency server-tick-synced assistant evaluation (zero 60Hz phase lag!)
        processServerTickAssistant(frameTime);

        while (accumulator >= fixedDt) {
            update(fixedDt);
            accumulator -= fixedDt;
        }

        render(frameTime);

        // Precision hybrid frame pacing:
        // - fpsCap <= 0 or >= 500 means Uncapped
        // - Sleeps for the bulk of the remaining frame budget (prevents 100% CPU busy-spin / thermal throttling),
        //   then yields only for the final ~0.6ms for crisp frame pacing.
        if (!gameRenderer.settings.vsync && gameRenderer.settings.fpsCap > 0 && gameRenderer.settings.fpsCap < 500) {
            double targetFrameSec = 1.0 / gameRenderer.settings.fpsCap;
            auto elapsed = std::chrono::duration<double>(clock::now() - currentTime).count();
            if (elapsed < targetFrameSec) {
                double remUs = (targetFrameSec - elapsed) * 1e6;
                if (remUs > 1000.0) {
                    std::this_thread::sleep_for(std::chrono::microseconds(static_cast<int64_t>(remUs - 600.0)));
                }
                while (std::chrono::duration<double>(clock::now() - currentTime).count() < targetFrameSec) {
                    std::this_thread::yield();
                }
            }
        }
    }
}

void App::updateAvatarAnimator(double dt) {
    const auto& st = gameRenderer.settings;
    if (!st.avatarAnimEnabled) {
        avatarAnimWasEnabled = false;
        avatarAnimTimer = 0.0;
        return;
    }

    if (state == AppState::Multiplayer && client.getStatus() != ConnectionStatus::Connected) {
        avatarAnimWasEnabled = false;
        return;
    }

    auto applyFrame = [this](const std::string& av) {
        if (state == AppState::Multiplayer) {
            client.setAvatar(av);
        } else if (state == AppState::Sandbox && sandboxWorld) {
            if (auto* p = sandboxWorld->getPlayer(1)) p->avatar = av;
        }
    };

    // Movement-Driven Arrow Modes (13: Follow Movement, 14: Reversed / Troll Movement)
    if (st.avatarAnimPreset == 13 || st.avatarAnimPreset == 14) {
        bool justStarted = !avatarAnimWasEnabled || (avatarAnimLastPreset != st.avatarAnimPreset);
        if (justStarted) {
            avatarAnimWasEnabled = true;
            avatarAnimLastPreset = st.avatarAnimPreset;
            avatarAnimTimer = 0.0;
            avatarAnimFrameIdx = -1;
        }
        avatarAnimTimer += dt * 1000.0;
        int intervalMs = std::clamp(st.avatarAnimIntervalMs, 100, 10000);

        uint32_t dir = currentKeyMask & 15u;
        // Cancel opposite axes if SOCD is off
        if ((dir & 1u) && (dir & 2u)) dir &= ~3u;
        if ((dir & 4u) && (dir & 8u)) dir &= ~12u;

        if (dir != 0) {
            if (st.avatarAnimPreset == 14) {
                uint32_t flipped = 0;
                if (dir & 1u) flipped |= 2u;
                if (dir & 2u) flipped |= 1u;
                if (dir & 4u) flipped |= 8u;
                if (dir & 8u) flipped |= 4u;
                dir = flipped;
            }
            if (static_cast<int>(dir) != avatarAnimFrameIdx && (justStarted || avatarAnimTimer >= static_cast<double>(intervalMs))) {
                const char* arrow = nullptr;
                switch (dir) {
                    case 1u:  arrow = "⬆️"; break;
                    case 9u:  arrow = "↗️"; break;
                    case 8u:  arrow = "➡️"; break;
                    case 10u: arrow = "↘️"; break;
                    case 2u:  arrow = "⬇️"; break;
                    case 6u:  arrow = "↙️"; break;
                    case 4u:  arrow = "⬅️"; break;
                    case 5u:  arrow = "↖️"; break;
                    default: break;
                }
                if (arrow) {
                    avatarAnimFrameIdx = static_cast<int>(dir);
                    avatarAnimTimer = 0.0;
                    applyFrame(arrow);
                }
            }
        }
        return;
    }

    const std::vector<std::string>& frames =
        (st.avatarAnimPreset == 15 && !st.avatarAnimCustomFrames.empty())
            ? st.avatarAnimCustomFrames
            : EsportsSettings::getAvatarAnimPresetFrames(st.avatarAnimPreset);
    if (frames.empty()) return;

    bool justStarted = !avatarAnimWasEnabled || (avatarAnimLastPreset != st.avatarAnimPreset);
    if (justStarted) {
        avatarAnimWasEnabled = true;
        avatarAnimLastPreset = st.avatarAnimPreset;
        avatarAnimFrameIdx = 0;
        avatarAnimDir = 1;
        avatarAnimTimer = 0.0;
        applyFrame(frames[0]);
        return;
    }

    avatarAnimTimer += dt * 1000.0;
    int intervalMs = std::clamp(st.avatarAnimIntervalMs, 100, 10000);
    if (avatarAnimTimer >= static_cast<double>(intervalMs)) {
        avatarAnimTimer = std::fmod(avatarAnimTimer, static_cast<double>(intervalMs));
        int n = static_cast<int>(frames.size());
        if (n > 1) {
            if (st.avatarAnimPingPong) {
                avatarAnimFrameIdx += avatarAnimDir;
                if (avatarAnimFrameIdx >= n - 1) {
                    avatarAnimFrameIdx = n - 1;
                    avatarAnimDir = -1;
                } else if (avatarAnimFrameIdx <= 0) {
                    avatarAnimFrameIdx = 0;
                    avatarAnimDir = 1;
                }
            } else {
                avatarAnimFrameIdx = (avatarAnimFrameIdx + 1) % n;
            }
        } else {
            avatarAnimFrameIdx = 0;
        }
        applyFrame(frames[avatarAnimFrameIdx]);
    }
}

} // namespace haxball

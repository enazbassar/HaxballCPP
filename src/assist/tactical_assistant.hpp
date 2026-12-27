#pragma once

#include "../math/vec2.hpp"
#include "../physics/world.hpp"
#include <vector>
#include <cstdint>
#include <string>
#include <mutex>

namespace haxball {

struct GoalShotOption {
    bool available = false;
    Vec2 targetPos{0.0, 0.0};     // Optimal target inside goal mouth (open pocket)
    Vec2 shotDir{1.0, 0.0};       // Normalized vector from ball to targetPos
    double distance = 0.0;
    double openAngleDeg = 0.0;
    std::string targetDesc;       // "Near Post", "Far Post", "Open Net"
    double alignment = 0.0;       // Cosine of angle between live aim line and shotDir
    bool isAligned = false;       // True if within trigger tolerance
};

class TacticalAssistant {
public:
    // Assistance toggles (controlled in F2 Tactical Assistance Menu)
    bool showLiveAimTrajectory = true;    // Transparent line showing where the ball will go if kicked now
    bool accurateAimLine = false;         // Dynamic stopping-distance aim line with collision bounce & speed fade
    bool showBallRollTrajectory = true;   // Transparent line showing current rolling ball path + wall bounces
    bool showGkDangerCone = true;         // Minimal GK shooting-angle danger cone lines to your goal (uses excluded color if set)
    bool showOtherGoalsCone = true;       // Ultra-subtle proximity-faded danger cone lines for other goals on the pitch
    bool autoGoalEnabled = true;          // Stealth Auto-Goal [0]: 0-extrapolation kick-only auto-scorer with ZERO visuals
    bool manualTriggerEnabled = false;    // Manual Trigger: click anywhere on pitch to set target line; instantly shoots when aim aligns (replaces Auto-Goal)
    bool manualTriggerHasPoint = false;   // True once user clicks a target point on the pitch
    Vec2 manualTriggerPoint{0.0, 0.0};    // World-space clicked target point for Manual Trigger
    bool manualTriggerAligned = false;    // True when current player->ball kick path hits manualTriggerPoint (turns line green)
    double manualTriggerRadius = 26.0;    // Hit tolerance radius around manualTriggerPoint (world units)
    bool assistAutoGoalEnabled = false;   // Assist Autogoal: subtle 0.3-0.5s micro-turn + shot when a goal angle is reachable
    bool assistAutoGoalSlideEnabled = false; // Assist Slide-Goal: predicts slide impact + enemy intercept & fires slide-shot when Auto-Goal [0] is ON
    int assistAutoGoalTicks = 0;          // Active ticks counter (hard-capped at <= 30 ticks = 0.5s so movement stays natural)
    bool assistAutoGoalCachedPlan = false;
    uint32_t assistAutoGoalCachedMask = 0;
    int assistAutoGoalScanDivider = 0;
    bool autoGoalAnyGoal = false;         // When true, Auto-Goal fires for ANY goal on the pitch (including own goal)
    int32_t autoGoalExcludeColor = -1;    // When >= 0 and autoGoalAnyGoal is true, exclude goals matching this 0xRRGGBB color
    int autoGoalAccuracy = 95;            // 40 .. 100 % accuracy required to fire Auto-Goal (default 95%)
    int autoGoalHoldTicks = 0;            // Internal hold ticks for exact 1-tick fast-ball pre-armed kick
    bool autoSaveEnabled = true;          // Instant Reflex Auto-Save [6]: 0ms 1s body-block intercept (no shooting, overrides wrong-way WASD)
    int autoSaveHoldTicks = 0;            // Legacy hold ticks (unused when save-kick disabled)
    int autoSaveReflexTicks = 0;          // Active reflex duration counter (capped at 60 ticks = 1.0s)
    bool autoSaveReflexExhausted = false; // Resets once ball is no longer goal-bound
    bool penaltyGkEnabled = false;        // Penalty Goalkeeper Auto-Saver [8]: pre-kick inertia shadowing + 1-tick save intercept
    bool smartGkEnabled = false;          // Full-Match Smart Goalkeeper [7]: angle-bisector cone, multi-opponent cross awareness, 1v1 rush, rebounds & safe clear
    int aimLineDistance = 40;             // 20 .. 300 u gap distance from ball for live aim line to appear
    bool fakeShotEnabled = true;          // Smart repeated 0ms server-safe fake-shot feint very close to the ball
    bool fakeShotExtendEnabled = true;    // Auto-extended multi-tick fake shot (auto-finds longest safe hold duration)
    int fakeShotExtendTicks = 0;          // 0 = Auto (Safe), 1..5 = Manual Safe, 6..15 = Overdrive / Unsafe
    int fakeShotHoldRemainingTicks = 0;   // Remaining multi-tick hold ticks for Extended Fake Shot
    bool realShotEnabled = true;          // Toggle for Hold [N] Real Shot mode (repeated shooting everywhere, even on ball)
    bool antiFakeShotFilter = true;       // Smart high-extrapolation filter using real 0ms extrapolation to block opponent fake-shot flicker
    bool antiOpMode = false;              // Anti-OPMode: render opponents smoothly at 0ms (no OPMode flicker/jitter) while keeping high extrap on self & ball
    bool firstTouchCushionEnabled = true; // First-Touch / Trap Cushion: 1-tick recoil absorb on fast incoming balls
    bool fastFakeEnabled = true;          // Hold [P] Fast-Fake Oscillator: rapid boundary in-and-out zero-halo fake shots
    bool holdingFastFakeKey = false;      // True while holding 'P' (or '9') key
    int fastFakeSpeedTicks = 2;           // 1 .. 10 ticks retreat stroke duration (1 = fastest hyper-oscillation)
    int fastFakeRetreatTicksRemaining = 0; // Remaining outward retreat ticks after a fast-fake pulse

    // Adjustable Sliders for F2 Trajectory Suite
    float lineOpacity = 0.55f;            // 0.10 .. 1.00 (10% .. 100% transparency)
    float lineThickness = 2.4f;           // 1.0 .. 5.0 px
    int trajectoryPreviewTicks = 85;      // 30 .. 180 ticks of ball path + wall bounce simulation
    int fakeShotIntervalMs = 500;         // 50 .. 1000 ms (Fake Shot Cooldown: can only fake once per period)
    int realShotIntervalMs = 60;          // 0 .. 1000 ms (Hold [N] Real Shot / Auto-Click repeat speed, 0ms = max lockstep tick cadence)
    int shotIntervalMs = 60;              // Legacy fallback

    // State for Fake Shot & Hold [N] Real Shot
    bool holdingRealShotKey = false;      // True while holding 'N' key
    bool holdingSlowKey = false;          // True while holding 'M' key (slow motion tick modulation)
    int slowSpeedPercent = 50;            // 10% .. 90% slow movement speed
    int slowAccumulator = 0;              // High-frequency fractional dither accumulator for ultra-smooth velocity
    bool autoShakeEnabled = true;         // Auto-Shaker: rapid jitter/shake movement when holding [B]
    int autoShakeFrequencyTicks = 4;      // 1 .. 12 ticks per shake cycle (default 4 ticks)
    bool holdingShakeKey = false;         // True while holding 'B' key
    bool isAutoShaking = false;           // True when actively executing shake movement
    int autoShakeTickCounter = 0;         // Tick cadence counter for shake oscillations

    // Moon Satellite Orbit around the ball [O]
    bool ballOrbitEnabled = true;         // Master toggle for Moon Satellite Orbit
    int ballOrbitDistance = 0;            // 0 .. 15 units clearance (0 = skimming directly on ball surface)
    bool holdingOrbitKey = false;         // True while holding 'O' key
    bool isOrbitingBall = false;          // True when actively orbiting the ball
    int orbitDirection = 1;               // +1 = counter-clockwise, -1 = clockwise

    // Assisted Turn: pressing 2 movement keys (diagonal) while touching the ball smoothly whips around it
    bool assistedTurnEnabled = false;
    int assistedTurnDir = 0;              // 0 = idle, +1 = CW on screen, -1 = CCW on screen

    int currentPingMs = 0;                // Live client RTT (ms)

    // Precision Horizontal / Vertical Axis Align [Y] (for laser-straight throw-ins & line shots)
    bool holdingAxisAlignKey = false;     // True while holding 'Y' key
    bool isAxisAligning = false;          // True when actively aligning on closest cardinal side of ball
    int axisAlignSide = -1;               // -1: unlocked, 0: Left (-X), 1: Right (+X), 2: Top (-Y), 3: Bottom (+Y)

    // Player Block [L] (Hold or Toggle): Locks onto nearest opposite-team player & cardinal side (Left/Right/Above/Below),
    // defends an imaginary vertical/horizontal barrier line and bulldozes them backward (0ms op.input mirroring)
    bool playerBlockToggleMode = false;   // false: Hold key to block, true: Press key to toggle block ON/OFF
    bool holdingPlayerBlockKey = false;   // True while Player Block is active (held or toggled on)
    bool isPlayerBlocking = false;        // True when actively blocking an opponent on the locked barrier line
    uint32_t playerBlockOppId = 0;        // Currently locked opposite-team player ID
    int playerBlockSide = -1;             // -1: unlocked, 0: Left (vertical X line), 1: Right (vertical X line), 2: Above (horizontal Y line), 3: Below (horizontal Y line)
    double playerBlockLineCoord = 0.0;    // X coordinate of vertical line (side 0/1) or Y coordinate of horizontal line (side 2/3)
    uint32_t playerBlockLastMask = 0;     // Previous movement mask for micro-jitter hysteresis

    // Universal Set-Piece Assistant [G] (Corner, Goal Kick, Throw-In, Free Kick)
    enum class SetPieceType : int { FreeKick = 0, Corner = 1, GoalKick = 2, ThrowIn = 3 };
    struct SetPieceTarget {
        uint32_t playerId = 0;
        std::string name;
        Vec2 predPos{0.0, 0.0};
        int opennessPct = 0;
        double score = 0.0;
    };

    SetPieceType activeSetPieceType = SetPieceType::FreeKick;
    int autoCornerMode = 0;               // 0: Curve Shoot/Clear, 1: Direct Shoot, 2: Pass Teammate (autoCornerTargetId)
    uint32_t autoCornerTargetId = 0;      // Specific teammate ID when autoCornerMode == 2 (0 = auto-best)
    bool autoCornerUseCurve = true;       // Whether to curl the pass/shot or hit it straight
    int autoCornerStage = 0;              // 0: Off, 1: Approach & lock on ball, 2: Power charge on ball, 3: Flush curl/align & release
    int autoCornerGoalSignX = 1;          // +1: Right goal, -1: Left goal
    int autoCornerSideSignY = 1;          // +1: Bottom side, -1: Top side
    int autoCornerSpinSign = 1;           // +1 or -1 angular spin direction for curve
    int autoCornerTicks = 0;              // Safety timeout counter
    int autoCornerChargeTicks = 0;        // Contact charge ticks (84 ticks = 1.4s at 60Hz)
    bool isAutoCornerActive() const { return autoCornerStage > 0; }
    void cancelAutoCorner() { autoCornerStage = 0; autoCornerTicks = 0; autoCornerChargeTicks = 0; autoCornerTargetId = 0; }

    static SetPieceType detectSetPieceType(const World& authW, int myTeam);
    static const char* getSetPieceLabel(SetPieceType t);
    static std::vector<SetPieceTarget> getRankedSetPieceTeammates(const World& authW, uint32_t myPlayerId, int myTeam, SetPieceType type);
    static int findOptimalCornerTeammate(const World& authW, uint32_t myPlayerId, int myTeam, double gx, Vec2* outPredPos = nullptr, std::string* outName = nullptr);

    // Fake Typing Indicator Troll [J]
    bool fakeTypingActive = false;        // When true, broadcasts typing bubble (...) to room while moving/playing

    // Typing Bubble Strobe/Spammer [U]
    bool typingSpamEnabled = false;       // Rapidly flickers the typing speech bubble on & off
    int typingSpamSpeedMs = 100;          // Strobe period (5ms .. 500ms)
    float typingSpamTimer = 0.0f;         // Internal timer accumulator
    bool typingSpamState = false;         // Current strobe cycle state

    bool isFakeShooting = false;          // True when actively executing repeated fake-shot action near ball
    bool isRealShooting = false;          // True when actively executing repeated real-shot action while holding 'N'
    bool suppressLocalKickHalo = false;   // Hides self white kick ring during zero-halo automated fake pulses
    bool fakeShotJustPulsed = false;      // True on tick immediately following a fake-shot 1-tick pulse
    bool kickJustPulsed = false;          // True on tick t+1 after an auto-kick fired, forces kick release (0) for 1 tick
    int kickCooldownWaitTicks = 0;        // Waiting cooldown ticks respecting host kickMin / SetKickRateLimit
    int fakeShotCooldownRemainingTicks = 0; // Cooldown timer preventing rapid re-triggering
    int realShotCadenceCounter = 0;       // Cadence counter for Hold [N] Real Shot mode
    int fakeShotCadenceCounter = 0;

    // Server-tick synchronization state (prevents Same-Frame Cancellation on mid-tick WASD events)
    uint32_t lastProcessedTick = 0xFFFFFFFFu;
    uint32_t activeKickPulseTick = 0xFFFFFFFFu;
    uint32_t forcedReleaseTick = 0xFFFFFFFFu;
    int suppressHaloReleaseTicks = 0;
    bool lastSlowMoveAllowed = true;
    void resetTickSync();

    // Computed tactical & trajectory data for current frame
    std::vector<Vec2> ballRollPath;       // Current ball velocity trajectory + wall bounces
    std::vector<Vec2> manualAimPath;      // Predicted ball trajectory if kicked right now from player's current angle
    std::vector<double> manualAimSpeeds;  // Speed at each point along manualAimPath (for Accurate Aim Line gradient)
    bool manualAimHitsGoal = false;       // True when simulated aim shot crosses a goal line
    double manualAimLaunchSpeed = 0.0;    // Initial post-kick ball speed (including collision bounce when accurate)
    bool manualAimIsNearBall = false;
    bool manualAimCanKick = false;        // True on 0ms real state when ball is inside kick range (<4.0u) & ready to shoot/pass

    // Real Soccer Superpower Assistant (JJRS / LDC Real Soccer servers)
    enum class RSSuperpowerState {
        None,
        Charging,      // Space held before avatar change
        SlideReady,    // Server avatar is 👟
        SprintReady,   // Server avatar is ⚡ or 💨
        Cancelled      // Cancelled / reset
    };

    bool rsHelperEnabled = true;          // Master toggle for Real Soccer superpowers helper & HUD
    bool rsSlideChainEnabled = false;     // Double Slide toggle: pressing Slide [C] triggers Slide -> Ball Touch -> Slide #2
    bool rsSlideShotEnabled = false;      // Slide Shot toggle (exclusive with Double Slide): auto-pulses Kick on exact 1-tick peak slide contact!
    bool rsSprintSlideEnabled = false;    // Sprint -> Slide toggle: pressing Sprint [V] arms Sprint -> Instant Shot -> Guided Slide
    bool rsOneTouchSlideEnabled = true;   // One-touch Slide hotkey ([C])
    bool rsOneTouchSprintEnabled = true;  // One-touch Sprint hotkey ([V])
    bool rsRoomDetected = false;          // True when in a Real Soccer room (auto-detected or enabled)

    bool rsMacroSlideTriggered = false;   // True while auto-charging for Slide
    bool rsMacroSprintTriggered = false;  // True while auto-charging for Sprint
    int rsMacroElapsedTicks = 0;          // Ticks macro has been holding Kick
    int rsDoubleSlideStage = 0;           // 0=off, 1=armed, 2=pre-touch charge, 3=slide1 flight, 4=guided slide2/sprint, 5=auto-shoot on contact
    int rsDoubleSlideGapTicks = 0;
    int rsDoubleSlideArmTicks = 0;        // Safety timeout while armed in Stage 1
    bool rsDoubleSlideTouchedBall = false;
    int rsDoubleSlidePostTouchTicks = 0;
    bool rsComboSprintToSlide = false;    // True for Sprint -> Instant Shot -> Slide [V]; false for Double Slide [C]
    bool rsComboSprintShotDone = false;   // True after the 1-tick instant shot on Sprint ball contact
    int rsSlideChainRemaining = 0;        // Number of chained follow-up slides remaining
    int rsSlidePreTicks = 25;             // Fallback max wait ticks
    int rsSlideFollowTicks = 22;          // Fixed 22t charge hold after ball touch -> Slide #2
    int rsManualKickTicks = 0;            // Ticks manual Kick has been held

    float rsCooldownRemainingMs = 0.0f;       // Shared server superpower cooldown (18000 ms)
    RSSuperpowerState rsCurrentState = RSSuperpowerState::None;
    float rsChargeProgress = 0.0f;        // 0.0 .. 1.0 (relative to 1983ms max charge)

    bool rsIsPowerAvailable() const { return rsCooldownRemainingMs <= 0.0f; }
    bool rsIsSlideAvailable() const { return true; }
    bool rsIsSprintAvailable() const { return true; }

    void triggerSlideMacro();
    int triggerDoubleSlideMacro(int extraSlides = 1, bool sprintToSlide = false);
    void triggerSprintMacro();
    void cancelMacros();
    bool isSlideMacroActive() const { return rsMacroSlideTriggered || rsDoubleSlideStage > 0; }
    void onCooldownNoticeReceived(int seconds);
    void updateTimers(float dtSeconds);

    // LDC / Custom Server Pass-Chain & Live Kick-Power Calibration hooks
    void resetMatchPowerTracking(const std::string& roomName);
    void onMatchReset();
    void onAuthoritativePlayerKick(const BallKickEvent& ev);
    void onAuthoritativeBallSpeedSet(uint32_t tick, const Vec2& newBallVel);

    // Analyze world state and update live trajectories
    // If realWorld (0-extrapolation authoritative world) is provided, live aim line,
    // teammate passing lead lines, and GK-aware goal strike pocket calculations are based on 0-extrapolation.
    void analyze(const World& renderWorld, const World* realWorld, uint32_t myPlayerId);

    // Simulate a ball trajectory with stadium wall/post bounces
    void simulateBallTrajectory(const World& world, Vec2 pos, Vec2 vel, int maxTicks, std::vector<Vec2>& outPoints) const;

    // Compute final input keyMask for current tick (manual play + server-tick-synced Stealth Auto-Goal & Zero-Halo Fake Shot)
    uint32_t computeInputMask(const World& renderWorld, const World* realWorld, uint32_t myPlayerId, uint32_t manualKeyMask, uint32_t lastSentMask, uint32_t simTick = 0xFFFFFFFFu);

    // Shared Penalty Goalkeeper Auto-Saver input generator (drives BOTH Penalty Practice GK Bot and live [8] toggle!)
    uint32_t computePenaltyGkInput(const World& authW, uint32_t gkPlayerId) const;

    // Full-Match Smart Goalkeeper AI [7]: multi-opponent awareness, angle-bisector cone, 1v1 sweep, wall-rebound saves & zero-own-goal clear
    uint32_t computeSmartGkInput(const World& authW, uint32_t gkPlayerId) const;

private:
    static constexpr int kMaxPassChainBins = 8;
    mutable std::mutex powerMutex;
    bool isLdcCustomRoom = false;
    bool ldcBoostObserved = false;
    bool useMultiplicativeBoost = true;
    int modelVoteMult = 0;
    int modelVoteImp = 0;

    int passChainTeam = 0;
    int passChainCount = 0;
    uint32_t lastKickerId = 0;
    int lastKickerTeam = 0;
    uint32_t lastKickTick = 0;
    uint32_t lastTrackedWorldTick = 0;
    bool wasMatchPaused = false;
    bool pendingAutoExcludeRefresh = false;
    int lastPlayerDiscIndex = -1;
    std::vector<uint32_t> lastStadiumGoalColors;

    // Frame-to-frame trajectory simulation cache (avoids re-simulating at 240-500 FPS when 60Hz state is unchanged)
    const Stadium* cachedRollStadium = nullptr;
    Vec2 cachedRollBallPos{1e18, 1e18};
    Vec2 cachedRollBallVel{1e18, 1e18};
    int cachedRollTicks = -1;
    bool cachedRollValid = false;

    const Stadium* cachedAimStadium = nullptr;
    Vec2 cachedAimBallPos{1e18, 1e18};
    Vec2 cachedAimBallVel{1e18, 1e18};
    Vec2 cachedAimMyPos{1e18, 1e18};
    Vec2 cachedAimMyVel{1e18, 1e18};
    int cachedAimTicks = -1;
    int cachedAimTeam = -1;
    int cachedAimChain = -1;
    bool cachedAimAccurate = false;
    bool cachedAimValid = false;

    bool hasPendingKickCalib = false;
    BallKickEvent pendingKickEv{};
    int pendingKickChain = 0;

    double chainMult[kMaxPassChainBins] = {1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0};
    double chainImpMult[kMaxPassChainBins] = {1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0};
    bool chainCalibrated[kMaxPassChainBins] = {false, false, false, false, false, false, false, false};

    Vec2 predictPostKickBallVelocity(const World& authW, const Disc& ball, const Vec2& ballVel, const Vec2& kickNormal,
                                     int myTeam, uint32_t myPlayerId, bool* outCalibrated = nullptr, int* outNextChain = nullptr) const;
    double evaluateAutoGoalAccuracy(const World& authW, uint32_t myPlayerId, int myTeam,
                                    const Vec2& pPos, const Vec2& bPos, const Vec2& bVel,
                                    int timeShiftTicks, double speedScale = 1.0) const;

public:
    static uint32_t getGoalColor(const Stadium& stadium, const Goal& g);
    static std::vector<uint32_t> getAvailableGoalColors(const Stadium& stadium);
};

} // namespace haxball

#pragma once

#include "../physics/world.hpp"
#include <cstdint>
#include <string>

namespace haxball {

enum class BotRole : int {
    Auto = 0,
    GK   = 1,
    DEF  = 2,
    MID  = 3,
    ST   = 4
};

enum class LanePref : int {
    Center = 0,
    Top    = -1,  // LB / LM / LW
    Bottom =  1   // RB / RM / RW
};

enum class BotSetPieceType : int {
    None     = 0,
    Corner   = 1,
    GoalKick = 2,
    ThrowIn  = 3,
    FreeKick = 4
};

inline const char* roleToString(BotRole r) {
    switch (r) {
        case BotRole::Auto: return "AUTO";
        case BotRole::GK:   return "GK";
        case BotRole::DEF:  return "DEF";
        case BotRole::MID:  return "MID";
        case BotRole::ST:   return "ST";
    }
    return "AUTO";
}

// Self-play & scenario-drill tunable tactical genome (50 high-impact football parameters, v4).
// Zero extra VPS CPU cost (all O(1) scalar lookups!). Saved/loaded via `pro_bot_genome_v4.json`.
struct BotGenome {
    int generation = 0;
    double fitness = 0.0;

    // [0..11] GK Mastery (12 params — incl. 20°-50° post-angle vulnerability & curve reading)
    double gkBisectorDepth       = 0.56;  // [0.30..0.75] 1v1 & box angle-closing depth multiplier
    double gkSmotherDepth        = 0.68;  // [0.40..0.85] isolated 1v1 smother depth multiplier
    double gkBoxRushMult         = 1.10;  // [0.75..1.55] boxDepth multiplier for sweeping/smothering loose balls
    double gkSlideMinTicks       = 17.0;  // [14.0..28.0] min flight ticks to trigger emergency dive slide
    double gkResponseAlpha       = 0.85;  // [0.35..1.00] smoothing alpha near own box (higher = snappier)
    double gkNearPostBias        = 0.35;  // [0.10..0.60] wide-ball near-post shading weight
    double gkAngle20_50Depth     = 0.62;  // [0.35..0.90] extra push-out depth against 20-50 deg post-angle shots
    double gkAngle20_50NearShade = 0.42;  // [0.15..0.68] near-post shading specifically for 20-50 deg angles
    double gkCrossInterceptDist  = 205.0; // [120..320]   distance out of goal GK steps to claim/punch crosses
    double gkBackPassPassMin     = 65.0;  // [35..120]    min pass score for GK distribution vs clear
    double gkReboundAlertDist    = 220.0; // [140..340]   distance at which GK locks onto rebound danger
    double gkCurveCompMult       = 1.00;  // [0.75..1.30] curve-gravity anticipation mult for GK saves

    // [12..21] Ball Control, Curve Interception & Steering (10 params)
    double interceptCurveLead    = 1.00;  // [0.75..1.25] curve-gravity lead multiplier in open-play intercepts
    double interceptTimeBias     = 0.0;   // [-2.0..+3.5] arrival tick bias for crisp interception
    double orbitTightness        = 3.0;   // [1.5..12.0]  moon-orbit wrap radius offset (sumR + orbitTightness)
    double dribbleDriveAhead     = 20.0;  // [10.0..30.0] drive-through distance when dribbling
    double dribbleLatCenter      = 0.55;  // [0.25..0.85] lateral centering gain during ball-carry
    double settleCoastScale      = 0.42;  // [0.25..0.65] braking/settling coast factor (steerSmoothSettle)
    double pursuitLeadTicks      = 2.0;   // [0.0..4.5]   lead ticks when chasing moving ball
    double touchControlSpeed     = 2.8;   // [1.5..4.5]   max ball speed for soft touch-control vs first-time kick
    double shieldOppDist         = 48.0;  // [30.0..80.0] distance at which carrier shields/evades tackler
    double firstTouchAngleTol    = 0.72;  // [0.50..0.95] alignment dot threshold for clean first-touch kicks

    // [22..31] Attack, Shooting & 1v1 Finishing (10 params)
    double shotMinProbBox        = 0.20;  // [0.12..0.42] min goal prob to shoot in the box
    double shotMinProbFar        = 0.34;  // [0.22..0.55] min goal prob to shoot outside box
    double shotMinSpdBox         = 1.65;  // [1.10..2.50] min arrival speed to rip shot in box
    double cutInDepthFrac        = 1.22;  // [0.95..1.55] pitchHalfX mult where wide carrier cuts inside
    double evadeCutY             = 0.50;  // [0.28..0.72] lateral cut-in strength in 1v1 dribbles
    double knockOnRunway         = 165.0; // [110..280]   clear runway ahead to trigger knock-on into space
    double knockOnOppGap         = 62.0;  // [35..120]    min opponent gap to knock-on
    double shotFarPostBias       = 0.55;  // [0.20..0.85] preference for far-post vs near-post placement
    double shotAngle20_50Bonus   = 0.16;  // [0.02..0.35] shot-confidence bonus from lethal 20-50 deg angles
    double finishBoxUrgency      = 1.00;  // [0.60..1.40] urgency multiplier for first-time box finishing

    // [32..39] Passing, Teamplay & Throw-Ins/Set Pieces (8 params)
    double passMinScoreMod       = 115.0; // [55..190]    pass score threshold under moderate pressure
    double passMinScoreOpen      = 215.0; // [130..310]   pass score threshold in open space
    double passCrossMin          = 70.0;  // [35..140]    min score to whip wing cross into box
    double passLeadMult          = 1.00;  // [0.60..1.45] lead-pass distance multiplier for moving teammates
    double passHoldTicks         = 5.0;   // [0.0..14.0]  composed hold ticks to bait defender before passing
    double giveAndGoBoost        = 95.0;  // [40..160]    forward 1-2 run depth after releasing a pass
    double throwInTargetDist     = 260.0; // [140..420]   preferred throw-in target distance
    double setPieceAimMargin     = 26.0;  // [12..48]     safe lane clearance margin on throw-ins/corners

    // [40..49] DEF/MID/ST Positioning, Pressing & 20s-CD Sprint/Slide (10 params)
    double midSupportDist        = 205.0; // [140..300]   ideal MID distance to ball-carrier in possession
    double midPressSlack         = 6.0;   // [1.0..12.0]  ticks slack for MID to actively press loose ball
    double stRunAheadDist        = 195.0; // [125..310]   ST depth ahead of ball in possession
    double stPressDepthFrac      = 0.80;  // [0.55..1.15] pitchHalfX mult where ST high-presses
    double defLineDepthFrac      = 0.52;  // [0.35..0.78] defensive line depth fraction when opp has ball
    double defMarkTightness      = 68.0;  // [35..110]    1-to-1 man-marking distance in defensive half
    double sprintChaseGap        = 160.0; // [110..300]   ball gap to spend 20s-CD Sprint chasing ball
    double sprintOffBallDist     = 255.0; // [180..420]   off-ball distance to spend 20s-CD Sprint
    double slideMinBallSpd       = 3.4;   // [2.5..5.0]   min ball speed for outfield 20s-CD Slide
    double slideMaxIntDiff       = 8.5;   // [4.0..14.0]  max intercept tick deficit for outfield Slide

    static constexpr int kParamCount = 50;
    void clamp();
    void toArray(double out[kParamCount]) const;
    void fromArray(const double in[kParamCount]);
    static void paramBounds(int idx, double& lo, double& hi);
    bool saveToFile(const std::string& path) const;
    bool loadFromFile(const std::string& path);
};

struct ProBotConfig {
    BotRole requestedRole = BotRole::Auto;
    LanePref lanePref = LanePref::Center;
    bool allowRsPowers = true; // Master enable for Real Soccer Slide (👟) & Sprint (⚡/💨)
    bool allowSlide = true;    // Dynamic override: false disables Slide (👟) only
    bool allowSprint = true;   // Dynamic override: false disables Sprint (💨) only
    uint32_t priorityMarkPlayerId = 0; // Dynamic override: prioritize covering/marking this opponent ID
    double passBiasDelta = 0.0;        // Dynamic override: <0 pass more, >0 shoot/dribble more
    double depthBias = 0.0;            // Dynamic override: <0 stay back, >0 push up
    BotGenome genome;
};

// High-intelligence, zero-allocation, O(1)-kinematics all-position Real Soccer AI brain.
// Features smooth human-like steering, 3-stage Real Soccer set-piece execution (Corners,
// Throw-Ins, Goal Kicks, Free Kicks), active Kick-and-Run, wing crossing, and Slide/Sprint.
class ProBotBrain {
public:
    ProBotConfig cfg;

    void reset();
    void setRole(BotRole role, LanePref lane = LanePref::Center);
    BotRole getEffectiveRole() const { return effectiveRole; }
    bool isRsRoomDetected() const { return rsRoomDetected; }
    bool isTakingSetPiece() const { return spStage > 0; }

    // Computes the 5-bit HaxBall key mask (1=U, 2=D, 4=L, 8=R, 16=Kick) for the current tick.
    // `pingMs` is used for subtle 0..2.2-tick RTT lead compensation on kicks and slide timing.
    uint32_t computeInput(const World& w, uint32_t myPlayerId, int pingMs, bool& outOneTickKickPulse);

private:
    BotRole effectiveRole = BotRole::GK;
    uint32_t lastAutoRoleTick = 0;
    int lastOrbitSide = 1;
    bool rsRoomDetected = false;

    // Real Soccer superpower state (Slide 👟 & Sprint ⚡/💨)
    bool chargingSlide = false;
    bool chargingSprint = false;
    int chargeTicks = 0;
    int rsPowerCooldownTicks = 0;
    bool kickPulsedLastTick = false;

    // 3-Stage Universal Set-Piece Executor state
    BotSetPieceType spType = BotSetPieceType::None;
    int spStage = 0;         // 0=inactive, 1=approach flush, 2=power charge, 3=whip/kick release
    int spMode = 2;          // 0=Olympic/Direct Goal, 1=Self Kick-and-Run, 2=Pass/Cross to teammate
    int spTicks = 0;
    int spChargeTicks = 0;
    bool spUseCurve = false;
    double spSpinSign = 1.0;
    uint32_t spTargetId = 0;
    Vec2 spTargetPos{0.0, 0.0};
    Vec2 spBallAnchor{0.0, 0.0};
    int spCooldownTicks = 0;

    // Smooth anti-shake steering & off-ball target filtering state
    uint32_t lastDirMask = 0u;
    int dirHoldTicks = 0;
    Vec2 smoothedOffBall{0.0, 0.0};
    bool hasSmoothedOffBall = false;
    int lastLaneIdx = -1;
    int knockOnCooldownTicks = 0;
    int followUpTicks = 0;
    int justPassedTicks = 0;          // Give-and-go (1-2) forward run timer right after releasing a pass
    int possessionHoldTicks = 0;      // Composed ball-control duration (bait defender before releasing pass)
    double smoothedCounterRisk = 0.0; // Smoothed 3-5s GK transition/counterattack danger estimate
    uint32_t lastMarkedOppId = 0;     // Hysteresis for 1-to-1 man-marking (prevents erratic switching)

    // Precomputed damping powers table powD[0..140] for O(1) exact kinematics
    double cachedDamp = -1.0;
    double powD[141]{};
    void ensurePowTable(double pDamp);
    void cancelSetPiece();

    double estimateReachTicksFast(const Vec2& pPos, const Vec2& pVel, const Vec2& tgt,
                                  double hitRadius, double pAccel, double pDamp, double vMax) const;
    double maxReachDistInTicks(const Vec2& pPos, const Vec2& pVel, const Vec2& tgt,
                               double ticks, double pDamp, double vMax, double speedMult = 1.0) const;

    static void applyAntiBehindGoalGuard(const Stadium& st, const Disc& me, int myTeam, double myR, Vec2& moveTarget);
    uint32_t steerSmoothSettle(const Disc& me, const Vec2& target, double pAccel, double pDamp, double deadzone);
    uint32_t steerPursuit(const Disc& me, const Vec2& target, double pDamp, double vMax, bool urgent);
};

} // namespace haxball

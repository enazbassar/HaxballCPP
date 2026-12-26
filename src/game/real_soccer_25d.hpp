#pragma once

#include "../net/haxball_server.hpp"
#include "../physics/stadium.hpp"
#include "../physics/world.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>

namespace haxball {

struct Vec3 {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
};

struct ScreenProj {
    double sx = 0.0;
    double sy = 0.0;
    double scale = 1.0;
};

class RealSoccer25D {
public:
    // Fixed stadium disc indices (58 total, well under HaxBall's 255 limit)
    static constexpr int kBallDisc = 0;             // 3D-projected Ball (with exact parabolic ygravity!)
    static constexpr int kBallShadowDisc = 1;       // Ball ground shadow (glued to grass at Z=0)
    static constexpr int kBallLandingDisc = 2;      // Competitive landing-zone marker for high lobs!
    static constexpr int kBallTrailStart = 3;       // 3..5 (3 fading power-shot trail dots)
    static constexpr int kBallTrailCount = 3;
    static constexpr int kScoreTriggerDisc = 6;     // Off-screen invisible trigger for official scoreboard
    static constexpr int kRedBlockerDisc = 7;       // Set-piece blocker
    static constexpr int kBlueBlockerDisc = 8;      // Set-piece blocker
    static constexpr int kGoalPostStart = 9;        // 9..12 (4 ground goalpost bases)
    static constexpr int kCornerFlagStart = 13;     // 13..16 (4 corner flag tips)
    static constexpr int kThrowLineStart = 17;      // 17..24 (4 sideline joint pairs)
    static constexpr int kPlayerShadowStart = 25;   // 25..32 (8 permanent 4v4 player ground shadows)
    static constexpr int kPlayerHeadStart = 33;     // 33..40 (8 permanent 4v4 2.5D player head discs)
    static constexpr int kPlayerVisualSlots = 8;
    static constexpr int kGoalFxStart = 41;         // 41..46 (6 goal celebration spark discs)
    static constexpr int kGoalFxCount = 6;
    // Per-player private HUD discs (updated ONLY via targeted ImmediateAction packet 6!)
    static constexpr int kHudStamBgL = 47;
    static constexpr int kHudStamBgR = 48;
    static constexpr int kHudStamOkL = 49;
    static constexpr int kHudStamOkR = 50;
    static constexpr int kHudStamLowL = 51;
    static constexpr int kHudStamLowR = 52;
    static constexpr int kHudPowBgL = 53;
    static constexpr int kHudPowBgR = 54;
    static constexpr int kHudPowFillL = 55;
    static constexpr int kHudPowFillR = 56;
    static constexpr int kHudPowTip = 57;
    static constexpr int kTotalStadiumDiscs = 58;

    // 4v4 3D World Pitch Dimensions
    static constexpr double kPitchHalfW = 760.0;
    static constexpr double kPitchHalfH = 400.0;
    static constexpr double kGoalHalfW = 94.0;
    static constexpr double kGoalDepth = 74.0;
    static constexpr double kCrossbarHeight = 58.0;

    // 3D Broadcast Camera Parameters
    static constexpr double kCamYTilt = 0.68;
    static constexpr double kCamZLift = 0.92;
    static constexpr double kPerspFar = 0.84;
    static constexpr double kPerspNear = 1.12;

    // Competitive 3D Physics Constants (Deterministic & Predictable)
    static constexpr double kBallBaseRadius = 7.6;
    static constexpr double kPlayerBaseRadius = 13.5;
    static constexpr double kStandingHeadZ = 25.0;
    static constexpr double kBallGravity = 0.165;
    static constexpr double kPlayerGravity = 0.22;
    static constexpr double kJumpInitialVz = 4.6;   // Peak z ≈ 48.0 (~0.70s hang time)
    static constexpr int kMaxChargeTicks = 48;      // ~0.80s to 100% power

    // Exact 3D Broadcast Camera Projection & Closed-Form Ground Inverse
    static ScreenProj project3D(double wx, double wy, double wz);
    static Vec2 project3DVel(double wx, double wy, double wz, double vx, double vy, double vz);
    static Vec2 unprojectGround(double sx, double sy);

    RealSoccer25D() = default;

    static std::shared_ptr<Stadium> createStadium();

    void attach(HaxballServer& server);

    struct Ball3D {
        double x = 0.0, y = 0.0, z = 0.0;
        double vx = 0.0, vy = 0.0, vz = 0.0;
        double spin = 0.0;
        Vec2 spinDir{0.0, 0.0};
        int crossbarCooldown = 0;
        bool inGoalNet = false;
        bool landingMarkerVisible = false;
        int trailTimer = 0;
        double lastShotSpeedKmh = 0.0;
        std::string lastShotTag;
        int32_t color = 0xFFFFFF;
        uint32_t lastSyncFrame = 0;
    };

    enum class ActionMode {
        Idle,
        PendingTapOrSprint,
        Sprinting,
        ChargingShot
    };

    struct PlayerState {
        double wx = 0.0, wy = 0.0;
        double wvx = 0.0, wvy = 0.0;
        double z = 0.0, vz = 0.0;
        bool groundInitialized = false;

        double stamina = 100.0;
        bool exhausted = false;
        int staminaRegenDelay = 0;

        int jumpCooldown = 0;
        int visualSlot = -1; // Permanent 4v4 slot for 2.5D Foot Shadow + Head Disc!
        bool jumpingOverBall = false;

        bool prevXHeld = false;
        int xHoldTicks = 0;
        ActionMode mode = ActionMode::Idle;
        int chargeTicks = 0;

        Vec2 lastMoveDir{1.0, 0.0};
        Vec2 appliedGrav{0.0, 0.0};
        float lastSentRadius = 13.5f;

        uint32_t lastHudFrame = 0;
        bool hudVisible = false;
        bool powHudVisible = false;
    };

    void onTick(HaxballServer& server, World& world, uint32_t frame);
    void resetMatchState(HaxballServer& server, World& world);

    // Offline self-test helpers
    const Ball3D& getBallState() const { return ball; }
    void setBallWorldPosForTest(double x, double y, double z = 0.0) {
        ball.x = x; ball.y = y; ball.z = z;
        ball.vx = ball.vy = ball.vz = 0.0;
        ball.inGoalNet = false;
    }
    const PlayerState* getPlayerState(uint32_t playerId) const;

private:
    enum class SetPieceType { None, ThrowIn, Corner, GoalKick };

    struct TouchRecord {
        uint32_t playerId = 0;
        std::string name;
        int team = 0;
        uint32_t frame = 0;
    };

    void updatePlayers(HaxballServer& server, World& world, uint32_t frame);
    void releaseChargedShot(HaxballServer& server, World& world, const Player& player, PlayerState& ps, uint32_t frame);
    void triggerJump(HaxballServer& server, const Player& player, PlayerState& ps);
    void stepBall3D(HaxballServer& server, World& world, uint32_t frame);
    void syncBallVisuals(HaxballServer& server, uint32_t frame, bool force);
    void triggerOfficialGoal(HaxballServer& server, int scoringTeam);
    void updateSetPieces(HaxballServer& server, World& world, uint32_t frame);
    void clearSetPieceBarriers(HaxballServer& server, World& world);
    void updatePlayerHud(HaxballServer& server, const World& world, const Player& player, PlayerState& ps, uint32_t frame);
    void hidePlayerHud(HaxballServer& server, uint32_t playerId, PlayerState& ps);
    void triggerGoalCelebration(HaxballServer& server, const World& world, int scoringTeam);
    void updateGoalCelebration(HaxballServer& server, uint32_t frame);
    void recordTouch(const Player& p, uint32_t frame);
    int allocateVisualSlot(uint32_t playerId);
    void releaseVisualSlot(HaxballServer& server, PlayerState& ps);

    Ball3D ball;
    std::unordered_map<uint32_t, PlayerState> playerStates;
    uint32_t visualSlotOwner[kPlayerVisualSlots] = {};
    Vec3 ballTrailHistory[kBallTrailCount] = {};

    int lastMatchState = -1;
    bool inPlay = true;
    SetPieceType setPiece = SetPieceType::None;
    int setPieceTeam = 0;
    uint32_t setPieceStartFrame = 0;
    Vec2 setPieceBallPos{0.0, 0.0};
    int scoreTriggerResetTicks = 0;

    TouchRecord lastTouch;
    TouchRecord prevTouch;

    bool goalFxActive = false;
    uint32_t goalFxStartFrame = 0;
    int goalFxTeam = 0;
};

} // namespace haxball

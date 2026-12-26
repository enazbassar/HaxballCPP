#pragma once

#include "../physics/world.hpp"
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>

namespace haxball {

// Continuous open-play + set-piece Real Soccer mechanics calibrated to LDCxERS replays:
//  - Constant stadium ball invMass in open play (no JJRS teamplayBoost inflation) + pass-chain color indicator
//  - Exact LDCxERS Slide (👟, hold 20..60t -> 3.4x burst + -0.026 drag for 0.9s + 3s slowdown, 23s CD)
//  - Exact LDCxERS Sprint (💨, hold 60..100t -> +0.08 gravity boost for 1.0s, 18s CD)
//  - Real LDCxERS Set Pieces: Throw-Ins, Corners (r=420 barrier), and Goal Kicks (r=220 barrier) + `onBallOut` hook
class LdcRulesEngine {
public:
    std::function<void(const std::string&, uint32_t color)> onAnnounce;
    std::function<void(int offendingTeam)> onBallOut;
    std::function<void(int offendingTeam)> onSlideFoul;
    std::function<void(int team)> onCleanBallSlide;
    std::function<void(int team)> onSlideWhiff;

    void reset(World& w);
    void preStep(World& w);
    void postStep(World& w);
    void onBallKicked(World& w, const BallKickEvent& ev);
    void onGoal(World& w);

    int getPassChain() const { return boostCount; }

private:
    struct RsPlayerPower {
        int holdTicks = 0;
        int slideTicksLeft = 0;
        Vec2 slideGravity{0.0, 0.0};
        int sprintTicksLeft = 0;
        Vec2 sprintGravity{0.0, 0.0};
        int slowdownTicksLeft = 0;
        int cooldownTicks = 0;
        bool wasHoldingKick = false;
        bool slideHitBall = false;
        bool slideHitOpp = false;
        bool slideNeeded = false;
    };

    double baseBallInvMass = 1.235;
    uint32_t lastTouchPlayerId = 0;
    int lastTouchTeam = 0;
    uint32_t lastKickPlayerId = 0;
    int lastKickTeam = 0;
    int boostCount = 0;
    int setPieceTicksLeft = 0;
    int setPieceTakerTeam = 0;
    uint32_t rngState = 0x12345678u;

    std::unordered_map<uint32_t, RsPlayerPower> powers;

    void hideBarriers(World& w);
    void applyTeamplayBallProps(World& w, int team);
};

} // namespace haxball

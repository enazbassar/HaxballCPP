#include "ldc_rules_engine.hpp"

#include <algorithm>
#include <cmath>

namespace haxball {

namespace {

// Exact JJRS teamplay boost curve: (1 / (1 + e^(-boostCount * 0.4)) - 0.5) * 2
double boostToCoef(int count) {
    if (count <= 0) return 0.0;
    return (1.0 / (1.0 + std::exp(-static_cast<double>(count) * 0.4)) - 0.5) * 2.0;
}

uint32_t blendColor(uint32_t c1, uint32_t c2, double t) {
    t = std::clamp(t, 0.0, 1.0);
    int r1 = (c1 >> 16) & 0xFF, g1 = (c1 >> 8) & 0xFF, b1 = c1 & 0xFF;
    int r2 = (c2 >> 16) & 0xFF, g2 = (c2 >> 8) & 0xFF, b2 = c2 & 0xFF;
    int r = static_cast<int>(std::round(r1 + (r2 - r1) * t));
    int g = static_cast<int>(std::round(g1 + (g2 - g1) * t));
    int b = static_cast<int>(std::round(b1 + (b2 - b1) * t));
    return (static_cast<uint32_t>(r) << 16) | (static_cast<uint32_t>(g) << 8) | static_cast<uint32_t>(b);
}

} // namespace

void LdcRulesEngine::reset(World& w) {
    lastTouchPlayerId = 0;
    lastTouchTeam = 0;
    lastKickPlayerId = 0;
    lastKickTeam = 0;
    boostCount = 0;
    setPieceTicksLeft = 0;
    setPieceTakerTeam = 0;
    powers.clear();

    if (w.stadium && !w.stadium->discs.empty() && w.stadium->discs[0].invMass > 0.01) {
        baseBallInvMass = w.stadium->discs[0].invMass;
    } else if (!w.discs.empty() && w.discs[0].invMass > 0.01) {
        baseBallInvMass = w.discs[0].invMass;
    } else {
        baseBallInvMass = 1.235;
    }

    if (!w.discs.empty()) {
        w.discs[0].invMass = baseBallInvMass;
        w.discs[0].gravity = Vec2(0.0, 0.0);
        w.discs[0].color = 0xFFFFFF;
    }
    for (auto& p : w.players) {
        p.headlessAvatar.reset();
        if (p.discIndex >= 0 && p.discIndex < (int)w.discs.size()) {
            w.discs[p.discIndex].gravity = Vec2(0.0, 0.0);
        }
    }
    hideBarriers(w);
}

void LdcRulesEngine::hideBarriers(World& w) {
    if (w.discs.size() > 1) {
        w.discs[1].pos = Vec2(-1311.0, -19.0);
        w.discs[1].radius = 0.0;
    }
    if (w.discs.size() > 2) {
        w.discs[2].pos = Vec2(-1310.0, 29.0);
        w.discs[2].radius = 0.0;
    }
}

void LdcRulesEngine::applyTeamplayBallProps(World& w, int team) {
    if (w.discs.empty()) return;
    double coef = boostToCoef(boostCount);
    // LDCxERS: keep ball invMass constant at stadium baseBallInvMass in open play (no JJRS lightness inflation!)
    w.discs[0].invMass = baseBallInvMass;
    if (boostCount <= 0 || (team != 1 && team != 2)) {
        w.discs[0].color = 0xFFFFFF;
    } else {
        uint32_t targetCol = (team == 1) ? 0xD10000 : 0x0700D1;
        w.discs[0].color = blendColor(0xFFFFFF, targetCol, coef);
    }
}

void LdcRulesEngine::onGoal(World& w) {
    boostCount = 0;
    lastKickTeam = 0;
    lastKickPlayerId = 0;
    lastTouchTeam = 0;
    lastTouchPlayerId = 0;
    if (!w.discs.empty()) {
        w.discs[0].gravity = Vec2(0.0, 0.0);
        applyTeamplayBallProps(w, 0);
    }
}

void LdcRulesEngine::preStep(World& w) {
    if (!w.hasMatch || w.discs.empty() || w.matchState != 1) return;

    const auto& ball = w.discs[0];
    double bR = (ball.radius > 1.0) ? ball.radius : 7.6;

    // Exact JJRS/LDC Slide (👟), Sprint (💨), Slowdown, and Cooldown (🚫)
    for (auto& p : w.players) {
        if (p.team == 0 || p.discIndex < 0 || p.discIndex >= (int)w.discs.size()) continue;
        auto& ps = powers[p.id];
        Disc& pd = w.discs[p.discIndex];
        double pR = (pd.radius > 1.0) ? pd.radius : 14.0;
        double gap = std::hypot(ball.pos.x - pd.pos.x, ball.pos.y - pd.pos.y) - (pR + bR);

        if (ps.cooldownTicks > 0) ps.cooldownTicks--;

        // Active slide drag (900ms = 54t) -> transitions into 3s (180t) slowdown (0.13)
        if (ps.slideTicksLeft > 0) {
            ps.slideTicksLeft--;
            pd.gravity = ps.slideGravity;
            if (ps.slideTicksLeft == 0) {
                ps.slowdownTicksLeft = 180; // Exact JJRS 3.0s post-slide slowdown!
                pd.gravity = Vec2(0.0, 0.0);
                if (!ps.slideHitOpp) {
                    if (ps.slideHitBall && ps.slideNeeded) {
                        if (onCleanBallSlide) onCleanBallSlide(p.team);
                    } else if (!ps.slideHitBall) {
                        if (onSlideWhiff) onSlideWhiff(p.team);
                    }
                }
                ps.slideHitBall = false;
                ps.slideHitOpp = false;
                ps.slideNeeded = false;
            }
        } else if (ps.sprintTicksLeft > 0) {
            // Active sprint gravity (+0.08 along launch vector for 1.0s = 60t)
            ps.sprintTicksLeft--;
            pd.gravity = ps.sprintGravity;
            if (ps.sprintTicksLeft == 0) {
                pd.gravity = Vec2(0.0, 0.0);
            }
        } else if (ps.slowdownTicksLeft > 0) {
            // Exact JJRS applySlowdown(): gravity = -speed * 0.13
            ps.slowdownTicksLeft--;
            pd.gravity = Vec2(-pd.speed.x * 0.13, -pd.speed.y * 0.13);
            if (ps.slowdownTicksLeft == 0) {
                pd.gravity = Vec2(0.0, 0.0);
            }
        } else {
            pd.gravity = Vec2(0.0, 0.0);
        }

        bool holdingKick = ((p.input & 16u) != 0);
        bool canCharge = (holdingKick && gap > 14.0 && ps.slowdownTicksLeft == 0 && ps.slideTicksLeft == 0);

        if (canCharge) {
            ps.holdTicks++;
            if (ps.holdTicks > 20 && ps.holdTicks < 60) {
                p.headlessAvatar = "👟";
            } else if (ps.holdTicks >= 60 && ps.holdTicks < 100) {
                p.headlessAvatar = "⚡";
            } else if (ps.holdTicks >= 100) {
                p.headlessAvatar.reset();
            }
        } else {
            // Trigger on X release!
            if (ps.wasHoldingKick && !holdingKick && ps.slowdownTicksLeft == 0 && ps.slideTicksLeft == 0) {
                if (ps.holdTicks > 20 && ps.holdTicks < 60 && ps.cooldownTicks == 0) {
                    // Exact JJRS Slide: speed *= 3.4, gravity = -oldSpeed * 0.026 for 54t, 23s CD!
                    double ox = pd.speed.x;
                    double oy = pd.speed.y;
                    pd.speed.x = ox * 3.4;
                    pd.speed.y = oy * 3.4;
                    ps.slideGravity = Vec2(-ox * 0.026, -oy * 0.026);
                    ps.slideTicksLeft = 54;
                    ps.cooldownTicks = 1200; // 20s cooldown
                    ps.slideHitBall = false;
                    ps.slideHitOpp = false;
                    double ballSpd = std::hypot(ball.speed.x, ball.speed.y);
                    ps.slideNeeded = (gap > 42.0 || ballSpd > 2.8);
                } else if (ps.holdTicks >= 60 && ps.holdTicks < 100 && ps.cooldownTicks == 0) {
                    // Exact Sprint: gravity = unit(speed) * 0.08 for 60t, 20s CD!
                    double mag = std::hypot(pd.speed.x, pd.speed.y);
                    if (mag > 1e-4) {
                        ps.sprintGravity = Vec2((pd.speed.x / mag) * 0.08, (pd.speed.y / mag) * 0.08);
                        ps.sprintTicksLeft = 60;
                        ps.cooldownTicks = 1200; // 20s cooldown
                    }
                }
            }
            ps.holdTicks = 0;

            if (ps.slideTicksLeft > 0) p.headlessAvatar = "👟";
            else if (ps.sprintTicksLeft > 0) p.headlessAvatar = "⚡";
            else if (ps.cooldownTicks > 0) p.headlessAvatar = "🚫";
            else p.headlessAvatar.reset();
        }
        ps.wasHoldingKick = holdingKick;
    }
}

void LdcRulesEngine::onBallKicked(World& w, const BallKickEvent& ev) {
    if (w.discs.empty()) return;

    lastTouchPlayerId = ev.playerId;
    lastTouchTeam = ev.team;

    // Exact JJRS teamplayBoost: increments on same-team kicks, resets on opponent kick!
    if (lastKickTeam == 0 || lastKickTeam == ev.team) {
        if (ev.playerId != lastKickPlayerId) {
            boostCount++;
        }
    } else {
        boostCount = 0;
    }
    lastKickPlayerId = ev.playerId;
    lastKickTeam = ev.team;
    applyTeamplayBallProps(w, ev.team);

    // Authentic LDCxERS curve spin: kicking while cutting sideways imparts perpendicular gravity
    // (calibrated to LDCxERS replay range |g| in [0.0002 .. 0.1736], decaying by 0.735^(1/7) = 0.957/tick)
    if (const Player* kp = w.getPlayer(ev.playerId); kp && kp->discIndex >= 0 && kp->discIndex < (int)w.discs.size()) {
        const Disc& kd = w.discs[kp->discIndex];
        double bvMag = std::hypot(ev.postBallVel.x, ev.postBallVel.y);
        if (bvMag > 2.5) {
            double bx = ev.postBallVel.x / bvMag;
            double by = ev.postBallVel.y / bvMag;
            // Perpendicular unit vector (-by, bx)
            double px = -by, py = bx;
            double latSpeed = kd.speed.x * px + kd.speed.y * py;
            if (std::abs(latSpeed) > 0.35) {
                double gMag = std::clamp(-latSpeed * 0.032, -0.14, 0.14);
                w.discs[0].gravity.x = px * gMag;
                w.discs[0].gravity.y = py * gMag;
            } else {
                w.discs[0].gravity = Vec2(0.0, 0.0);
            }
        }
    }
}

void LdcRulesEngine::postStep(World& w) {
    if (!w.hasMatch || w.discs.empty() || w.matchState != 1) return;

    auto& ball = w.discs[0];
    double bR = (ball.radius > 1.0) ? ball.radius : 7.6;

    // Exact LDCxERS curve decay: 0.7350 every 7 ticks => 0.9570 per tick, snap to 0 below 0.0002
    ball.gravity.x *= 0.957;
    ball.gravity.y *= 0.957;
    if (std::hypot(ball.gravity.x, ball.gravity.y) < 0.0002) {
        ball.gravity.x = 0.0;
        ball.gravity.y = 0.0;
    }

    // Track physical touches so opponent deflections/steals reset teamplay boost
    // Also detect slide fouls (hitting an opponent while sliding -> yellow/red card!) and clean ball slides
    for (const auto& p : w.players) {
        if (p.team == 0 || p.discIndex < 0 || p.discIndex >= (int)w.discs.size()) continue;
        const Disc& pd = w.discs[p.discIndex];
        double pR = (pd.radius > 1.0) ? pd.radius : 14.0;
        double d = std::hypot(ball.pos.x - pd.pos.x, ball.pos.y - pd.pos.y);
        auto itPow = powers.find(p.id);
        bool isSliding = (itPow != powers.end() && itPow->second.slideTicksLeft > 0);
        if (d <= pR + bR + 1.4) {
            if (isSliding) itPow->second.slideHitBall = true;
            if (lastTouchTeam != 0 && p.team != lastTouchTeam && boostCount > 0) {
                boostCount = 0;
                applyTeamplayBallProps(w, 0);
            }
            lastTouchPlayerId = p.id;
            lastTouchTeam = p.team;
        }
        if (isSliding && !itPow->second.slideHitOpp) {
            for (const auto& opp : w.players) {
                if (opp.team == 0 || opp.team == p.team || opp.discIndex < 0 || opp.discIndex >= (int)w.discs.size()) continue;
                const Disc& od = w.discs[opp.discIndex];
                double oR = (od.radius > 1.0) ? od.radius : 14.0;
                if (std::hypot(od.pos.x - pd.pos.x, od.pos.y - pd.pos.y) <= pR + oR + 2.5) {
                    itPow->second.slideHitOpp = true;
                    if (onSlideFoul) onSlideFoul(p.team);
                    break;
                }
            }
        }
    }

    // LDCxERS Set-Piece Barrier: clear once taking team kicks/moves ball or after 7s shot clock!
    if (setPieceTicksLeft > 0) {
        setPieceTicksLeft--;
        int barIdx = (setPieceTakerTeam == 2) ? 1 : 2;
        bool ballMoved = (std::hypot(ball.speed.x, ball.speed.y) > 0.55);
        if (!ballMoved && barIdx < (int)w.discs.size() && w.discs[barIdx].radius > 10.0) {
            double d = std::hypot(ball.pos.x - w.discs[barIdx].pos.x, ball.pos.y - w.discs[barIdx].pos.y);
            if (d > 14.0) ballMoved = true;
        }
        if (ballMoved || setPieceTicksLeft == 0) {
            hideBarriers(w);
            setPieceTicksLeft = 0;
            setPieceTakerTeam = 0;
        }
    }

    // Authentic LDCxERS Throw-Ins, Corners & Goal Kicks:
    //   disc[1] (cMask=['red'])  blocks ONLY Red  when Blue takes the set piece!
    //   disc[2] (cMask=['blue']) blocks ONLY Blue when Red takes the set piece!
    //   If lastTouchTeam is unknown (0), randomly pick Red or Blue!
    if (w.stadium && setPieceTicksLeft == 0) {
        double bgW = (w.stadium->bgWidth > 100.0) ? w.stadium->bgWidth : 1150.0;
        double bgH = (w.stadium->bgHeight > 100.0) ? w.stadium->bgHeight : 611.5;
        double goalHalfW = 124.0;
        if (!w.stadium->goals.empty()) {
            goalHalfW = std::max(20.0, 0.5 * std::abs(w.stadium->goals[0].p1.y - w.stadium->goals[0].p0.y));
        }

        bool outSide = (std::abs(ball.pos.y) > bgH + bR);
        bool outEnd  = (std::abs(ball.pos.y) > goalHalfW + 2.0) && (std::abs(ball.pos.x) > bgW + bR);

        if (outSide || outEnd) {
            int offending = (lastTouchTeam == 1 || lastTouchTeam == 2) ? lastTouchTeam : 0;
            if (offending == 0) {
                // Unknown last touch -> deterministic xorshift random team choice
                rngState ^= (rngState << 13);
                rngState ^= (rngState >> 17);
                rngState ^= (rngState << 5);
                offending = (rngState & 1u) ? 1 : 2;
            }
            if (onBallOut) onBallOut(offending);

            int takerTeam = (offending == 1) ? 2 : 1;
            int barIdx = (takerTeam == 2) ? 1 : 2; // disc[1] blocks Red; disc[2] blocks Blue

            ball.speed = Vec2(0.0, 0.0);
            ball.gravity = Vec2(0.0, 0.0);
            if (boostCount > 0) {
                boostCount = 0;
                applyTeamplayBallProps(w, 0);
            }
            hideBarriers(w);

            double barRadius = 150.0;
            if (outSide) {
                // Throw-in right on the sideline (only takerTeam can approach!)
                ball.pos.x = std::clamp(ball.pos.x, -bgW + 40.0, bgW - 40.0);
                ball.pos.y = (ball.pos.y >= 0.0) ? (bgH - 2.0) : (-bgH + 2.0);
                barRadius = 150.0;
            } else {
                bool onRightEnd = (ball.pos.x > 0.0);
                bool defTouchedLast = (onRightEnd && offending == 2) || (!onRightEnd && offending == 1);
                double endSign = onRightEnd ? 1.0 : -1.0;
                double ySign = (ball.pos.y >= 0.0) ? 1.0 : -1.0;
                if (defTouchedLast) {
                    // Corner kick
                    ball.pos = Vec2(endSign * (bgW - 10.0), ySign * (bgH - 21.5));
                    barRadius = 380.0;
                } else {
                    // Goal kick
                    ball.pos = Vec2(endSign * (bgW - 90.0), ySign * 95.0);
                    barRadius = 220.0;
                }
            }

            if (barIdx < (int)w.discs.size()) {
                w.discs[barIdx].pos = ball.pos;
                w.discs[barIdx].radius = barRadius;
                w.discs[barIdx].cMask = (takerTeam == 2) ? 2 : 4; // Block ONLY the offending team!
            }
            setPieceTakerTeam = takerTeam;
            setPieceTicksLeft = 420; // 7s max before auto-clear
        }
    }
}

} // namespace haxball

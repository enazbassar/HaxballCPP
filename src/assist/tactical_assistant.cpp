#include "tactical_assistant.hpp"
#include <cmath>
#include <algorithm>

namespace haxball {

static inline double fastHypot(double dx, double dy) {
    return std::sqrt(dx * dx + dy * dy);
}

static Vec2 safeNormalize(const Vec2& v, const Vec2& fallback = Vec2(1.0, 0.0)) {
    double len = fastHypot(v.x, v.y);
    if (len < 1e-8) return fallback;
    return Vec2(v.x / len, v.y / len);
}

// Compute the velocity-compensated contact normal u* so that (v_ball + kickImpulse * u*) points along desiredDir
static Vec2 computeVelocityCompensatedKickNormal(const Vec2& ballVel, double kickImpulse, const Vec2& desiredDir) {
    Vec2 d = safeNormalize(desiredDir);
    double parallel = ballVel.x * d.x + ballVel.y * d.y;
    Vec2 vPerp(ballVel.x - parallel * d.x, ballVel.y - parallel * d.y);
    double perpMag = fastHypot(vPerp.x, vPerp.y);

    if (kickImpulse <= 1e-5 || perpMag >= kickImpulse * 0.88) {
        return d;
    }
    double forwardComp = std::sqrt(std::max(0.0, kickImpulse * kickImpulse - perpMag * perpMag));
    Vec2 comp(forwardComp * d.x - vPerp.x, forwardComp * d.y - vPerp.y);
    return safeNormalize(comp, d);
}

// Pre-filtered stadium ball-collider cache (avoids scanning 150+ cosmetic lines/vertices on every physics tick!)
struct BallColliderCache {
    const Stadium* stadium = nullptr;
    int32_t ballCMask = 0;
    int32_t ballCGroup = 0;
    size_t segCount = 0;
    size_t vertCount = 0;
    std::vector<size_t> planeIndices;
    std::vector<size_t> segIndices;
    std::vector<size_t> vertIndices;
};

static const BallColliderCache& getBallColliderCache(const Stadium& st, int32_t cMask, int32_t cGroup) {
    static thread_local BallColliderCache cache;
    if (cache.stadium == &st && cache.ballCMask == cMask && cache.ballCGroup == cGroup &&
        cache.segCount == st.segments.size() && cache.vertCount == st.vertices.size()) {
        return cache;
    }
    cache.stadium = &st;
    cache.ballCMask = cMask;
    cache.ballCGroup = cGroup;
    cache.segCount = st.segments.size();
    cache.vertCount = st.vertices.size();
    cache.planeIndices.clear();
    cache.segIndices.clear();
    cache.vertIndices.clear();
    for (size_t i = 0; i < st.planes.size(); ++i) {
        if ((st.planes[i].cMask & cGroup) != 0 && (cMask & st.planes[i].cGroup) != 0)
            cache.planeIndices.push_back(i);
    }
    for (size_t i = 0; i < st.segments.size(); ++i) {
        if ((st.segments[i].cMask & cGroup) != 0 && (cMask & st.segments[i].cGroup) != 0)
            cache.segIndices.push_back(i);
    }
    for (size_t i = 0; i < st.vertices.size(); ++i) {
        if ((st.vertices[i].cMask & cGroup) != 0 && (cMask & st.vertices[i].cGroup) != 0)
            cache.vertIndices.push_back(i);
    }
    return cache;
}

// Exact Haxball ball vs static stadium collisions (static discs/posts, planes, straight & curved segments, vertices)
static void resolveBallStaticCollisions(const World& world, const Disc& ball, Vec2& pos, Vec2& vel,
                                        int& bounceCount, double& minPostClearance) {
    const auto& st = *world.stadium;
    const auto& planes = st.planes;
    const auto& segments = st.segments;
    const auto& vertices = st.vertices;
    const int numVertices = static_cast<int>(vertices.size());

    double r = ball.radius > 1.0 ? ball.radius : 10.0;
    double bCoef = ball.bCoef;
    int32_t cMask = ball.cMask;
    int32_t cGroup = ball.cGroup;
    const auto& coll = getBallColliderCache(st, cMask, cGroup);

    // 1. Static discs (goalposts & immovable barriers)
    const size_t numDiscs = world.discs.size();
    for (size_t di = 1; di < numDiscs; ++di) {
        const auto& d = world.discs[di];
        if (d.invMass != 0.0 || d.radius <= 0.0) continue;
        if ((d.cMask & cGroup) == 0 || (cMask & d.cGroup) == 0) continue;
        double rx = pos.x - d.pos.x;
        double ry = pos.y - d.pos.y;
        double sumR = r + d.radius;
        // Fast bounding-box reject before sqrt!
        if (std::abs(rx) > sumR + 40.0 || std::abs(ry) > sumR + 40.0) continue;
        double dist = fastHypot(rx, ry);
        double clearance = dist - sumR;
        if (clearance < minPostClearance) minPostClearance = clearance;
        if (dist > 1e-6 && dist < sumR) {
            double nx = rx / dist;
            double ny = ry / dist;
            pos.x += nx * (sumR - dist);
            pos.y += ny * (sumR - dist);
            double vn = vel.x * nx + vel.y * ny;
            if (vn < 0.0) {
                double restitution = bCoef * d.bCoef + 1.0;
                vel.x -= nx * vn * restitution;
                vel.y -= ny * vn * restitution;
                bounceCount++;
            }
        }
    }

    // 2. Planes (pre-filtered)
    for (size_t pi : coll.planeIndices) {
        const auto& q = planes[pi];
        double H = q.normal.x;
        double W = q.normal.y;
        double s = q.dist - (H * pos.x + W * pos.y) + r;
        if (s > 0.0) {
            pos.x += H * s;
            pos.y += W * s;
            double velDot = vel.x * H + vel.y * W;
            if (velDot < 0.0) {
                velDot *= bCoef * q.bCoef + 1.0;
                vel.x -= velDot * H;
                vel.y -= velDot * W;
                bounceCount++;
            }
        }
    }

    // 3. Segments (pre-filtered: skips all cosmetic grass lines!)
    for (size_t si : coll.segIndices) {
        const auto& q = segments[si];
        double H = 0.0, W = 0.0, T = 0.0;
        double gx = pos.x;
        double by = pos.y;

        if (q.isArc && std::isfinite(q.curveF)) {
            H = gx - q.center.x;
            W = by - q.center.y;
            const Vec2& Tn = q.v0Normal;
            const Vec2& n2 = q.v1Normal;
            if (((Tn.x * H + Tn.y * W > 0.0 && n2.x * H + n2.y * W > 0.0) == (q.curveF <= 0.0))) {
                continue;
            }
            double dist = std::sqrt(H * H + W * W);
            if (dist <= 1e-9) continue;
            T = dist - q.arcRadius;
            H /= dist;
            W /= dist;
        } else {
            if (q.v0 < 0 || q.v0 >= numVertices ||
                q.v1 < 0 || q.v1 >= numVertices) continue;
            const Vec2& v0 = vertices[q.v0].pos;
            const Vec2& v1 = vertices[q.v1].pos;
            W = v1.x - v0.x;
            H = v1.y - v0.y;
            T = gx - v1.x;
            double dy1 = by - v1.y;
            if ((gx - v0.x) * W + (by - v0.y) * H <= 0.0 || T * W + dy1 * H >= 0.0) {
                continue;
            }
            H = q.normal.x;
            W = q.normal.y;
            T = H * T + W * dy1;
        }

        double bias = q.bias;
        if (bias == 0.0) {
            if (T < 0.0) { T = -T; H = -H; W = -W; }
        } else {
            if (bias < 0.0) { bias = -bias; T = -T; H = -H; W = -W; }
            if (T < -bias) continue;
        }

        if (T < r) {
            double pen = r - T;
            pos.x += H * pen;
            pos.y += W * pen;
            double vn = H * vel.x + W * vel.y;
            if (vn < 0.0) {
                vn *= bCoef * q.bCoef + 1.0;
                vel.x -= H * vn;
                vel.y -= W * vn;
                bounceCount++;
            }
        }
    }

    // 4. Vertices (pre-filtered!)
    double radiusSq = r * r;
    for (size_t vi : coll.vertIndices) {
        const auto& q = vertices[vi];
        double s = pos.x - q.pos.x;
        double F = pos.y - q.pos.y;
        double distSq = s * s + F * F;
        if (distSq > 0.0 && distSq <= radiusSq) {
            double dist = std::sqrt(distSq);
            s /= dist;
            F /= dist;
            double overlap = r - dist;
            pos.x += s * overlap;
            pos.y += F * overlap;
            double velDot = s * vel.x + F * vel.y;
            if (velDot < 0.0) {
                velDot *= bCoef * q.bCoef + 1.0;
                vel.x -= s * velDot;
                vel.y -= F * velDot;
                bounceCount++;
            }
        }
    }
}

static std::string normalizeAsciiUpper(const std::string& text) {
    std::string out;
    size_t i = 0, n = text.size();
    while (i < n) {
        uint8_t b0 = static_cast<uint8_t>(text[i]);
        uint32_t cp = 0;
        size_t step = 1;
        if ((b0 & 0x80) == 0) { cp = b0; step = 1; }
        else if ((b0 & 0xE0) == 0xC0 && i + 1 < n) {
            cp = ((b0 & 0x1F) << 6) | (static_cast<uint8_t>(text[i + 1]) & 0x3F); step = 2;
        } else if ((b0 & 0xF0) == 0xE0 && i + 2 < n) {
            cp = ((b0 & 0x0F) << 12) | ((static_cast<uint8_t>(text[i + 1]) & 0x3F) << 6) | (static_cast<uint8_t>(text[i + 2]) & 0x3F); step = 3;
        } else if ((b0 & 0xF8) == 0xF0 && i + 3 < n) {
            cp = ((b0 & 0x07) << 18) | ((static_cast<uint8_t>(text[i + 1]) & 0x3F) << 12) | ((static_cast<uint8_t>(text[i + 2]) & 0x3F) << 6) | (static_cast<uint8_t>(text[i + 3]) & 0x3F); step = 4;
        }
        i += step;

        static const uint32_t mathAlphaStarts[] = {
            0x1D400, 0x1D434, 0x1D468, 0x1D49C, 0x1D4D0, 0x1D504,
            0x1D538, 0x1D56C, 0x1D5A0, 0x1D5D4, 0x1D608, 0x1D63C, 0x1D670
        };
        for (uint32_t start : mathAlphaStarts) {
            if (cp >= start && cp < start + 26) { cp = 'A' + (cp - start); break; }
            if (cp >= start + 26 && cp < start + 52) { cp = 'A' + (cp - (start + 26)); break; }
        }
        if (cp >= 'a' && cp <= 'z') cp -= 32;
        if (cp >= 32 && cp < 127) out.push_back(static_cast<char>(cp));
    }
    return out;
}

void TacticalAssistant::resetMatchPowerTracking(const std::string& roomName) {
    std::lock_guard<std::mutex> lock(powerMutex);
    autoGoalHoldTicks = 0;
    std::string norm = normalizeAsciiUpper(roomName);
    isLdcCustomRoom = (norm.find("LDC") != std::string::npos || norm.find("REAL SOCCER") != std::string::npos);
    ldcBoostObserved = false;
    useMultiplicativeBoost = true;
    modelVoteMult = 0;
    modelVoteImp = 0;
    passChainTeam = 0;
    passChainCount = 0;
    lastKickerId = 0;
    lastKickerTeam = 0;
    lastKickTick = 0;
    lastTrackedWorldTick = 0;
    hasPendingKickCalib = false;
    cachedRollValid = false;
    cachedAimValid = false;
    for (int i = 0; i < kMaxPassChainBins; ++i) {
        chainMult[i] = 1.0;
        chainImpMult[i] = 1.0;
        chainCalibrated[i] = false;
    }
}

void TacticalAssistant::onMatchReset() {
    std::lock_guard<std::mutex> lock(powerMutex);
    autoGoalHoldTicks = 0;
    autoSaveHoldTicks = 0;
    fakeShotHoldRemainingTicks = 0;
    passChainTeam = 0;
    passChainCount = 0;
    lastKickerId = 0;
    lastKickerTeam = 0;
    hasPendingKickCalib = false;
    wasMatchPaused = false;
    pendingAutoExcludeRefresh = true;
    lastPlayerDiscIndex = -1;
    cachedRollValid = false;
    cachedAimValid = false;
}

void TacticalAssistant::onAuthoritativePlayerKick(const BallKickEvent& ev) {
    std::lock_guard<std::mutex> lock(powerMutex);
    if (ev.team != 1 && ev.team != 2) return;

    int newChain = 0;
    if (lastKickerTeam == ev.team && lastKickerId != 0 && lastKickerId != ev.playerId &&
        ev.tick >= lastKickTick && (ev.tick - lastKickTick) <= 450) {
        newChain = std::min(passChainCount + 1, kMaxPassChainBins - 1);
    } else {
        newChain = 0;
    }

    passChainTeam = ev.team;
    passChainCount = newChain;
    lastKickerId = ev.playerId;
    lastKickerTeam = ev.team;
    lastKickTick = ev.tick;

    hasPendingKickCalib = true;
    pendingKickEv = ev;
    pendingKickChain = newChain;
}

void TacticalAssistant::onAuthoritativeBallSpeedSet(uint32_t tick, const Vec2& newBallVel) {
    std::lock_guard<std::mutex> lock(powerMutex);
    if (!hasPendingKickCalib) return;
    if (tick < pendingKickEv.tick || (tick - pendingKickEv.tick) > 3) return;

    uint32_t dt = tick - pendingKickEv.tick;
    double decay = std::pow(pendingKickEv.ballDamping, static_cast<double>(dt));
    Vec2 expectedVanilla(pendingKickEv.postBallVel.x * decay, pendingKickEv.postBallVel.y * decay);
    Vec2 expectedPre(pendingKickEv.preBallVel.x * decay, pendingKickEv.preBallVel.y * decay);
    double expectedDeltaV = pendingKickEv.baseDeltaV * decay;

    double vanMag = std::hypot(expectedVanilla.x, expectedVanilla.y);
    double actMag = std::hypot(newBallVel.x, newBallVel.y);
    if (vanMag < 0.5 || actMag < 0.5 || expectedDeltaV < 0.2) {
        // Ignore ball stop/teleport resets (e.g. out-of-bounds or goal)
        return;
    }

    double dirCos = (newBallVel.x * expectedVanilla.x + newBallVel.y * expectedVanilla.y) / (actMag * vanMag);
    if (dirCos < 0.65) {
        // Server redirected ball abruptly (not a kick power boost)
        return;
    }

    double obsMult = std::clamp(actMag / vanMag, 0.6, 2.5);
    Vec2 vPredMult(expectedVanilla.x * obsMult, expectedVanilla.y * obsMult);
    double errMult = std::hypot(newBallVel.x - vPredMult.x, newBallVel.y - vPredMult.y);

    Vec2 deltaFromPre(newBallVel.x - expectedPre.x, newBallVel.y - expectedPre.y);
    double projN = deltaFromPre.x * pendingKickEv.kickNormal.x + deltaFromPre.y * pendingKickEv.kickNormal.y;
    double obsImpMult = std::clamp(projN / expectedDeltaV, 0.6, 2.5);
    Vec2 vPredImp(expectedPre.x + pendingKickEv.kickNormal.x * (obsImpMult * expectedDeltaV),
                  expectedPre.y + pendingKickEv.kickNormal.y * (obsImpMult * expectedDeltaV));
    double errImp = std::hypot(newBallVel.x - vPredImp.x, newBallVel.y - vPredImp.y);

    if (std::abs(errMult - errImp) > 0.12) {
        if (errMult < errImp) modelVoteMult++;
        else modelVoteImp++;
        useMultiplicativeBoost = (modelVoteMult >= modelVoteImp);
    }

    int b = std::clamp(pendingKickChain, 0, kMaxPassChainBins - 1);
    if (!chainCalibrated[b]) {
        chainMult[b] = obsMult;
        chainImpMult[b] = obsImpMult;
        chainCalibrated[b] = true;
    } else {
        chainMult[b] = chainMult[b] * 0.55 + obsMult * 0.45;
        chainImpMult[b] = chainImpMult[b] * 0.55 + obsImpMult * 0.45;
    }

    if (obsMult > 1.03 || obsImpMult > 1.03) {
        ldcBoostObserved = true;
    }
    hasPendingKickCalib = false;
}

Vec2 TacticalAssistant::predictPostKickBallVelocity(const World& authW, const Disc& ball, const Vec2& ballVel,
                                                    const Vec2& kickNormal, int myTeam, uint32_t myPlayerId,
                                                    bool* outCalibrated, int* outNextChain) const {
    const auto& pp = authW.stadium ? authW.stadium->playerPhysics : PlayerPhysics{};
    double baseKick = (pp.kickStrength > 0.05) ? pp.kickStrength : 5.0;
    double ballInvMass = (ball.invMass > 0.01) ? ball.invMass : 1.0;
    double baseDeltaV = baseKick * ballInvMass;

    int nextChain = 0;
    double mult = 1.0;
    double impMult = 1.0;
    bool useMult = true;
    bool calibrated = true;

    {
        std::lock_guard<std::mutex> lock(powerMutex);
        if (lastKickerTeam == myTeam && lastKickerId != 0 && lastKickerId != myPlayerId &&
            authW.currentTick >= lastKickTick && (authW.currentTick - lastKickTick) <= 450) {
            nextChain = std::min(passChainCount + 1, kMaxPassChainBins - 1);
        } else {
            nextChain = 0;
        }
        useMult = useMultiplicativeBoost;

        if (chainCalibrated[nextChain]) {
            mult = chainMult[nextChain];
            impMult = chainImpMult[nextChain];
            calibrated = true;
        } else if (ldcBoostObserved) {
            // Extrapolate smoothly from calibrated bins on this live server
            double baseM = chainCalibrated[0] ? chainMult[0] : 1.0;
            double baseI = chainCalibrated[0] ? chainImpMult[0] : 1.0;
            double stepM = 0.0, stepI = 0.0;
            int stepSamples = 0;
            for (int c = 1; c < kMaxPassChainBins; ++c) {
                if (chainCalibrated[c]) {
                    stepM += (chainMult[c] - baseM) / static_cast<double>(c);
                    stepI += (chainImpMult[c] - baseI) / static_cast<double>(c);
                    stepSamples++;
                }
            }
            if (stepSamples > 0) {
                stepM = std::clamp(stepM / stepSamples, 0.0, 0.25);
                stepI = std::clamp(stepI / stepSamples, 0.0, 0.25);
            } else {
                stepM = 0.08;
                stepI = 0.08;
            }
            mult = std::clamp(baseM + nextChain * stepM, 0.85, 2.20);
            impMult = std::clamp(baseI + nextChain * stepI, 0.85, 2.20);
            calibrated = (stepSamples >= 2);
        } else {
            mult = 1.0;
            impMult = 1.0;
            calibrated = true;
        }
    }

    if (outCalibrated) *outCalibrated = calibrated;
    if (outNextChain) *outNextChain = nextChain;

    if (useMult) {
        Vec2 vVanilla(ballVel.x + baseDeltaV * kickNormal.x, ballVel.y + baseDeltaV * kickNormal.y);
        return Vec2(vVanilla.x * mult, vVanilla.y * mult);
    } else {
        double effDelta = baseDeltaV * impMult;
        return Vec2(ballVel.x + effDelta * kickNormal.x, ballVel.y + effDelta * kickNormal.y);
    }
}

static uint32_t computeGoalColorUncached(const Stadium& stadium, const Goal& g) {
    auto isChromatic = [](uint32_t c) -> bool {
        uint32_t rgb = c & 0xFFFFFFu;
        if (rgb == 0xC7E6BDu) return false; // Standard HaxBall grass line color
        int r = static_cast<int>((rgb >> 16) & 0xFF);
        int gr = static_cast<int>((rgb >> 8) & 0xFF);
        int b = static_cast<int>(rgb & 0xFF);
        int maxC = std::max({r, gr, b});
        int minC = std::min({r, gr, b});
        return (maxC - minC) >= 35;
    };

    auto distPointToSeg = [](const Vec2& p, const Vec2& a, const Vec2& b) -> double {
        double abx = b.x - a.x, aby = b.y - a.y;
        double lenSq = abx * abx + aby * aby;
        if (lenSq < 1e-9) return fastHypot(p.x - a.x, p.y - a.y);
        double t = std::clamp(((p.x - a.x) * abx + (p.y - a.y) * aby) / lenSq, 0.0, 1.0);
        return fastHypot(p.x - (a.x + t * abx), p.y - (a.y + t * aby));
    };

    Vec2 mid((g.p0.x + g.p1.x) * 0.5, (g.p0.y + g.p1.y) * 0.5);

    double bestChromDiscDist = 40.0;
    int32_t bestChromDiscCol = -1;
    double bestAnyDiscDist = 40.0;
    int32_t bestAnyDiscCol = -1;

    for (size_t i = 1; i < stadium.discs.size(); ++i) {
        const auto& d = stadium.discs[i];
        if (!d.isImmovable() || d.color > 0xFFFFFFu) continue;
        double dm = std::min({
            fastHypot(d.pos.x - g.p0.x, d.pos.y - g.p0.y),
            fastHypot(d.pos.x - g.p1.x, d.pos.y - g.p1.y),
            distPointToSeg(d.pos, g.p0, g.p1)
        });
        uint32_t rgb = d.color & 0xFFFFFFu;
        if (dm < bestAnyDiscDist) {
            bestAnyDiscDist = dm;
            bestAnyDiscCol = static_cast<int32_t>(rgb);
        }
        if (isChromatic(rgb) && dm < bestChromDiscDist) {
            bestChromDiscDist = dm;
            bestChromDiscCol = static_cast<int32_t>(rgb);
        }
    }

    double bestChromSegDist = 65.0;
    int32_t bestChromSegCol = -1;
    double bestAnySegDist = 50.0;
    int32_t bestAnySegCol = -1;

    for (const auto& seg : stadium.segments) {
        if (!seg.visible || seg.color < 0) continue;
        if (seg.v0 < 0 || seg.v0 >= (int)stadium.vertices.size() ||
            seg.v1 < 0 || seg.v1 >= (int)stadium.vertices.size()) continue;
        uint32_t rgb = static_cast<uint32_t>(seg.color) & 0xFFFFFFu;
        if (rgb == 0xC7E6BDu) continue; // Ignore standard pitch lines

        const Vec2& v0 = stadium.vertices[seg.v0].pos;
        const Vec2& v1 = stadium.vertices[seg.v1].pos;
        double dm = std::min({
            distPointToSeg(g.p0, v0, v1),
            distPointToSeg(g.p1, v0, v1),
            distPointToSeg(mid, v0, v1),
            distPointToSeg(v0, g.p0, g.p1),
            distPointToSeg(v1, g.p0, g.p1)
        });
        if (dm < bestAnySegDist) {
            bestAnySegDist = dm;
            bestAnySegCol = static_cast<int32_t>(rgb);
        }
        if (isChromatic(rgb) && dm < bestChromSegDist) {
            bestChromSegDist = dm;
            bestChromSegCol = static_cast<int32_t>(rgb);
        }
    }

    // Priority: chromatic post disc -> chromatic goal/net segment -> any post disc -> any segment -> team fallback
    if (bestChromDiscCol >= 0) return static_cast<uint32_t>(bestChromDiscCol);
    if (bestChromSegCol >= 0) return static_cast<uint32_t>(bestChromSegCol);
    if (bestAnyDiscCol >= 0) return static_cast<uint32_t>(bestAnyDiscCol);
    if (bestAnySegCol >= 0) return static_cast<uint32_t>(bestAnySegCol);

    if (g.team == 1) return 0xE56E56u;
    if (g.team == 2) return 0x5689E5u;
    return 0x94A3B8u;
}

struct StadiumGoalColorCache {
    const Stadium* stadiumPtr = nullptr;
    size_t nGoals = 0;
    size_t nDiscs = 0;
    size_t nSegs = 0;
    size_t nVerts = 0;
    std::string name;
    Vec2 firstGoalP0{0.0, 0.0};
    std::vector<uint32_t> perGoalColor;
    std::vector<uint32_t> uniqueColors;

    void ensureBuilt(const Stadium& st) {
        Vec2 p0 = st.goals.empty() ? Vec2{0.0, 0.0} : st.goals[0].p0;
        if (stadiumPtr == &st &&
            nGoals == st.goals.size() &&
            nDiscs == st.discs.size() &&
            nSegs == st.segments.size() &&
            nVerts == st.vertices.size() &&
            firstGoalP0.x == p0.x && firstGoalP0.y == p0.y &&
            name == st.name) {
            return;
        }
        stadiumPtr = &st;
        nGoals = st.goals.size();
        nDiscs = st.discs.size();
        nSegs = st.segments.size();
        nVerts = st.vertices.size();
        firstGoalP0 = p0;
        name = st.name;

        perGoalColor.clear();
        uniqueColors.clear();
        perGoalColor.reserve(nGoals);
        for (const auto& g : st.goals) {
            uint32_t col = computeGoalColorUncached(st, g);
            perGoalColor.push_back(col);
            if (std::find(uniqueColors.begin(), uniqueColors.end(), col) == uniqueColors.end()) {
                uniqueColors.push_back(col);
            }
        }
    }
};

static StadiumGoalColorCache& getStadiumGoalColorCache(const Stadium& st) {
    thread_local StadiumGoalColorCache cache;
    cache.ensureBuilt(st);
    return cache;
}

uint32_t TacticalAssistant::getGoalColor(const Stadium& stadium, const Goal& g) {
    const auto& cache = getStadiumGoalColorCache(stadium);
    if (!stadium.goals.empty()) {
        const Goal* base = stadium.goals.data();
        if (&g >= base && &g < base + stadium.goals.size()) {
            return cache.perGoalColor[static_cast<size_t>(&g - base)];
        }
        for (size_t i = 0; i < stadium.goals.size(); ++i) {
            if (stadium.goals[i].p0.x == g.p0.x && stadium.goals[i].p0.y == g.p0.y &&
                stadium.goals[i].p1.x == g.p1.x && stadium.goals[i].p1.y == g.p1.y) {
                return cache.perGoalColor[i];
            }
        }
    }
    return computeGoalColorUncached(stadium, g);
}

std::vector<uint32_t> TacticalAssistant::getAvailableGoalColors(const Stadium& stadium) {
    return getStadiumGoalColorCache(stadium).uniqueColors;
}

double TacticalAssistant::evaluateAutoGoalAccuracy(const World& authW, uint32_t myPlayerId, int myTeam,
                                                   const Vec2& pPos, const Vec2& bPos, const Vec2& bVel,
                                                   int timeShiftTicks, double speedScale) const {
    if (!authW.hasMatch || !authW.stadium || authW.discs.empty() || authW.stadium->goals.empty()) return 0.0;
    if (myTeam != 1 && myTeam != 2) return 0.0;

    // Identify opponent's goal (targetGoal) and our own goal (ownGoal)
    const Goal* targetGoal = nullptr;
    const Goal* ownGoal = nullptr;
    if (!autoGoalAnyGoal) {
        for (const auto& g : authW.stadium->goals) {
            if (g.team == myTeam) ownGoal = &g;
            else if (g.team != 0) targetGoal = &g;
        }
        if (!targetGoal) {
            for (const auto& g : authW.stadium->goals) {
                double gx = (g.p0.x + g.p1.x) * 0.5;
                if ((myTeam == 1 && gx > 0.0) || (myTeam == 2 && gx < 0.0)) targetGoal = &g;
                else ownGoal = &g;
            }
        }
        if (!targetGoal) return 0.0;
    }

    const Player* me = authW.getPlayer(myPlayerId);
    if (!me || me->discIndex < 0 || me->discIndex >= (int)authW.discs.size()) return 0.0;

    const Disc& ball = authW.discs[0];
    const Disc& myDisc = authW.discs[me->discIndex];
    double sumR = ball.radius + myDisc.radius;
    double dx = bPos.x - pPos.x;
    double dy = bPos.y - pPos.y;
    double dist = std::hypot(dx, dy);
    if (dist < 1e-6 || (dist - sumR) >= 3.98) return 0.0;

    Vec2 kickNormal(dx / dist, dy / dist);
    bool chainCalib = true;
    int nextChain = 0;
    Vec2 vel = predictPostKickBallVelocity(authW, ball, bVel, kickNormal, myTeam, myPlayerId, &chainCalib, &nextChain);
    vel.x *= speedScale;
    vel.y *= speedScale;

    double launchSpeed = std::hypot(vel.x, vel.y);
    if (launchSpeed < 2.0) return 0.0;

    double damp = (ball.damping > 0.5 && ball.damping < 1.0) ? ball.damping : 0.99;
    double oneMinusBD = std::max(1e-4, 1.0 - damp);

    const auto& pp = authW.stadium->playerPhysics;
    double pAccel = (pp.acceleration > 0.01) ? pp.acceleration : 0.1;
    double pDamp  = (pp.damping > 0.5 && pp.damping < 1.0) ? pp.damping : 0.96;
    double oneMinusD = std::max(1e-4, 1.0 - pDamp);
    double maxSpeed = pAccel / oneMinusD;

    constexpr int kMaxSimTicks = 95; // ~1.58s max flight horizon

    // Fast physical power & distance pre-filter (zero-cost rejection when ball lacks power/speed for the distance!)
    {
        double maxTravel = launchSpeed * (1.0 - std::pow(damp, kMaxSimTicks)) / oneMinusBD;
        double minDistSqToGoal = 1e18;
        auto checkGoalDist = [&](const Goal& g) {
            double gx = (g.p0.x + g.p1.x) * 0.5;
            double gy = (g.p0.y + g.p1.y) * 0.5;
            double halfLen = 0.5 * std::hypot(g.p1.x - g.p0.x, g.p1.y - g.p0.y);
            double d = std::max(0.0, std::hypot(gx - bPos.x, gy - bPos.y) - halfLen);
            if (d * d < minDistSqToGoal) minDistSqToGoal = d * d;
        };
        if (!autoGoalAnyGoal) {
            checkGoalDist(*targetGoal);
        } else {
            for (const auto& g : authW.stadium->goals) {
                if (autoGoalExcludeColor >= 0 &&
                    getGoalColor(*authW.stadium, g) == static_cast<uint32_t>(autoGoalExcludeColor)) continue;
                checkGoalDist(g);
            }
        }
        double minDist = std::sqrt(minDistSqToGoal);
        // Require enough power to pass cleanly through the goal line (not crawling to a stop)
        if (maxTravel < minDist + 40.0) {
            return 0.0;
        }
        // Analytical arrival-speed pre-filter for medium/long shots: v(s) ≈ launchSpeed - (1 - damp) * s
        if (minDist > 220.0) {
            double estArrivalSpd = launchSpeed - oneMinusBD * minDist;
            if (estArrivalSpd < std::max(1.6, maxSpeed * 0.72)) {
                return 0.0;
            }
        }
    }

    Vec2 pathPos[kMaxSimTicks + 1];
    Vec2 pos = bPos;
    pathPos[0] = pos;

    bool scored = false;
    const Goal* scoredGoal = nullptr;
    int arrivalTick = 0;
    double exactArrivalT = 0.0;
    double arrivalSpeed = 0.0;
    double hitFrac = 0.5;
    Vec2 hitPoint{0.0, 0.0};
    int bounceCount = 0;
    double minPostClearance = 1e9;

    for (int t = 1; t <= kMaxSimTicks; ++t) {
        Vec2 prev = pos;
        pos.x += vel.x;
        pos.y += vel.y;
        vel.x = damp * (vel.x + ball.gravity.x);
        vel.y = damp * (vel.y + ball.gravity.y);

        resolveBallStaticCollisions(authW, ball, pos, vel, bounceCount, minPostClearance);
        pathPos[t] = pos;

        if (!autoGoalAnyGoal) {
            if (ownGoal && ownGoal->check(pos, prev)) {
                return 0.0; // Never own-goal!
            }

            if (targetGoal->check(pos, prev)) {
                Vec2 goalCenter((targetGoal->p0.x + targetGoal->p1.x) * 0.5, (targetGoal->p0.y + targetGoal->p1.y) * 0.5);
                Vec2 inwardDir = safeNormalize(goalCenter);
                Vec2 segStep(pos.x - prev.x, pos.y - prev.y);
                if (segStep.x * inwardDir.x + segStep.y * inwardDir.y <= 0.0) {
                    return 0.0; // Crossed goal line from behind
                }
                scoredGoal = targetGoal;
            }
        } else {
            for (const auto& g : authW.stadium->goals) {
                if (g.check(pos, prev)) {
                    if (autoGoalExcludeColor >= 0 &&
                        getGoalColor(*authW.stadium, g) == static_cast<uint32_t>(autoGoalExcludeColor)) {
                        return 0.0; // Never score into the excluded goal color
                    }
                    Vec2 goalCenter((g.p0.x + g.p1.x) * 0.5, (g.p0.y + g.p1.y) * 0.5);
                    Vec2 inwardDir = safeNormalize(goalCenter);
                    Vec2 segStep(pos.x - prev.x, pos.y - prev.y);
                    if ((inwardDir.x != 0.0 || inwardDir.y != 0.0) &&
                        (segStep.x * inwardDir.x + segStep.y * inwardDir.y <= 0.0)) {
                        return 0.0; // Crossed goal line from behind
                    }
                    scoredGoal = &g;
                    break;
                }
            }
        }

        if (scoredGoal) {
            double rX = pos.x - prev.x, rY = pos.y - prev.y;
            double sX = scoredGoal->p1.x - scoredGoal->p0.x;
            double sY = scoredGoal->p1.y - scoredGoal->p0.y;
            double denom = rX * sY - rY * sX;
            double sFrac = 1.0;
            if (std::abs(denom) > 1e-9) {
                double u = ((scoredGoal->p0.x - prev.x) * rY - (scoredGoal->p0.y - prev.y) * rX) / denom;
                double s = ((scoredGoal->p0.x - prev.x) * sY - (scoredGoal->p0.y - prev.y) * sX) / denom;
                hitFrac = std::clamp(u, 0.0, 1.0);
                sFrac = std::clamp(s, 0.0, 1.0);
            }
            hitPoint = Vec2(scoredGoal->p0.x + sX * hitFrac, scoredGoal->p0.y + sY * hitFrac);
            pathPos[t] = hitPoint; // Exact crossing point on the goal line (not deep inside the net)
            scored = true;
            arrivalTick = t;
            exactArrivalT = static_cast<double>(t - 1) + sFrac;
            arrivalSpeed = std::hypot(vel.x, vel.y);
            break;
        }

        if (std::hypot(vel.x, vel.y) < 0.08) {
            break;
        }
    }

    if (!scored || !scoredGoal || arrivalTick <= 0) return 0.0;

    // 1. Distance, Ball Power & Arrival Speed Gate (scaled against normal player movement speed)
    double goalLen = std::hypot(scoredGoal->p1.x - scoredGoal->p0.x, scoredGoal->p1.y - scoredGoal->p0.y);
    double postMargin = std::min(hitFrac, 1.0 - hitFrac) * goalLen;
    double shotDist = std::hypot(hitPoint.x - bPos.x, hitPoint.y - bPos.y);
    double avgSpeed = shotDist / std::max(1.0, exactArrivalT);

    double distFactor = std::clamp((shotDist - 140.0) / 360.0, 0.0, 1.0);
    double minReqArrivalSpeed = 1.15 + distFactor * std::max(0.85, maxSpeed * 0.55);
    if (arrivalSpeed < minReqArrivalSpeed) return 0.0; // Too weak for this distance
    if (shotDist > 260.0 && arrivalSpeed < launchSpeed * 0.30) return 0.0; // Lost >70% of kick energy
    if (shotDist > 300.0 && avgSpeed < maxSpeed * 1.15) return 0.0; // Barely faster than a running player

    // Geometric Post Margin & Distance Angular Robustness
    double effectiveMargin = postMargin - shotDist * 0.015; // ~0.86 deg real-server jitter budget
    if (effectiveMargin <= 0.0) return 0.0;

    double rB = ball.radius > 1.0 ? ball.radius : 10.0;
    double postScore = (effectiveMargin >= rB * 1.6)
        ? 1.0
        : (0.80 + 0.20 * (effectiveMargin / (rB * 1.6)));
    if (minPostClearance < 1.5) {
        postScore *= (0.88 + 0.08 * std::max(0.0, minPostClearance));
    }

    // 2. Defenders Unsaveability (normal movement speed + kick-save reach) + Passive Player Obstruction Check
    double minOppMargin = 1e9;
    double teammateScore = 1.0;

    // Precompute pDamp^k lookup table once (replaces thousands of expensive std::pow calls!)
    int maxLut = std::min(kMaxSimTicks + std::max(0, timeShiftTicks) + 2, 180);
    double powDampLut[182];
    powDampLut[0] = 1.0;
    for (int k = 1; k <= maxLut; ++k) {
        powDampLut[k] = powDampLut[k - 1] * pDamp;
    }
    auto fastPowDamp = [&](double x) -> double {
        if (x <= 0.0) return 1.0;
        int idx = static_cast<int>(x);
        if (idx >= maxLut) return powDampLut[maxLut];
        double frac = x - static_cast<double>(idx);
        return powDampLut[idx] + frac * (powDampLut[idx + 1] - powDampLut[idx]);
    };

    for (const auto& p : authW.players) {
        if (p.id == myPlayerId || p.team == 0 || p.discIndex < 0 || p.discIndex >= (int)authW.discs.size()) continue;
        const Disc& oDisc = authW.discs[p.discIndex];

        bool isDefender = autoGoalAnyGoal
            ? (scoredGoal->team != 0 ? (p.team == scoredGoal->team) : (p.team != myTeam))
            : (p.team != myTeam);

        if (!isDefender) {
            double tmSumR = rB + oDisc.radius;
            double hitR = tmSumR + 0.5;
            double nearR = tmSumR + 5.0;
            double nearRSq = nearR * nearR;
            for (int t = 1; t <= arrivalTick; ++t) {
                double tSample = (t == arrivalTick) ? exactArrivalT : static_cast<double>(t);
                double effT = tSample + static_cast<double>(timeShiftTicks);
                double coastFactor = (1.0 - fastPowDamp(effT)) / oneMinusD;
                double qx = oDisc.pos.x + oDisc.speed.x * coastFactor;
                double qy = oDisc.pos.y + oDisc.speed.y * coastFactor;
                double ddx = pathPos[t].x - qx, ddy = pathPos[t].y - qy;
                double dSq = ddx * ddx + ddy * ddy;
                if (dSq < nearRSq) {
                    double d = std::sqrt(dSq);
                    if (d < hitR) return 0.0; // Direct hit on teammate
                    teammateScore = std::min(teammateScore, 0.82 + 0.18 * ((d - hitR) / 4.5));
                }
            }
        } else {
            bool isSprinting = (p.headlessAvatar.has_value() && (*p.headlessAvatar == "⚡" || *p.headlessAvatar == "💨"));
            double sprintMult = isSprinting ? 1.25 : 1.0;
            double blockRadius = rB + oDisc.radius + 4.0; // Includes enemy kick-save reach
            double blockRadSq = blockRadius * blockRadius;
            double oppSpd = std::hypot(oDisc.speed.x, oDisc.speed.y);

            auto evalOppAt = [&](const Vec2& pt, double tSample) -> bool {
                double effT = tSample + static_cast<double>(timeShiftTicks);
                double coastFactor = (1.0 - fastPowDamp(effT)) / oneMinusD;
                double qx = oDisc.pos.x + oDisc.speed.x * coastFactor;
                double qy = oDisc.pos.y + oDisc.speed.y * coastFactor;
                double ddx = pt.x - qx, ddy = pt.y - qy;
                double dSq = ddx * ddx + ddy * ddy;
                if (dSq <= blockRadSq) return false; // Opponent directly in ball path!
                double d = std::sqrt(dSq);

                // Realistic human reaction delay: shorter on long-flight shots where defenders read the windup
                double reactTicks = std::clamp(5.5 - 0.07 * effT, 2.0, 5.5);
                if (oppSpd > 0.25) {
                    double bx = pt.x - oDisc.pos.x, by = pt.y - oDisc.pos.y;
                    double bLen = std::hypot(bx, by);
                    if (bLen > 1e-6) {
                        double align = (oDisc.speed.x * bx + oDisc.speed.y * by) / (oppSpd * bLen);
                        if (align > 0.45) reactTicks = std::min(reactTicks, 1.5);       // Already moving into shot lane
                        else if (align < -0.35) reactTicks = std::min(7.5, reactTicks + 2.5); // Wrong-footed, must reverse
                    }
                }

                double moveT = std::max(0.0, effT - reactTicks);
                double powD = fastPowDamp(moveT);
                double oppReach = sprintMult * maxSpeed * (moveT - pDamp * (1.0 - powD) / oneMinusD);
                double margin = d - (blockRadius + oppReach);
                if (margin < minOppMargin) minOppMargin = margin;
                return true;
            };

            for (int t = 1; t <= arrivalTick; ++t) {
                double tSample = (t == arrivalTick) ? exactArrivalT : static_cast<double>(t);
                // Check midpoint on fast ball steps so shots cannot tunnel past a defender
                double stepSq = (pathPos[t].x - pathPos[t - 1].x) * (pathPos[t].x - pathPos[t - 1].x) +
                                (pathPos[t].y - pathPos[t - 1].y) * (pathPos[t].y - pathPos[t - 1].y);
                if (stepSq > rB * rB) {
                    Vec2 mid((pathPos[t - 1].x + pathPos[t].x) * 0.5, (pathPos[t - 1].y + pathPos[t].y) * 0.5);
                    double midT = (t == arrivalTick) ? (0.5 * (static_cast<double>(t - 1) + exactArrivalT))
                                                     : (static_cast<double>(t) - 0.5);
                    if (!evalOppAt(mid, midT)) return 0.0;
                }
                if (!evalOppAt(pathPos[t], tSample)) return 0.0;
            }
        }
    }

    // Strict defense score: if any opponent moving at normal speed can reach the path/goal-line, reject!
    double defenseScore = 1.0;
    if (minOppMargin >= 18.0) {
        defenseScore = 1.0;
    } else if (minOppMargin > 0.0) {
        defenseScore = 0.78 + 0.22 * (minOppMargin / 18.0);
    } else {
        return 0.0; // Saveable / interceptable at normal movement speed
    }

    // 3. Arrival Speed Score (relative to normal player movement speed)
    double speedScore = 1.0;
    if (shotDist > 140.0) {
        double relArrival = arrivalSpeed / std::max(1.0, maxSpeed);
        if (relArrival >= 1.35) {
            speedScore = 1.0;
        } else {
            speedScore = std::clamp(0.70 + 0.30 * ((relArrival - 0.65) / 0.70), 0.50, 1.0);
        }
    }

    // 4. Bounce & Flight-Time Distance Score
    double flightScore = 1.0;
    if (bounceCount == 1) flightScore *= 0.96;
    else if (bounceCount >= 2) flightScore *= 0.86;
    if (exactArrivalT > 38.0) {
        double overTicks = exactArrivalT - 38.0;
        double timePenaltyRate = (arrivalSpeed >= maxSpeed * 1.8) ? 0.0020 : 0.0045;
        flightScore *= std::max(0.55, 1.0 - overTicks * timePenaltyRate);
    }

    double acc = 100.0 * postScore * defenseScore * teammateScore * speedScore * flightScore;

    // 5. Uncalibrated LDC Pass-Chain Safety Check: verify shot holds if actual boost is slightly lower
    if (speedScale == 1.0 && nextChain > 0 && !chainCalib && acc >= 80.0) {
        double accLow = evaluateAutoGoalAccuracy(authW, myPlayerId, myTeam, pPos, bPos, bVel, timeShiftTicks, 0.92);
        if (accLow <= 0.0) {
            acc *= 0.85;
        } else {
            acc = std::min(acc, 0.5 * acc + 0.5 * accLow);
        }
    }

    return std::clamp(acc, 0.0, 100.0);
}

void TacticalAssistant::simulateBallTrajectory(const World& world, Vec2 pos, Vec2 vel, int maxTicks, std::vector<Vec2>& outPoints) const {
    outPoints.clear();
    if (!world.stadium || world.discs.empty()) return;

    const Disc& ball = world.discs[0];
    double damp = (ball.damping > 0.5 && ball.damping < 1.0) ? ball.damping : 0.99;

    outPoints.reserve(maxTicks / 2 + 2);
    outPoints.push_back(pos);

    int bounceCount = 0;
    double minPostClearance = 1e9;
    int ticks = std::clamp(maxTicks, 10, 200);
    for (int t = 1; t <= ticks; ++t) {
        pos.x += vel.x;
        pos.y += vel.y;
        vel.x = damp * (vel.x + ball.gravity.x);
        vel.y = damp * (vel.y + ball.gravity.y);

        resolveBallStaticCollisions(world, ball, pos, vel, bounceCount, minPostClearance);

        if ((t % 2 == 0) || t == ticks) {
            outPoints.push_back(pos);
        }
    }
}

void TacticalAssistant::triggerSlideMacro() {
    if (!rsHelperEnabled || !rsOneTouchSlideEnabled) return;
    rsMacroSprintTriggered = false;
    rsMacroSlideTriggered = true;
    rsMacroElapsedTicks = 0;
    rsDoubleSlideStage = 0;
    rsDoubleSlideGapTicks = 0;
    rsSlideChainRemaining = 0;
}

int TacticalAssistant::triggerDoubleSlideMacro(int extraSlides, bool sprintToSlide) {
    if (!rsHelperEnabled) return 0;
    rsMacroSprintTriggered = false;
    rsMacroSlideTriggered = false; // Armed in Stage 1; activates when approaching ball!
    extraSlides = std::max(1, extraSlides);
    rsComboSprintToSlide = sprintToSlide;
    rsComboSprintShotDone = false;
    rsMacroElapsedTicks = 0;
    rsDoubleSlideStage = 1; // Stage 1: Armed, waiting for optimal approach to ball
    rsDoubleSlideGapTicks = 0;
    rsDoubleSlideArmTicks = 0;
    rsDoubleSlideTouchedBall = false;
    rsDoubleSlidePostTouchTicks = 0;
    rsSlideChainRemaining = extraSlides;
    return 1 + rsSlideChainRemaining;
}

void TacticalAssistant::triggerSprintMacro() {
    if (!rsHelperEnabled || !rsOneTouchSprintEnabled) return;
    rsMacroSlideTriggered = false;
    rsMacroSprintTriggered = true;
    rsMacroElapsedTicks = 0;
    rsDoubleSlideStage = 0;
    rsDoubleSlideGapTicks = 0;
    rsSlideChainRemaining = 0;
}

TacticalAssistant::SetPieceType TacticalAssistant::detectSetPieceType(const World& authW, int myTeam) {
    if (!authW.hasMatch || authW.discs.empty()) return SetPieceType::FreeKick;
    const Vec2& b = authW.discs[0].pos;
    double bgW = (authW.stadium && authW.stadium->bgWidth > 100.0) ? authW.stadium->bgWidth : 1150.0;
    double bgH = (authW.stadium && authW.stadium->bgHeight > 100.0) ? authW.stadium->bgHeight : 600.0;

    if (std::abs(b.x) >= bgW - 35.0 && std::abs(b.y) >= bgH - 45.0) {
        return SetPieceType::Corner;
    }
    bool onOwnHalf = (myTeam == 1 && b.x < 0.0) || (myTeam == 2 && b.x > 0.0);
    if (onOwnHalf && std::abs(b.x) >= bgW - 115.0 && std::abs(b.x) <= bgW - 25.0 && std::abs(b.y) <= 170.0) {
        return SetPieceType::GoalKick;
    }
    if (std::abs(b.y) >= bgH - 12.0 && std::abs(b.x) < bgW - 35.0) {
        return SetPieceType::ThrowIn;
    }
    return SetPieceType::FreeKick;
}

const char* TacticalAssistant::getSetPieceLabel(SetPieceType t) {
    switch (t) {
        case SetPieceType::Corner:   return "Corner";
        case SetPieceType::GoalKick: return "Goal Kick";
        case SetPieceType::ThrowIn:  return "Throw-In";
        default:                     return "Free Kick";
    }
}

std::vector<TacticalAssistant::SetPieceTarget> TacticalAssistant::getRankedSetPieceTeammates(
    const World& authW, uint32_t myPlayerId, int myTeam, SetPieceType type) {
    std::vector<SetPieceTarget> list;
    if (!authW.hasMatch || authW.discs.empty() || (myTeam != 1 && myTeam != 2)) return list;
    const Vec2& bPos = authW.discs[0].pos;

    double attackDirX = (myTeam == 1) ? 1.0 : -1.0;
    double bgW = (authW.stadium && authW.stadium->bgWidth > 100.0) ? authW.stadium->bgWidth : 1150.0;
    double oppGoalX = attackDirX * bgW;
    double oppGoalY = 0.0;
    if (authW.stadium && !authW.stadium->goals.empty()) {
        for (const auto& g : authW.stadium->goals) {
            if (g.team != 0 && g.team != myTeam) {
                oppGoalX = (g.p0.x + g.p1.x) * 0.5;
                oppGoalY = (g.p0.y + g.p1.y) * 0.5;
                break;
            }
        }
    }

    for (const auto& tm : authW.players) {
        if (tm.id == myPlayerId || tm.team != myTeam) continue;
        if (tm.discIndex < 0 || tm.discIndex >= (int)authW.discs.size()) continue;
        const Disc& tmD = authW.discs[tm.discIndex];

        Vec2 pred(tmD.pos.x + tmD.speed.x * 12.0, tmD.pos.y + tmD.speed.y * 12.0);
        double distFromBall = std::hypot(pred.x - bPos.x, pred.y - bPos.y);
        if (distFromBall < 35.0) continue;

        double minOppToTm = 220.0;
        double minOppToLane = 180.0;
        double ldx = pred.x - bPos.x, ldy = pred.y - bPos.y;
        double lLenSq = std::max(1.0, ldx * ldx + ldy * ldy);
        for (const auto& op : authW.players) {
            if (op.team == 0 || op.team == myTeam) continue;
            if (op.discIndex < 0 || op.discIndex >= (int)authW.discs.size()) continue;
            const Disc& opD = authW.discs[op.discIndex];
            double dTm = std::hypot(opD.pos.x - pred.x, opD.pos.y - pred.y);
            if (dTm < minOppToTm) minOppToTm = dTm;

            double proj = std::clamp(((opD.pos.x - bPos.x) * ldx + (opD.pos.y - bPos.y) * ldy) / lLenSq, 0.08, 0.92);
            double lx = bPos.x + ldx * proj, ly = bPos.y + ldy * proj;
            double dLane = std::hypot(opD.pos.x - lx, opD.pos.y - ly);
            if (dLane < minOppToLane) minOppToLane = dLane;
        }

        double tmOpenNorm   = std::clamp((minOppToTm - 26.0) / 145.0, 0.0, 1.0);
        double laneOpenNorm = std::clamp((minOppToLane - 22.0) / 90.0, 0.0, 1.0);
        int openPct = std::clamp(static_cast<int>(std::round((tmOpenNorm * 0.65 + laneOpenNorm * 0.35) * 100.0)), 0, 100);

        double distToOppGoal = std::hypot(pred.x - oppGoalX, pred.y - oppGoalY);
        double goalBonus = (type == SetPieceType::Corner)
            ? (std::max(0.0, 720.0 - distToOppGoal) * 0.55)
            : (type == SetPieceType::GoalKick ? std::max(0.0, (pred.x - bPos.x) * attackDirX) * 0.12
                                              : std::max(0.0, 900.0 - distToOppGoal) * 0.25);
        double rangePen = (distFromBall > 950.0) ? ((distFromBall - 950.0) * 0.6) : 0.0;
        double score = openPct * 4.5 + goalBonus - rangePen;

        SetPieceTarget t;
        t.playerId = tm.id;
        t.name = tm.name;
        t.predPos = pred;
        t.opennessPct = openPct;
        t.score = score;
        list.push_back(std::move(t));
    }

    std::sort(list.begin(), list.end(), [](const SetPieceTarget& a, const SetPieceTarget& b) {
        return a.score > b.score;
    });
    if (list.size() > 5) list.resize(5);
    return list;
}

int TacticalAssistant::findOptimalCornerTeammate(const World& authW, uint32_t myPlayerId, int myTeam, double gx,
                                                   Vec2* outPredPos, std::string* outName) {
    (void)gx;
    auto ranked = getRankedSetPieceTeammates(authW, myPlayerId, myTeam, SetPieceType::Corner);
    if (ranked.empty()) return -1;
    if (outPredPos) *outPredPos = ranked[0].predPos;
    if (outName) *outName = ranked[0].name;
    return static_cast<int>(ranked[0].playerId);
}

void TacticalAssistant::cancelMacros() {
    rsMacroSlideTriggered = false;
    rsMacroSprintTriggered = false;
    rsMacroElapsedTicks = 0;
    rsDoubleSlideStage = 0;
    rsDoubleSlideGapTicks = 0;
    rsSlideChainRemaining = 0;
    rsCurrentState = RSSuperpowerState::None;
    rsChargeProgress = 0.0f;
    cancelAutoCorner();
}

void TacticalAssistant::onCooldownNoticeReceived(int seconds) {
    rsCooldownRemainingMs = static_cast<float>(seconds * 1000);
}

void TacticalAssistant::updateTimers(float dtSeconds) {
    float dtMs = dtSeconds * 1000.0f;
    if (rsCooldownRemainingMs > 0.0f) {
        rsCooldownRemainingMs = std::max(0.0f, rsCooldownRemainingMs - dtMs);
    }

    if (typingSpamEnabled) {
        typingSpamTimer += dtMs;
        int interval = std::clamp(typingSpamSpeedMs, 5, 500);
        if (typingSpamTimer >= interval) {
            typingSpamTimer = 0.0f;
            typingSpamState = !typingSpamState;
        }
    } else {
        typingSpamTimer = 0.0f;
        typingSpamState = false;
    }
}

void TacticalAssistant::analyze(const World& renderWorld, const World* realWorld, uint32_t myPlayerId) {
    // Use 0-extrapolation authoritative world if provided; otherwise fallback to renderWorld
    const World& authW = (realWorld && realWorld->hasMatch && !realWorld->discs.empty()) ? *realWorld : renderWorld;

    if (!authW.hasMatch || authW.discs.empty() || !authW.stadium) {
        manualAimIsNearBall = false;
        manualAimCanKick = false;
        ballRollPath.clear();
        manualAimPath.clear();
        cachedRollValid = false;
        cachedAimValid = false;
        return;
    }

    // Fast sub-frame cache: skip redundant 200Hz analyze() work when 60Hz world tick & positions haven't changed!
    {
        static thread_local uint32_t sLastTick = 0xFFFFFFFFu;
        static thread_local const Stadium* sLastStadium = nullptr;
        static thread_local Vec2 sLastBall{1e9, 1e9};
        static thread_local Vec2 sLastMe{1e9, 1e9};
        static thread_local bool sLastRollFlag = false;
        static thread_local bool sLastAimFlag = false;
        static thread_local bool sLastAccAimFlag = false;
        const Player* meChk = authW.getPlayer(myPlayerId);
        Vec2 curMe = (meChk && meChk->discIndex >= 0 && meChk->discIndex < (int)authW.discs.size())
            ? authW.discs[meChk->discIndex].pos : Vec2{0.0, 0.0};
        const Vec2& curBall = authW.discs[0].pos;
        if (sLastTick == authW.currentTick && sLastStadium == authW.stadium.get() &&
            sLastBall.x == curBall.x && sLastBall.y == curBall.y &&
            sLastMe.x == curMe.x && sLastMe.y == curMe.y &&
            sLastRollFlag == showBallRollTrajectory && sLastAimFlag == showLiveAimTrajectory &&
            sLastAccAimFlag == accurateAimLine) {
            return;
        }
        sLastTick = authW.currentTick;
        sLastStadium = authW.stadium.get();
        sLastBall = curBall;
        sLastMe = curMe;
        sLastRollFlag = showBallRollTrajectory;
        sLastAimFlag = showLiveAimTrajectory;
        sLastAccAimFlag = accurateAimLine;
    }

    manualAimIsNearBall = false;
    manualAimCanKick = false;

    // Auto-detect excluded goal color for multi-goal / FFA rooms when Auto-Goal: Any Goal is enabled:
    // - Arms a refresh after a pause ends, on match reset, when stadium goal colors change (e.g. player eliminated),
    //   or when entering the pitch from spectator.
    // - Only updates autoGoalExcludeColor if you are actually positioned AT a goal (not spawned in the middle
    //   after losing a life). If you spawned in the middle and your previous color still exists, it keeps it!
    {
        const auto& curGoalColors = getStadiumGoalColorCache(*authW.stadium).uniqueColors;
        if (curGoalColors != lastStadiumGoalColors) {
            lastStadiumGoalColors = curGoalColors;
            pendingAutoExcludeRefresh = true;
        }

        const Player* meTrack = authW.getPlayer(myPlayerId);
        int curDiscIdx = (meTrack && meTrack->discIndex >= 0 && meTrack->discIndex < (int)authW.discs.size())
            ? meTrack->discIndex : -1;
        if (curDiscIdx >= 0 && lastPlayerDiscIndex < 0) {
            pendingAutoExcludeRefresh = true;
        }
        lastPlayerDiscIndex = curDiscIdx;

        if (authW.pauseTickCounter > 0) {
            wasMatchPaused = true;
        } else if (wasMatchPaused) {
            wasMatchPaused = false;
            pendingAutoExcludeRefresh = true;
        }

        if (pendingAutoExcludeRefresh && authW.pauseTickCounter == 0 && autoGoalAnyGoal &&
            !authW.stadium->goals.empty() && curDiscIdx >= 0) {
            const Vec2& myPos = authW.discs[curDiscIdx].pos;
            Vec2 arenaCenter{0.0, 0.0};
            for (const auto& g : authW.stadium->goals) {
                arenaCenter.x += (g.p0.x + g.p1.x) * 0.5;
                arenaCenter.y += (g.p0.y + g.p1.y) * 0.5;
            }
            arenaCenter.x /= static_cast<double>(authW.stadium->goals.size());
            arenaCenter.y /= static_cast<double>(authW.stadium->goals.size());

            double bestDist = 1e18;
            double secondDist = 1e18;
            const Goal* closestGoal = nullptr;
            for (const auto& g : authW.stadium->goals) {
                double abx = g.p1.x - g.p0.x, aby = g.p1.y - g.p0.y;
                double lenSq = abx * abx + aby * aby;
                double d = 0.0;
                if (lenSq < 1e-9) {
                    d = std::hypot(myPos.x - g.p0.x, myPos.y - g.p0.y);
                } else {
                    double t = std::clamp(((myPos.x - g.p0.x) * abx + (myPos.y - g.p0.y) * aby) / lenSq, 0.0, 1.0);
                    d = std::hypot(myPos.x - (g.p0.x + t * abx), myPos.y - (g.p0.y + t * aby));
                }
                if (d < bestDist) {
                    secondDist = bestDist;
                    bestDist = d;
                    closestGoal = &g;
                } else if (d < secondDist) {
                    secondDist = d;
                }
            }

            double distFromCenter = std::hypot(myPos.x - arenaCenter.x, myPos.y - arenaCenter.y);
            bool atAGoal = closestGoal && (bestDist < distFromCenter) &&
                           (authW.stadium->goals.size() == 1 || bestDist < secondDist * 0.75);

            if (atAGoal) {
                autoGoalExcludeColor = static_cast<int32_t>(getGoalColor(*authW.stadium, *closestGoal));
                pendingAutoExcludeRefresh = false;
            } else {
                // Spawned in the middle (e.g. lost a life): keep previous excluded color if it still exists
                bool oldColorStillValid = (autoGoalExcludeColor >= 0) &&
                    (std::find(curGoalColors.begin(), curGoalColors.end(),
                               static_cast<uint32_t>(autoGoalExcludeColor)) != curGoalColors.end());
                if (oldColorStillValid) {
                    pendingAutoExcludeRefresh = false;
                }
            }
        }
    }

    const Disc& ball = authW.discs[0];

    // 0. Update LDC Pass-Chain Opponent-Touch Reset & Pending Calibration Timeout (strictly once per authoritative tick)
    {
        std::lock_guard<std::mutex> lock(powerMutex);
        if (authW.currentTick != lastTrackedWorldTick) {
            lastTrackedWorldTick = authW.currentTick;

            if (authW.matchState != 1) {
                passChainTeam = 0;
                passChainCount = 0;
                lastKickerId = 0;
                lastKickerTeam = 0;
                hasPendingKickCalib = false;
            } else {
                // Flush un-overridden kick calibration after 4 ticks (confirms vanilla 1.0x kick on non-boost rooms)
                if (hasPendingKickCalib && authW.currentTick > pendingKickEv.tick + 4) {
                    int b = std::clamp(pendingKickChain, 0, kMaxPassChainBins - 1);
                    if (!chainCalibrated[b]) {
                        chainMult[b] = 1.0;
                        chainImpMult[b] = 1.0;
                        chainCalibrated[b] = true;
                    } else {
                        chainMult[b] = chainMult[b] * 0.70 + 1.0 * 0.30;
                        chainImpMult[b] = chainImpMult[b] * 0.70 + 1.0 * 0.30;
                    }
                    hasPendingKickCalib = false;
                }

                // Reset pass chain on timeout or opponent physical ball touch/deflection
                if (passChainTeam != 0) {
                    if (authW.currentTick > lastKickTick + 450) {
                        passChainTeam = 0;
                        passChainCount = 0;
                    } else {
                        for (const auto& p : authW.players) {
                            if (p.team == 0 || p.team == passChainTeam) continue;
                            if (p.discIndex < 0 || p.discIndex >= (int)authW.discs.size()) continue;
                            const Disc& oD = authW.discs[p.discIndex];
                            double d = std::hypot(ball.pos.x - oD.pos.x, ball.pos.y - oD.pos.y);
                            if (d <= ball.radius + oD.radius + 1.5) {
                                passChainTeam = 0;
                                passChainCount = 0;
                                lastKickerId = p.id;
                                lastKickerTeam = p.team;
                                lastKickTick = authW.currentTick;
                                break;
                            }
                        }
                    }
                }
            }
        }
    }

    // 1. Current Ball Roll Path & Wall Bounce Simulation (cached across high-FPS frames with identical 60Hz state)
    if (showBallRollTrajectory) {
        double ballSpeed = fastHypot(ball.speed.x, ball.speed.y);
        if (ballSpeed > 0.08) {
            bool rollHit = cachedRollValid &&
                           cachedRollStadium == authW.stadium.get() &&
                           cachedRollTicks == trajectoryPreviewTicks &&
                           cachedRollBallPos.x == ball.pos.x && cachedRollBallPos.y == ball.pos.y &&
                           cachedRollBallVel.x == ball.speed.x && cachedRollBallVel.y == ball.speed.y;
            if (!rollHit) {
                simulateBallTrajectory(authW, ball.pos, ball.speed, trajectoryPreviewTicks, ballRollPath);
                cachedRollStadium = authW.stadium.get();
                cachedRollBallPos = ball.pos;
                cachedRollBallVel = ball.speed;
                cachedRollTicks = trajectoryPreviewTicks;
                cachedRollValid = true;
            }
        } else {
            ballRollPath.clear();
            cachedRollValid = false;
        }
    } else {
        ballRollPath.clear();
        cachedRollValid = false;
    }

    // 2. Live Manual Aim Line & Continuous Distance-based Dribble Blend (based on 0-extrap world)
    const Player* me = authW.getPlayer(myPlayerId);
    if (!me || me->discIndex < 0 || me->discIndex >= (int)authW.discs.size()) {
        manualAimPath.clear();
        cachedAimValid = false;
        return;
    }

    const Disc& myDisc = authW.discs[me->discIndex];
    double sumR = ball.radius + myDisc.radius;
    double distMeBall = fastHypot(ball.pos.x - myDisc.pos.x, ball.pos.y - myDisc.pos.y);
    double gap = distMeBall - sumR;

    double maxAimGap = static_cast<double>(std::clamp(aimLineDistance, 20, 300));
    manualAimIsNearBall = (gap <= maxAimGap);
    manualAimCanKick = (gap < 4.0) && (me->kickCooldown <= 0 && me->kickRateCounter >= 0);

    if (showLiveAimTrajectory && manualAimIsNearBall) {
        int curChain = 0;
        {
            std::lock_guard<std::mutex> lock(powerMutex);
            curChain = passChainCount;
        }
        bool aimHit = cachedAimValid &&
                      cachedAimStadium == authW.stadium.get() &&
                      cachedAimTicks == trajectoryPreviewTicks &&
                      cachedAimTeam == me->team &&
                      cachedAimChain == curChain &&
                      cachedAimAccurate == accurateAimLine &&
                      cachedAimBallPos.x == ball.pos.x && cachedAimBallPos.y == ball.pos.y &&
                      cachedAimBallVel.x == ball.speed.x && cachedAimBallVel.y == ball.speed.y &&
                      cachedAimMyPos.x == myDisc.pos.x && cachedAimMyPos.y == myDisc.pos.y &&
                      (!accurateAimLine || (cachedAimMyVel.x == myDisc.speed.x && cachedAimMyVel.y == myDisc.speed.y));
        if (!aimHit) {
            Vec2 contactNormal = safeNormalize(Vec2(ball.pos.x - myDisc.pos.x, ball.pos.y - myDisc.pos.y));
            if (accurateAimLine) {
                const auto& pp = authW.stadium ? authW.stadium->playerPhysics : PlayerPhysics{};
                double pAccel = (pp.acceleration > 0.005) ? pp.acceleration : 0.1;
                double pDamp  = (pp.damping > 0.1 && pp.damping < 1.0) ? pp.damping : 0.96;
                double maxPlayerSpd = pAccel / std::max(1e-4, 1.0 - pDamp);
                double baseKick = (pp.kickStrength > 0.05) ? pp.kickStrength : 5.0;
                double bInvM = (ball.invMass > 0.01) ? ball.invMass : 1.0;
                double bDamp = (ball.damping > 0.1 && ball.damping < 1.0) ? ball.damping : 0.99;

                // Only include elastic body-collision bounce when ACTUALLY touching (gap <= 0.15u).
                // Kicking from the outer 4u kick ring without touching gives ZERO body bounce!
                Vec2 simBallVel = ball.speed;
                if (gap <= 0.15) {
                    double relNormalVel = (ball.speed.x - myDisc.speed.x) * contactNormal.x +
                                          (ball.speed.y - myDisc.speed.y) * contactNormal.y;
                    double invSum = bInvM + myDisc.invMass;
                    if (invSum > 1e-6 && relNormalVel < 0.0) {
                        double massRatio = bInvM / invSum;
                        double bounce = (ball.bCoef * myDisc.bCoef + 1.0) * relNormalVel;
                        double imp = massRatio * bounce;
                        simBallVel.x -= contactNormal.x * imp;
                        simBallVel.y -= contactNormal.y * imp;
                    }
                }

                // Use exact map kickStrength * invMass, plus ONLY directly calibrated pass-chain boost
                // (never extrapolate uncalibrated multipliers that wildly inflate predicted distance!)
                bool chainCalib = false;
                int nextChain = 0;
                Vec2 kickVel = predictPostKickBallVelocity(authW, ball, simBallVel, contactNormal, me->team, myPlayerId, &chainCalib, &nextChain);
                if (!chainCalib) {
                    double baseDelta = baseKick * bInvM;
                    kickVel = Vec2(simBallVel.x + baseDelta * contactNormal.x,
                                   simBallVel.y + baseDelta * contactNormal.y);
                }

                manualAimLaunchSpeed = std::hypot(kickVel.x, kickVel.y);
                manualAimPath.clear();
                manualAimSpeeds.clear();
                manualAimHitsGoal = false;

                // Stop at realistic playable speed relative to THIS map's player speed (not a dead 0.12u/tick crawl!)
                const double stopSpeed = std::max(0.85, maxPlayerSpd * 0.45);
                constexpr int kAccMaxTicks = 160;
                manualAimPath.reserve(kAccMaxTicks / 2 + 2);
                manualAimSpeeds.reserve(kAccMaxTicks / 2 + 2);
                manualAimPath.push_back(ball.pos);
                manualAimSpeeds.push_back(manualAimLaunchSpeed);

                Vec2 pos = ball.pos;
                Vec2 vel = kickVel;
                Vec2 grav = ball.gravity;
                int bounceCount = 0;
                double minPostClear = 1e9;
                for (int t = 1; t <= kAccMaxTicks; ++t) {
                    Vec2 prev = pos;
                    pos.x += vel.x;
                    pos.y += vel.y;
                    vel.x = bDamp * (vel.x + grav.x);
                    vel.y = bDamp * (vel.y + grav.y);
                    // Decay temporary curve/drag gravity impulses so they don't accelerate forever
                    grav.x *= 0.95;
                    grav.y *= 0.95;
                    resolveBallStaticCollisions(authW, ball, pos, vel, bounceCount, minPostClear);

                    double spd = std::hypot(vel.x, vel.y);
                    bool hitGoal = false;
                    if (authW.stadium) {
                        for (const auto& g : authW.stadium->goals) {
                            if (g.check(pos, prev)) {
                                double rX = pos.x - prev.x, rY = pos.y - prev.y;
                                double sX = g.p1.x - g.p0.x, sY = g.p1.y - g.p0.y;
                                double denom = rX * sY - rY * sX;
                                double hitFrac = 0.5;
                                if (std::abs(denom) > 1e-9) {
                                    hitFrac = std::clamp(((g.p0.x - prev.x) * rY - (g.p0.y - prev.y) * rX) / denom, 0.0, 1.0);
                                }
                                pos = Vec2(g.p0.x + sX * hitFrac, g.p0.y + sY * hitFrac);
                                hitGoal = true;
                                break;
                            }
                        }
                    }

                    if (hitGoal) {
                        manualAimPath.push_back(pos);
                        manualAimSpeeds.push_back(spd);
                        manualAimHitsGoal = true;
                        break;
                    }
                    if ((t % 2 == 0) || spd < stopSpeed || t == kAccMaxTicks) {
                        manualAimPath.push_back(pos);
                        manualAimSpeeds.push_back(spd);
                    }
                    if (spd < stopSpeed) break;
                }
            } else {
                Vec2 kickVel = predictPostKickBallVelocity(authW, ball, ball.speed, contactNormal, me->team, myPlayerId);
                simulateBallTrajectory(authW, ball.pos, kickVel, trajectoryPreviewTicks, manualAimPath);
                manualAimSpeeds.clear();
                manualAimHitsGoal = false;
                manualAimLaunchSpeed = std::hypot(kickVel.x, kickVel.y);
            }
            cachedAimStadium = authW.stadium.get();
            cachedAimBallPos = ball.pos;
            cachedAimBallVel = ball.speed;
            cachedAimMyPos = myDisc.pos;
            cachedAimMyVel = myDisc.speed;
            cachedAimTicks = trajectoryPreviewTicks;
            cachedAimTeam = me->team;
            cachedAimChain = curChain;
            cachedAimAccurate = accurateAimLine;
            cachedAimValid = true;
        }
    } else {
        manualAimPath.clear();
        manualAimSpeeds.clear();
        manualAimHitsGoal = false;
        cachedAimValid = false;
    }

    // 4. Real Soccer Room & Server Headless Avatar Sync (100% authoritative from websocket)
    for (const auto& p : authW.players) {
        if (p.headlessAvatar.has_value()) {
            const std::string& hav = *p.headlessAvatar;
            if (hav == "👟" || hav == "⚡" || hav == "💨" || hav == "🚫") {
                rsRoomDetected = true;
                break;
            }
        }
    }

    if (me) {
        if (me->headlessAvatar.has_value() && !me->headlessAvatar->empty()) {
            rsRoomDetected = true;
            const std::string& myAv = *me->headlessAvatar;
            if (myAv == "👟") {
                rsCurrentState = RSSuperpowerState::SlideReady;
            } else if (myAv == "⚡" || myAv == "💨") {
                rsCurrentState = RSSuperpowerState::SprintReady;
            } else if (myAv == "🚫") {
                cancelMacros();
                rsCurrentState = RSSuperpowerState::None;
            }
        } else {
            // Headless avatar cleared by server
            if (rsCurrentState == RSSuperpowerState::SlideReady || rsCurrentState == RSSuperpowerState::SprintReady) {
                // If user was in slide/sprint and server cleared avatar, power finished or timed out
                if (rsManualKickTicks > 0) {
                    rsCurrentState = RSSuperpowerState::Cancelled;
                } else {
                    rsCurrentState = RSSuperpowerState::None;
                }
            } else if (rsCurrentState == RSSuperpowerState::Charging && rsManualKickTicks == 0 && !rsMacroSlideTriggered && !rsMacroSprintTriggered) {
                rsCurrentState = RSSuperpowerState::None;
            }
        }
    }
}

void TacticalAssistant::resetTickSync() {
    lastProcessedTick = 0xFFFFFFFFu;
    activeKickPulseTick = 0xFFFFFFFFu;
    forcedReleaseTick = 0xFFFFFFFFu;
    suppressHaloReleaseTicks = 0;
    suppressLocalKickHalo = false;
    isFakeShooting = false;
    isRealShooting = false;
    fakeShotJustPulsed = false;
    kickJustPulsed = false;
    autoGoalHoldTicks = 0;
    autoSaveHoldTicks = 0;
    fakeShotHoldRemainingTicks = 0;
    kickCooldownWaitTicks = 0;
    fakeShotCooldownRemainingTicks = 0;
    fastFakeRetreatTicksRemaining = 0;
    lastSlowMoveAllowed = true;
}

uint32_t TacticalAssistant::computeInputMask(const World& renderWorld, const World* realWorld, uint32_t myPlayerId, uint32_t manualKeyMask, uint32_t lastSentMask, uint32_t simTick) {
    if (!renderWorld.hasMatch || renderWorld.discs.empty() || !renderWorld.stadium) {
        isFakeShooting = false;
        isRealShooting = false;
        suppressLocalKickHalo = false;
        return manualKeyMask;
    }

    // Server-Tick Synchronization Gate:
    // Per-tick cooldowns, pulse releases, and automated kick decisions ONLY advance once per
    // unique server targetFrame (`simTick`). Mid-tick WASD/Spacebar events (`isNewTick == false`)
    // update movement/manual inputs immediately WITHOUT cancelling an active kick pulse on the same frame!
    bool isNewTick = (simTick == 0xFFFFFFFFu) || (simTick != lastProcessedTick);
    if (isNewTick && simTick != 0xFFFFFFFFu) {
        lastProcessedTick = simTick;
    }

    if (isNewTick) {
        isFakeShooting = false;
        isRealShooting = false;
        if (suppressHaloReleaseTicks > 0) {
            suppressHaloReleaseTicks--;
        }
        suppressLocalKickHalo = (suppressHaloReleaseTicks > 0) && ((manualKeyMask & 16u) == 0);
    } else if ((manualKeyMask & 16u) != 0) {
        suppressLocalKickHalo = false;
    }

    uint32_t outMask = manualKeyMask;

    // 0. Penalty Goalkeeper Auto-Saver [8] or Full-Match Smart Goalkeeper [7]
    if (penaltyGkEnabled || smartGkEnabled) {
        const World& authW = (realWorld && realWorld->hasMatch && !realWorld->discs.empty()) ? *realWorld : renderWorld;
        // For Smart GK [7], automatically delegate Own Goal Kicks & Own Defensive Free Kicks
        // to the precision 3-stage Universal Set-Piece Engine (`autoCornerStage`) so the GK executes
        // true Real Soccer power-charged curved/direct kicks straight to the highest-ranked teammate!
        if (smartGkEnabled && !penaltyGkEnabled) {
            const Player* me = authW.getPlayer(myPlayerId);
            if (me && me->team != 0 && me->discIndex >= 0 && me->discIndex < (int)authW.discs.size() &&
                authW.stadium && !authW.stadium->goals.empty()) {
                const Disc& md = authW.discs[me->discIndex];
                const Disc& bd = authW.discs[0];
                double bSpd = std::hypot(bd.speed.x, bd.speed.y);
                double myDist = std::hypot(bd.pos.x - md.pos.x, bd.pos.y - md.pos.y);

                double minOppDist = 1e9, minTmDist = 1e9;
                for (const auto& p : authW.players) {
                    if (p.team == 0 || p.id == myPlayerId) continue;
                    if (p.discIndex < 0 || p.discIndex >= (int)authW.discs.size()) continue;
                    double d = std::hypot(bd.pos.x - authW.discs[p.discIndex].pos.x, bd.pos.y - authW.discs[p.discIndex].pos.y);
                    if (p.team != me->team) minOppDist = std::min(minOppDist, d);
                    else minTmDist = std::min(minTmDist, d);
                }

                // Cancel active set-piece immediately if ball moves, an enemy approaches, or a teammate takes it
                if (autoCornerStage > 0) {
                    if (bSpd > 1.5 || minOppDist < 95.0 || (minTmDist < 36.0 && minTmDist + 10.0 < myDist)) {
                        cancelAutoCorner();
                    }
                } else if (bSpd < 0.30 && minOppDist > 125.0) {
                    // Locate our own defended goal
                    double goalX = (me->team == 1) ? -1150.0 : 1150.0;
                    double goalCenterY = 0.0, goalHalfW = 124.0;
                    for (const auto& g : authW.stadium->goals) {
                        if (g.team == me->team) {
                            goalX = 0.5 * (g.p0.x + g.p1.x);
                            goalCenterY = 0.5 * (g.p0.y + g.p1.y);
                            goalHalfW = std::max(20.0, 0.5 * std::abs(g.p1.y - g.p0.y));
                            break;
                        }
                    }
                    double inwardSign = (goalX > 0.0) ? -1.0 : 1.0;
                    double postX = goalX + inwardSign * ((std::abs(goalX) > 1000.0) ? 11.45 : 8.0);
                    double pitchHalfX = std::max(200.0, std::abs(postX));
                    double sixYardDepth = pitchHalfX * 0.105;
                    double rawDepth = (bd.pos.x - postX) * inwardSign;

                    bool blockerNear = false;
                    for (size_t di = 1; di < authW.discs.size(); ++di) {
                        if (authW.discs[di].radius >= 50.0 &&
                            std::hypot(authW.discs[di].pos.x - bd.pos.x, authW.discs[di].pos.y - bd.pos.y) < 200.0) {
                            blockerNear = true;
                            break;
                        }
                    }

                    bool isOwnGkSpot = (rawDepth > 30.0 && rawDepth < sixYardDepth * 1.35 &&
                                        std::abs(bd.pos.y - goalCenterY) < goalHalfW * 0.65 &&
                                        minOppDist > pitchHalfX * 0.18 &&
                                        (myDist < minTmDist + 20.0 || minTmDist > 85.0));
                    bool isOwnDefFk  = (blockerNear && rawDepth > sixYardDepth * 1.1 && rawDepth < pitchHalfX * 0.85 &&
                                        myDist + 15.0 < minTmDist && minOppDist > 145.0);

                    if (isOwnGkSpot || isOwnDefFk) {
                        SetPieceType spType = isOwnGkSpot ? SetPieceType::GoalKick : detectSetPieceType(authW, me->team);
                        auto ranked = getRankedSetPieceTeammates(authW, myPlayerId, me->team, spType);
                        bool useCurve = false;
                        if (!ranked.empty()) {
                            double tDist = std::hypot(ranked[0].predPos.x - bd.pos.x, ranked[0].predPos.y - bd.pos.y);
                            useCurve = rsRoomDetected && (spType != SetPieceType::ThrowIn) && (tDist > 360.0);
                        }
                        activeSetPieceType = spType;
                        autoCornerMode = 2; // Pass to highest-ranked open teammate!
                        autoCornerTargetId = 0;
                        autoCornerUseCurve = useCurve;
                        autoCornerGoalSignX = (bd.pos.x >= 0.0) ? 1 : -1;
                        autoCornerSideSignY = (bd.pos.y >= 0.0) ? 1 : -1;
                        autoCornerSpinSign  = (bd.pos.y >= 0.0) ? 1 : -1;
                        autoCornerStage = 1;
                        autoCornerTicks = 0;
                        autoCornerChargeTicks = 0;
                    }
                }
            } else if (autoCornerStage > 0) {
                cancelAutoCorner();
            }
        }

        // If Smart GK armed the 3-stage set-piece assistant, let the exact set-piece block below drive it!
        if (!(smartGkEnabled && !penaltyGkEnabled && autoCornerStage > 0)) {
            uint32_t gkMask = penaltyGkEnabled
                ? computePenaltyGkInput(authW, myPlayerId)
                : computeSmartGkInput(authW, myPlayerId);
            // Respect 1-tick kick pulse release ONLY when actually kicking the ball (allow holding X off-ball only for emergency Slide/Sprint!)
            bool nearBallForKick = true;
            if (smartGkEnabled && !penaltyGkEnabled) {
                if (const Player* me = authW.getPlayer(myPlayerId)) {
                    if (me->discIndex >= 0 && me->discIndex < (int)authW.discs.size()) {
                        const Disc& md = authW.discs[me->discIndex];
                        const Disc& bd = authW.discs[0];
                        double rSum = ((md.radius > 1.0) ? md.radius : 14.0) + ((bd.radius > 1.0) ? bd.radius : 7.6);
                        nearBallForKick = (std::hypot(bd.pos.x - md.pos.x, bd.pos.y - md.pos.y) - rSum) < 6.0;
                    }
                }
            }
            if (isNewTick && nearBallForKick && (lastSentMask & 16u) != 0 && (gkMask & 16u) != 0) {
                gkMask &= ~16u;
            }
            return gkMask;
        }
    }

    // Auto-Shaker [B]: rapid jitter / shake movement while holding 'B'
    // Alternates movement directions every autoShakeFrequencyTicks (1..12 ticks)
    // - If stationary: oscillates Left (4) and Right (8) around the exact same spot
    // - If moving horizontally: oscillates perpendicular vertical component Up (1) and Down (2)
    // - If moving vertically/diagonally: oscillates horizontal component Left (4) and Right (8)
    if (autoShakeEnabled && holdingShakeKey) {
        isAutoShaking = true;
        if (isNewTick) {
            autoShakeTickCounter++;
        }
        int period = std::clamp(autoShakeFrequencyTicks, 1, 12);
        bool phase = ((autoShakeTickCounter / period) & 1) == 0;
        uint32_t dirBits = outMask & 15u;
        if (dirBits == 0) {
            outMask = (outMask & ~15u) | (phase ? 4u : 8u);
        } else if ((dirBits & 12u) != 0 && (dirBits & 3u) == 0) {
            outMask = (outMask & ~3u) | (phase ? 1u : 2u);
        } else {
            outMask = (outMask & ~12u) | (phase ? 4u : 8u);
        }
    } else {
        isAutoShaking = false;
        if (isNewTick) autoShakeTickCounter = 0;
    }

    // Moon Satellite Orbit around Ball [O]:
    // Computes tangent and radial correction vectors relative to ball position and velocity
    // to revolve around the ball at max speed in perfect circular fashion!
    const World& authWorld = (realWorld && realWorld->hasMatch && !realWorld->discs.empty()) ? *realWorld : renderWorld;
    const Player* myPl = authWorld.getPlayer(myPlayerId);

    if (ballOrbitEnabled && holdingOrbitKey && myPl && myPl->discIndex >= 0 &&
        myPl->discIndex < (int)authWorld.discs.size() && !authWorld.discs.empty()) {
        const Disc& meD = authWorld.discs[myPl->discIndex];
        const Disc& bD = authWorld.discs[0];

        double clearance = std::clamp(ballOrbitDistance, 0, 20);
        double sumR = bD.radius + meD.radius;
        // When set to Surface (0), hug tightly inside kick range (< 3.5u) without flinging outward!
        double targetDist = sumR + (clearance == 0 ? 0.35 : clearance);
        double maxOrbitDist = targetDist + (clearance == 0 ? 2.4 : 3.5);

        double rx = meD.pos.x - bD.pos.x;
        double ry = meD.pos.y - bD.pos.y;
        double currentDist = std::hypot(rx, ry);

        if (currentDist > 0.001) {
            isOrbitingBall = true;
            double ux = rx / currentDist;
            double uy = ry / currentDist;

            double effectiveOrbitDir = (orbitDirection >= 0 ? 1.0 : -1.0);
            double tx = -uy * effectiveOrbitDir;
            double ty = ux * effectiveOrbitDir;

            double distDiff = currentDist - targetDist;
            double accelVal = (authWorld.stadium) ? authWorld.stadium->playerPhysics.acceleration : 0.1;
            double playerDamp = (authWorld.stadium) ? authWorld.stadium->playerPhysics.damping : 0.96;

            Vec2 nextBallPos(bD.pos.x + bD.speed.x, bD.pos.y + bD.speed.y);

            static const uint32_t candidateMasks[9] = { 1, 2, 4, 8, 5, 9, 6, 10, 0 };
            uint32_t bestMask = 0;
            double bestScore = -1e9;
            double minAllowedDist = bD.radius + meD.radius + 0.02;
            double desiredRadialVel = std::clamp((targetDist - currentDist) * 0.28, -1.4, 1.4);

            for (uint32_t mask : candidateMasks) {
                double ix = ((mask & 8) > 0) - ((mask & 4) > 0);
                double iy = ((mask & 2) > 0) - ((mask & 1) > 0);
                if (ix != 0.0 && iy != 0.0) {
                    ix *= 0.7071067811865475;
                    iy *= 0.7071067811865475;
                }

                Vec2 testSpeed = meD.speed;
                testSpeed.x += ix * accelVal;
                testSpeed.y += iy * accelVal;

                Vec2 testPos(meD.pos.x + testSpeed.x, meD.pos.y + testSpeed.y);
                testSpeed.x *= playerDamp;
                testSpeed.y *= playerDamp;

                double nextRx = testPos.x - nextBallPos.x;
                double nextRy = testPos.y - nextBallPos.y;
                double nextDist = std::hypot(nextRx, nextRy);

                double penalty = 0.0;
                if (nextDist < minAllowedDist) {
                    penalty = (minAllowedDist - nextDist) * 1500.0;
                }

                double nux = (nextDist > 1e-4) ? (nextRx / nextDist) : ux;
                double nuy = (nextDist > 1e-4) ? (nextRy / nextDist) : uy;
                double ntx = -nuy * effectiveOrbitDir;
                double nty =  nux * effectiveOrbitDir;

                double tangVel = testSpeed.x * ntx + testSpeed.y * nty;
                double radialVel = testSpeed.x * nux + testSpeed.y * nuy;
                double distError = std::abs(nextDist - targetDist);
                double radVelErr = std::abs(radialVel - desiredRadialVel);
                double score = tangVel * 16.0 - distError * 32.0 - radVelErr * 38.0 - penalty;

                if (score > bestScore) {
                    bestScore = score;
                    bestMask = mask;
                }
            }

            if (bestMask != 0 || distDiff <= 0.0) {
                outMask = (outMask & ~15u) | bestMask;
            }
        } else {
            isOrbitingBall = false;
        }
    } else {
        isOrbitingBall = false;
    }

    // Assisted Turn: pressing 2 WASD keys simultaneously while on/touching the ball smoothly rotates around it (zero freeze!)
    if (assistedTurnEnabled && !isOrbitingBall && !isAutoShaking && !isAxisAligning && !isAutoCornerActive() &&
        myPl && myPl->discIndex >= 0 && myPl->discIndex < (int)authWorld.discs.size() && !authWorld.discs.empty()) {
        uint32_t rawMove = outMask & 15u;
        bool hasHoriz = ((rawMove & 12u) != 0);
        bool hasVert  = ((rawMove &  3u) != 0);
        const Disc& meD = authWorld.discs[myPl->discIndex];
        const Disc& bD  = authWorld.discs[0];
        double sumR = bD.radius + meD.radius;
        double rx = meD.pos.x - bD.pos.x;
        double ry = meD.pos.y - bD.pos.y;
        double currentDist = std::hypot(rx, ry);
        double gap = currentDist - sumR;
        double maxGap = (assistedTurnDir != 0) ? 14.0 : 8.5;

        if (hasHoriz && hasVert && currentDist > 0.001 && gap <= maxGap) {
            if (assistedTurnDir == 0) {
                double inX = ((rawMove & 8u) ? 1.0 : 0.0) - ((rawMove & 4u) ? 1.0 : 0.0);
                double inY = ((rawMove & 2u) ? 1.0 : 0.0) - ((rawMove & 1u) ? 1.0 : 0.0);
                double tau = rx * inY - ry * inX; // Natural 2D rotational torque around the ball
                if (std::abs(tau) > 1.5) {
                    assistedTurnDir = (tau > 0.0) ? 1 : -1;
                } else {
                    assistedTurnDir = (inX * inY > 0.0) ? 1 : -1;
                }
            }

            double ux = rx / currentDist;
            double uy = ry / currentDist;
            double dirSign = (assistedTurnDir >= 0) ? 1.0 : -1.0;
            double targetDist = sumR + 0.35;
            double accelVal = (authWorld.stadium) ? authWorld.stadium->playerPhysics.acceleration : 0.1;
            double playerDamp = (authWorld.stadium) ? authWorld.stadium->playerPhysics.damping : 0.96;
            Vec2 nextBallPos(bD.pos.x + bD.speed.x, bD.pos.y + bD.speed.y);

            static const uint32_t moveMasks[8] = { 1, 2, 4, 8, 5, 9, 6, 10 }; // Never 0 -> zero freeze!
            uint32_t bestMask = rawMove;
            double bestScore = -1e18;
            double minAllowedDist = sumR + 0.02;
            double desiredRadialVel = std::clamp((targetDist - currentDist) * 0.30, -1.4, 1.4);

            for (uint32_t m : moveMasks) {
                double ix = ((m & 8u) ? 1.0 : 0.0) - ((m & 4u) ? 1.0 : 0.0);
                double iy = ((m & 2u) ? 1.0 : 0.0) - ((m & 1u) ? 1.0 : 0.0);
                if (ix != 0.0 && iy != 0.0) { ix *= 0.7071067811865475; iy *= 0.7071067811865475; }

                Vec2 testSpeed(meD.speed.x + ix * accelVal, meD.speed.y + iy * accelVal);
                Vec2 testPos(meD.pos.x + testSpeed.x, meD.pos.y + testSpeed.y);
                testSpeed.x *= playerDamp;
                testSpeed.y *= playerDamp;

                double nextRx = testPos.x - nextBallPos.x;
                double nextRy = testPos.y - nextBallPos.y;
                double nextDist = std::hypot(nextRx, nextRy);

                double penalty = (nextDist < minAllowedDist) ? ((minAllowedDist - nextDist) * 1400.0) : 0.0;
                double nux = (nextDist > 1e-4) ? (nextRx / nextDist) : ux;
                double nuy = (nextDist > 1e-4) ? (nextRy / nextDist) : uy;
                double ntx = -nuy * dirSign;
                double nty =  nux * dirSign;

                double tangVel = testSpeed.x * ntx + testSpeed.y * nty;
                double radialVel = testSpeed.x * nux + testSpeed.y * nuy;
                double distError = std::abs(nextDist - targetDist);
                double radVelErr = std::abs(radialVel - desiredRadialVel);
                double score = tangVel * 18.0 - distError * 30.0 - radVelErr * 34.0 - penalty;
                if (score > bestScore) { bestScore = score; bestMask = m; }
            }
            outMask = (outMask & ~15u) | bestMask;
        } else {
            assistedTurnDir = 0;
        }
    } else {
        assistedTurnDir = 0;
    }

    // Player Block [L] (hold): Locks onto nearest opposite-team player & cardinal side relative to them
    // (Left/Right -> imaginary Vertical line they cannot cross; Above/Below -> imaginary Horizontal line they cannot cross).
    // Uses 9-action 2D Receding-Horizon Minimax MPC with exact 2-disc + stadium-plane collision physics,
    // 0ms live `op.input` + anti-juke dual-shoulder slip scenarios, relative velocity matching, and proactive jockeying!
    if (holdingPlayerBlockKey && !isOrbitingBall && !isAutoShaking && !isAxisAligning && !isAutoCornerActive() &&
        myPl && myPl->team != 0 && myPl->discIndex >= 0 && myPl->discIndex < (int)authWorld.discs.size() &&
        (authWorld.matchState == 0 || authWorld.matchState == 1) && authWorld.pauseTickCounter == 0) {
        const Disc& meD = authWorld.discs[myPl->discIndex];
        const auto& pp = authWorld.stadium ? authWorld.stadium->playerPhysics : PlayerPhysics{};
        double pAccel     = (pp.acceleration > 0.001) ? pp.acceleration : 0.1;
        double pKickAccel = (pp.kickingAcceleration > 0.001) ? pp.kickingAcceleration : 0.07;
        double pDamp      = (pp.damping > 0.1 && pp.damping < 1.0) ? pp.damping : 0.96;
        double pKickDamp  = (pp.kickingDamping > 0.1 && pp.kickingDamping < 1.0) ? pp.kickingDamping : 0.96;
        double myR        = (meD.radius > 1.0) ? meD.radius : 14.0;

        // 1. Keep locked opponent if still valid & on opposite team; otherwise lock onto nearest opposite-team player
        const Player* targetOppPl = nullptr;
        const Disc* targetOpp = nullptr;
        if (playerBlockOppId != 0) {
            for (const auto& op : authWorld.players) {
                if (op.id == playerBlockOppId && op.team != 0 && op.team != myPl->team &&
                    op.discIndex >= 0 && op.discIndex < (int)authWorld.discs.size()) {
                    targetOppPl = &op;
                    targetOpp = &authWorld.discs[op.discIndex];
                    break;
                }
            }
        }
        if (!targetOpp) {
            double bestDistSq = 1e18;
            for (const auto& op : authWorld.players) {
                if (op.team == 0 || op.team == myPl->team) continue;
                if (op.discIndex < 0 || op.discIndex >= (int)authWorld.discs.size()) continue;
                const Disc& od = authWorld.discs[op.discIndex];
                double ddx = od.pos.x - meD.pos.x;
                double ddy = od.pos.y - meD.pos.y;
                double d2 = ddx * ddx + ddy * ddy;
                if (d2 < bestDistSq) {
                    bestDistSq = d2;
                    targetOppPl = &op;
                    targetOpp = &od;
                }
            }
            if (targetOppPl) {
                playerBlockOppId = targetOppPl->id;
                playerBlockSide = -1; // Re-detect cardinal side for new target
                playerBlockLastMask = 0;
            }
        }

        if (targetOpp && targetOppPl) {
            double oppR = (targetOpp->radius > 1.0) ? targetOpp->radius : 14.0;
            double sumR = myR + oppR;

            // 2. Lock cardinal blocking side & imaginary barrier line on first tick held
            if (playerBlockSide < 0) {
                double dx = meD.pos.x - targetOpp->pos.x;
                double dy = meD.pos.y - targetOpp->pos.y;
                if (std::abs(dx) >= std::abs(dy)) {
                    playerBlockSide = (dx < 0.0) ? 0 : 1; // 0: Left (block -X), 1: Right (block +X)
                    playerBlockLineCoord = meD.pos.x;
                } else {
                    playerBlockSide = (dy < 0.0) ? 2 : 3; // 2: Above (block -Y), 3: Below (block +Y)
                    playerBlockLineCoord = meD.pos.y;
                }
            }
            isPlayerBlocking = true;

            // 3. Extract exact physics parameters for both discs
            bool isVerticalLine = (playerBlockSide == 0 || playerBlockSide == 1);
            double blockNormal = (playerBlockSide == 0 || playerBlockSide == 2) ? 1.0 : -1.0;

            bool meKicking = ((outMask & 16u) != 0) || myPl->isKicking;
            double myAcc = meKicking ? pKickAccel : pAccel;
            double myDmp = meKicking ? pKickDamp  : pDamp;

            uint32_t oppIn = targetOppPl->input;
            bool oppKicking = ((oppIn & 16u) != 0) || targetOppPl->isKicking;
            double oppAcc = oppKicking ? pKickAccel : pAccel;
            double oppDmp = oppKicking ? pKickDamp  : pDamp;

            double meInvM  = (meD.invMass > 0.0) ? meD.invMass : 0.5;
            double oppInvM = (targetOpp->invMass > 0.0) ? targetOpp->invMass : 0.5;
            double massRatioMe = meInvM / (meInvM + oppInvM);
            double bounceFactor = meD.bCoef * targetOpp->bCoef + 1.0;
            bool discsCanCollide = ((targetOpp->cMask & meD.cGroup) != 0) && ((targetOpp->cGroup & meD.cMask) != 0);

            double meB  = isVerticalLine ? meD.pos.x : meD.pos.y;
            double meL  = isVerticalLine ? meD.pos.y : meD.pos.x;
            double oppB = isVerticalLine ? targetOpp->pos.x : targetOpp->pos.y;
            double oppL = isVerticalLine ? targetOpp->pos.y : targetOpp->pos.x;
            double oppLv = isVerticalLine ? targetOpp->speed.y : targetOpp->speed.x;

            // 4. Update anchored barrier line: squeeze space as we claim ground up to their chest,
            //    never retreat when they push in, and reset only if they truly slip past our plane!
            double liveContactCoord = oppB - blockNormal * (sumR - 0.8);
            double myDepthOnBlockSide = (oppB - meB) * blockNormal;
            if (myDepthOnBlockSide < sumR * 0.35) {
                playerBlockLineCoord = oppB - blockNormal * (sumR + 6.0);
            } else {
                double claimedCoord = ((meB - liveContactCoord) * blockNormal > 0.0) ? liveContactCoord : meB;
                if ((claimedCoord - playerBlockLineCoord) * blockNormal > 0.0) {
                    playerBlockLineCoord = claimedCoord;
                }
            }
            const double barrierCoord = playerBlockLineCoord;

            auto maskToAccelDir = [](uint32_t m, double& ax, double& ay) {
                ax = ((m & 8u) ? 1.0 : 0.0) - ((m & 4u) ? 1.0 : 0.0);
                ay = ((m & 2u) ? 1.0 : 0.0) - ((m & 1u) ? 1.0 : 0.0);
                if (ax != 0.0 && ay != 0.0) {
                    ax *= 0.7071067811865475;
                    ay *= 0.7071067811865475;
                }
            };

            // Exact 1D relative stopping-distance controller (matches opponent velocity instead of braking to 0!)
            auto relAxisCtrl = [&](double posErr, double velErrNext, double deadPos, double deadVel) -> int {
                double rv = -velErrNext; // our excess velocity relative to target's next-tick velocity
                double drift = 0.0;
                double v = rv;
                int bDir = (v > 0.0) ? -1 : ((v < 0.0) ? 1 : 0);
                if (bDir != 0) {
                    for (int s = 0; s < 25; ++s) {
                        double nv = v + bDir * myAcc;
                        if ((v > 0.0 && nv <= 0.0) || (v < 0.0 && nv >= 0.0)) break;
                        v = nv;
                        drift += v;
                        v *= myDmp;
                    }
                }
                double rem = posErr - drift;
                if (std::abs(posErr) <= deadPos && std::abs(velErrNext) <= deadVel) return 0;
                if (rem > deadPos * 0.5) return 1;
                if (rem < -deadPos * 0.5) return -1;
                if (velErrNext > deadVel) return 1;
                if (velErrNext < -deadVel) return -1;
                return 0;
            };

            // Exact 1-tick 2-disc + stadium-plane physics step (matches World::step + World::stepPhysics)
            const auto* stad = authWorld.stadium.get();
            auto stepTwoDiscs = [&](Vec2& mPos, Vec2& mVel, double maxDir, double mayDir,
                                    Vec2& oPos, Vec2& oVel, double oaxDir, double oayDir) {
                if (maxDir != 0.0 || mayDir != 0.0) {
                    mVel.x += maxDir * myAcc;
                    mVel.y += mayDir * myAcc;
                }
                if (oaxDir != 0.0 || oayDir != 0.0) {
                    oVel.x += oaxDir * oppAcc;
                    oVel.y += oayDir * oppAcc;
                }
                mPos.x += mVel.x;
                mPos.y += mVel.y;
                mVel.x = myDmp * (mVel.x + meD.gravity.x);
                mVel.y = myDmp * (mVel.y + meD.gravity.y);

                oPos.x += oVel.x;
                oPos.y += oVel.y;
                oVel.x = oppDmp * (oVel.x + targetOpp->gravity.x);
                oVel.y = oppDmp * (oVel.y + targetOpp->gravity.y);

                if (discsCanCollide) {
                    double ux = mPos.x - oPos.x;
                    double uy = mPos.y - oPos.y;
                    double distSq = ux * ux + uy * uy;
                    if (distSq > 1e-12 && distSq <= sumR * sumR) {
                        double dist = std::sqrt(distSq);
                        ux /= dist;
                        uy /= dist;
                        double overlap = sumR - dist;
                        double moveMe = overlap * massRatioMe;
                        mPos.x += ux * moveMe;
                        mPos.y += uy * moveMe;
                        double moveOpp = overlap - moveMe;
                        oPos.x -= ux * moveOpp;
                        oPos.y -= uy * moveOpp;

                        double relVel = ux * (mVel.x - oVel.x) + uy * (mVel.y - oVel.y);
                        if (relVel < 0.0) {
                            relVel *= bounceFactor;
                            double impMe = massRatioMe * relVel;
                            mVel.x -= ux * impMe;
                            mVel.y -= uy * impMe;
                            double impOpp = relVel - impMe;
                            oVel.x += ux * impOpp;
                            oVel.y += uy * impOpp;
                        }
                    }
                }

                if (stad) {
                    const auto& planes = stad->planes;
                    for (uint32_t pi : stad->collidablePlaneIndices) {
                        const auto& q = planes[pi];
                        if ((q.cMask & meD.cGroup) != 0 && (q.cGroup & meD.cMask) != 0) {
                            double s = q.dist - (q.normal.x * mPos.x + q.normal.y * mPos.y) + myR;
                            if (s > 0.0) {
                                mPos.x += q.normal.x * s;
                                mPos.y += q.normal.y * s;
                                double vd = mVel.x * q.normal.x + mVel.y * q.normal.y;
                                if (vd < 0.0) {
                                    vd *= (meD.bCoef * q.bCoef + 1.0);
                                    mVel.x -= vd * q.normal.x;
                                    mVel.y -= vd * q.normal.y;
                                }
                            }
                        }
                        if ((q.cMask & targetOpp->cGroup) != 0 && (q.cGroup & targetOpp->cMask) != 0) {
                            double s = q.dist - (q.normal.x * oPos.x + q.normal.y * oPos.y) + oppR;
                            if (s > 0.0) {
                                oPos.x += q.normal.x * s;
                                oPos.y += q.normal.y * s;
                                double vd = oVel.x * q.normal.x + oVel.y * q.normal.y;
                                if (vd < 0.0) {
                                    vd *= (targetOpp->bCoef * q.bCoef + 1.0);
                                    oVel.x -= vd * q.normal.x;
                                    oVel.y -= vd * q.normal.y;
                                }
                            }
                        }
                    }
                }
            };

            // 5. Build 2 opponent scenarios focused on aggressive bulldozing & 0ms mirroring:
            //    [0] Live authoritative op.input (dominant weight -> zero hesitation, instant pushback!)
            //    [1] Exposed-shoulder slip guard (subtle tie-breaker so they can't clip past our shoulder)
            double liveOax = 0.0, liveOay = 0.0;
            maskToAccelDir(oppIn, liveOax, liveOay);

            double latDiffNow = oppL - meL;
            int slipLatDir = 0;
            if (std::abs(latDiffNow) > 1.5) {
                slipLatDir = (latDiffNow > 0.0) ? 1 : -1;
            } else if (std::abs(oppLv) > 0.25) {
                slipLatDir = (oppLv > 0.0) ? 1 : -1;
            } else {
                slipLatDir = 0;
            }

            double slipOax = isVerticalLine ? (-blockNormal) : static_cast<double>(slipLatDir);
            double slipOay = isVerticalLine ? static_cast<double>(slipLatDir) : (-blockNormal);
            if (slipOax != 0.0 && slipOay != 0.0) {
                slipOax *= 0.7071067811865475;
                slipOay *= 0.7071067811865475;
            }

            // Ping-adaptive weights: heavily trust live op.input so we aggressively drive & shove them back
            double pingFactor = std::clamp(static_cast<double>(currentPingMs) / 90.0, 0.0, 1.0);
            double wLive = 0.88 - 0.10 * pingFactor; // 0.88 @ 0ms -> 0.78 @ 90ms+
            double wSlip = 1.0 - wLive;              // 0.12 @ 0ms -> 0.22 @ 90ms+

            // Evaluate a 16-tick collision rollout for first-tick action `m0` under opponent input `(oax, oay)`
            constexpr int kHorizon = 16;
            auto evalScenario = [&](uint32_t m0, double oax, double oay) -> double {
                Vec2 mPos = meD.pos, mVel = meD.speed;
                Vec2 oPos = targetOpp->pos, oVel = targetOpp->speed;
                double oBlockAcc = (isVerticalLine ? oax : oay) * oppAcc;
                double oLatAcc   = (isVerticalLine ? oay : oax) * oppAcc;
                double totalCost = 0.0;

                for (int t = 0; t < kHorizon; ++t) {
                    double maxDir = 0.0, mayDir = 0.0;
                    if (t == 0) {
                        maskToAccelDir(m0, maxDir, mayDir);
                    } else {
                        // Aggressive chest-glued bulldozer policy for rollout ticks 1..H-1
                        double smB  = isVerticalLine ? mPos.x : mPos.y;
                        double smBv = isVerticalLine ? mVel.x : mVel.y;
                        double smL  = isVerticalLine ? mPos.y : mPos.x;
                        double smLv = isVerticalLine ? mVel.y : mVel.x;

                        double soB  = isVerticalLine ? oPos.x : oPos.y;
                        double soBv = isVerticalLine ? oVel.x : oVel.y;
                        double soL  = isVerticalLine ? oPos.y : oPos.x;
                        double soLv = isVerticalLine ? oVel.y : oVel.x;

                        double sDepth = (soB - smB) * blockNormal;
                        double latErr = soL - smL;
                        double absLat = std::abs(latErr);

                        double targetL = soL + (sDepth < sumR * 0.55 ? soLv * 2.5 : 0.0);
                        int cmdL = relAxisCtrl(targetL - smL, (soLv + oLatAcc) - smLv, 1.4, myAcc * 0.40);

                        int cmdB = 0;
                        if (sDepth < sumR * 0.45) {
                            // Opponent actually slipped beside/past our hip: cut back in front of their nose!
                            double targetB = soB - blockNormal * (sumR + 4.0);
                            cmdB = relAxisCtrl(targetB - smB, (soBv + oBlockAcc) - smBv, 1.5, myAcc * 0.45);
                        } else {
                            // In front of them: ALWAYS drive aggressively into their chest (+blockNormal) to pin & shove back!
                            cmdB = (blockNormal > 0.0) ? 1 : -1;
                        }

                        // Only drop +blockNormal for +41% pure lateral snap when they are off-center laterally:
                        // - If they're pushing diagonally into our side shoulder (absLat > 3.2), snap pure-lateral first
                        //   so circular collision can't wedge them past us, then slam straight into their chest!
                        bool oppPushingB = (-soBv * blockNormal > 0.08) || (-oBlockAcc * blockNormal > 0.01);
                        bool oppPullingAwayLat = (latErr * (soLv - smLv) > -0.10) && (absLat > 4.0);
                        if (cmdB != 0 && cmdL != 0 && sDepth >= sumR * 0.48 &&
                            ((oppPushingB && absLat > 2.5) || absLat > 7.5 || oppPullingAwayLat)) {
                            cmdB = 0;
                        }

                        int mx = isVerticalLine ? cmdB : cmdL;
                        int my = isVerticalLine ? cmdL : cmdB;
                        maxDir = static_cast<double>(mx);
                        mayDir = static_cast<double>(my);
                        if (mx != 0 && my != 0) {
                            maxDir *= 0.7071067811865475;
                            mayDir *= 0.7071067811865475;
                        }
                    }

                    stepTwoDiscs(mPos, mVel, maxDir, mayDir, oPos, oVel, oax, oay);

                    double smB  = isVerticalLine ? mPos.x : mPos.y;
                    double smL  = isVerticalLine ? mPos.y : mPos.x;
                    double smLv = isVerticalLine ? mVel.y : mVel.x;
                    double soB  = isVerticalLine ? oPos.x : oPos.y;
                    double soBv = isVerticalLine ? oVel.x : oVel.y;
                    double soL  = isVerticalLine ? oPos.y : oPos.x;
                    double soLv = isVerticalLine ? oVel.y : oVel.x;

                    double sDepth   = (soB - smB) * blockNormal;
                    double pushBack = (soB - oppB) * blockNormal; // Positive = we shoved them backward!
                    double pen      = (barrierCoord + blockNormal * sumR - soB) * blockNormal;
                    double absLat   = std::abs(soL - smL);
                    double absLatV  = std::abs(soLv - smLv);
                    double oppBackVel = soBv * blockNormal; // Positive = opponent moving backward away from our side
                    double distNow  = std::hypot(oPos.x - mPos.x, oPos.y - mPos.y);
                    bool oppPushingNow = (-soBv * blockNormal > 0.08) || (-oBlockAcc * blockNormal > 0.01);

                    double tf = static_cast<double>(t + 1) / static_cast<double>(kHorizon);
                    double wT = 0.65 + 1.75 * tf;
                    double wPush = 0.35 + 2.15 * tf * tf; // Strongly reward sustained pushback at end of horizon!
                    double closeBoost = (sDepth < sumR + 24.0) ? 1.55 : 1.0;

                    // 1) PRIMARY OBJECTIVE: Physically shove the opponent backward (+blockNormal) & stop all forward progress!
                    totalCost -= wPush * pushBack * 135.0;
                    totalCost -= wPush * oppBackVel * 75.0;
                    if (pen > 0.0) {
                        totalCost += wPush * (pen * 110.0 + pen * pen * 5.0);
                    }
                    // 2) Slip-past prevention: never let them get past our hip!
                    if (sDepth < sumR * 0.50) {
                        double slip = sumR * 0.50 - sDepth;
                        totalCost += wT * (slip * 180.0 + slip * slip * 9.0);
                    }
                    // 3) Conditional Anti-Wedge: ONLY when opponent is actively charging into our off-center shoulder,
                    //    finish squaring up laterally first so they can't slide off our edge!
                    if (oppPushingNow && distNow <= sumR + 1.2 && absLat > 2.4) {
                        double wedge = absLat - 2.4;
                        totalCost += wT * (wedge * 130.0 + wedge * wedge * 8.0);
                    }
                    // 4) Stay glued dead-center to their chest laterally so they can't wiggle or slide off our nose!
                    totalCost += wT * closeBoost * (absLat * 44.0 + absLat * absLat * 1.65);
                    totalCost += wT * closeBoost * (absLatV * 54.0 + absLatV * absLatV * 7.0);
                    // 5) Close gap aggressively into solid physical contact (zero breathing room!)
                    double depthGap = std::max(0.0, sDepth - (sumR - 2.0));
                    totalCost += wT * (depthGap * 26.0);
                }
                return totalCost;
            };

            // 6. Exhaustively evaluate all 9 candidate movement masks on Tick 0
            static constexpr uint32_t kMoveMasks[9] = {0u, 1u, 2u, 4u, 8u, 5u, 9u, 6u, 10u};
            uint32_t bestMask = 0u;
            double bestCost = 1e18;
            for (uint32_t m0 : kMoveMasks) {
                double c = wLive * evalScenario(m0, liveOax, liveOay)
                         + wSlip * evalScenario(m0, slipOax, slipOay);
                if (m0 == playerBlockLastMask) {
                    c -= 1.5; // Subtle anti-jitter tie-breaker
                }
                if (c < bestCost) {
                    bestCost = c;
                    bestMask = m0;
                }
            }

            playerBlockLastMask = bestMask;
            outMask = (outMask & ~15u) | bestMask;
        } else {
            isPlayerBlocking = false;
            playerBlockOppId = 0;
            playerBlockSide = -1;
            playerBlockLastMask = 0;
        }
    } else {
        isPlayerBlocking = false;
        playerBlockOppId = 0;
        playerBlockSide = -1;
        playerBlockLastMask = 0;
    }

    // Precision Horizontal / Vertical Axis Align while holding [Y] (movement-only, throw-in & line-shot helper):
    // Picks the closest cardinal side of the ball (Left/Right for horizontal aim, Top/Bottom for vertical aim),
    // biases the aim slightly inward (~3 deg) toward the field so throw-ins stay in bounds, and presses into
    // the ball (no collision avoidance) so you slide cleanly around a frozen throw-in ball into kick position!
    if (holdingAxisAlignKey && !isOrbitingBall && !isAutoShaking &&
        myPl && myPl->discIndex >= 0 && myPl->discIndex < (int)authWorld.discs.size() && !authWorld.discs.empty()) {
        const Disc& meD = authWorld.discs[myPl->discIndex];
        const Disc& bD = authWorld.discs[0];
        double vx = meD.pos.x - bD.pos.x;
        double vy = meD.pos.y - bD.pos.y;

        if (axisAlignSide < 0) {
            if (std::abs(vx) >= std::abs(vy)) {
                axisAlignSide = (vx >= 0.0) ? 1 : 0; // 1: Right (+X, shoots Left), 0: Left (-X, shoots Right)
            } else {
                axisAlignSide = (vy >= 0.0) ? 3 : 2; // 3: Bottom (+Y, shoots Up), 2: Top (-Y, shoots Down)
            }
        }
        isAxisAligning = true;

        const auto& pp = authWorld.stadium ? authWorld.stadium->playerPhysics : PlayerPhysics{};
        double pAcc  = ((outMask & 16u) && myPl->isKicking && pp.kickingAcceleration > 0.001)
                     ? pp.kickingAcceleration
                     : ((pp.acceleration > 0.001) ? pp.acceleration : 0.1);
        double pDamp = (pp.damping > 0.5 && pp.damping < 1.0) ? pp.damping : 0.96;
        double coastFactor = pDamp / std::max(1e-4, 1.0 - pDamp);

        double btx = bD.pos.x + bD.speed.x * 2.5;
        double bty = bD.pos.y + bD.speed.y * 2.5;

        double sumR = bD.radius + meD.radius;
        // Push slightly into the ball (sumR - 0.8) so we stay pressed flush against a frozen throw-in ball
        double targetDist = sumR - 0.8;

        bool isHoriz = (axisAlignSide == 0 || axisAlignSide == 1);
        // Bias player position slightly toward the outside of the pitch so the shot vector (player -> ball)
        // points slightly INWARD (~0.5 deg) into the field instead of out of bounds!
        double inwardBias = sumR * 0.00873; // tan(0.5 deg)
        double outsideSign = 0.0; // Direction from ball toward outside edge along the aim axis
        double tx = btx, ty = bty;
        if (isHoriz) {
            tx = (axisAlignSide == 0) ? (btx - targetDist) : (btx + targetDist);
            if (bty < -10.0)      outsideSign = -1.0; // Ball near top sideline -> stand slightly above -> shoots slightly down (in-field)
            else if (bty > 10.0)  outsideSign =  1.0; // Ball near bottom sideline -> stand slightly below -> shoots slightly up (in-field)
            ty = bty + outsideSign * inwardBias;
        } else {
            ty = (axisAlignSide == 2) ? (bty - targetDist) : (bty + targetDist);
            if (btx < -10.0)      outsideSign = -1.0; // Ball near left endline -> stand slightly left -> shoots slightly right (in-field)
            else if (btx > 10.0)  outsideSign =  1.0; // Ball near right endline -> stand slightly right -> shoots slightly left (in-field)
            tx = btx + outsideSign * inwardBias;
        }

        static constexpr uint32_t kMasks[9] = { 0u, 1u, 2u, 4u, 8u, 5u, 9u, 6u, 10u };
        auto maskToInput = [](uint32_t m, double& ix, double& iy) {
            ix = ((m & 8u) ? 1.0 : 0.0) - ((m & 4u) ? 1.0 : 0.0);
            iy = ((m & 2u) ? 1.0 : 0.0) - ((m & 1u) ? 1.0 : 0.0);
            if (ix != 0.0 && iy != 0.0) {
                ix *= 0.7071067811865475;
                iy *= 0.7071067811865475;
            }
        };

        uint32_t bestMask = 0u;
        double bestCost = 1e18;

        for (uint32_t m0 : kMasks) {
            double ix0, iy0;
            maskToInput(m0, ix0, iy0);
            double v1x = meD.speed.x + ix0 * pAcc;
            double v1y = meD.speed.y + iy0 * pAcc;
            double p1x = meD.pos.x + v1x;
            double p1y = meD.pos.y + v1y;
            v1x = pDamp * (v1x + meD.gravity.x);
            v1y = pDamp * (v1y + meD.gravity.y);

            double curAimErr = isHoriz ? std::abs(p1y - ty) : std::abs(p1x - tx);

            for (uint32_t m1 : kMasks) {
                double ix1, iy1;
                maskToInput(m1, ix1, iy1);
                double v2x = v1x + ix1 * pAcc;
                double v2y = v1y + iy1 * pAcc;
                double p2x = p1x + v2x;
                double p2y = p1y + v2y;
                v2x = pDamp * (v2x + meD.gravity.x);
                v2y = pDamp * (v2y + meD.gravity.y);

                // Exact asymptotic resting position if coasting after tick 2
                double restX = p2x + v2x * coastFactor;
                double restY = p2y + v2y * coastFactor;

                double aimDiff = isHoriz ? (restY - ty) : (restX - tx);
                double aimErr  = std::abs(aimDiff);
                double distErr = isHoriz ? std::abs(restX - tx) : std::abs(restY - ty);

                // Heavily penalize drifting to the out-of-bounds side (pointing away from the field)
                double outOfBoundsPen = 0.0;
                if (outsideSign != 0.0) {
                    double relBall = isHoriz ? (restY - bty) : (restX - btx);
                    if (relBall * outsideSign < 0.05) {
                        outOfBoundsPen = (0.05 - relBall * outsideSign) * 55.0;
                    }
                }

                double cost = aimErr * 20.0 + distErr * 5.0 + curAimErr * 1.2 + outOfBoundsPen;
                if (m0 == 0u) cost -= 0.04;
                if (m1 == 0u) cost -= 0.02;

                if (cost < bestCost) {
                    bestCost = cost;
                    bestMask = m0;
                }
            }
        }

        outMask = (outMask & ~15u) | bestMask;
    } else {
        isAxisAligning = false;
        axisAlignSide = -1;
    }

    // Universal Set-Piece Assistant [G] (Corner, Goal Kick, Throw-In, Free Kick):
    // Supports: Mode 0 = Shoot/Clear (Curve), Mode 1 = Shoot (Direct), Mode 2 = Pass Specific Teammate (Curved or Direct)
    // Stage 1: Approach & press flush against the frozen ball at the optimal hold angle
    // Stage 2: Hold contact for 1.4s (84 ticks) on Corners/FreeKicks/GoalKicks (0 ticks on Throw-Ins)
    // Stage 3: Execute flush curl (or precision direct alignment) and fire at the exact compensated release angle!
    if (autoCornerStage > 0 &&
        myPl && myPl->discIndex >= 0 && myPl->discIndex < (int)authWorld.discs.size() && !authWorld.discs.empty()) {
        const Disc& meD = authWorld.discs[myPl->discIndex];
        const Disc& bD = authWorld.discs[0];
        double ballSpd = std::hypot(bD.speed.x, bD.speed.y);

        if (isNewTick) autoCornerTicks++;
        if (autoCornerTicks > 340 || ballSpd > 2.2) {
            cancelAutoCorner();
        } else {
            const auto& pp = authWorld.stadium ? authWorld.stadium->playerPhysics : PlayerPhysics{};
            double pAcc  = (pp.acceleration > 0.001) ? pp.acceleration : 0.104;
            double pDamp = (pp.damping > 0.5 && pp.damping < 1.0) ? pp.damping : 0.965;
            double sumR  = bD.radius + meD.radius;
            double gx    = static_cast<double>(autoCornerGoalSignX);
            double cy    = static_cast<double>(autoCornerSideSignY);

            double rx = meD.pos.x - bD.pos.x;
            double ry = meD.pos.y - bD.pos.y;
            double dist = std::hypot(rx, ry);
            double gap = dist - sumR;

            static constexpr uint32_t kDirs[8] = { 1u, 2u, 4u, 8u, 5u, 9u, 6u, 10u };
            auto maskToIn = [](uint32_t m, double& ix, double& iy) {
                ix = ((m & 8u) ? 1.0 : 0.0) - ((m & 4u) ? 1.0 : 0.0);
                iy = ((m & 2u) ? 1.0 : 0.0) - ((m & 1u) ? 1.0 : 0.0);
                if (ix != 0.0 && iy != 0.0) { ix *= 0.7071067811865475; iy *= 0.7071067811865475; }
            };

            // Determine live target point (opponent goal open corner, clearance point, or chosen teammate)
            double bgW = (authWorld.stadium && authWorld.stadium->bgWidth > 100.0) ? authWorld.stadium->bgWidth : 1150.0;
            double attackDirX = (myPl->team == 2) ? -1.0 : 1.0;
            Vec2 targetPt(attackDirX * bgW, 0.0);
            bool hasTeammateTarget = false;

            if (autoCornerMode == 2) {
                // Specific teammate pass (or auto-best if targetId == 0)
                const Player* tm = (autoCornerTargetId != 0) ? authWorld.getPlayer(autoCornerTargetId) : nullptr;
                if (tm && tm->team == myPl->team && tm->discIndex >= 0 && tm->discIndex < (int)authWorld.discs.size()) {
                    const Disc& tmD = authWorld.discs[tm->discIndex];
                    targetPt = Vec2(tmD.pos.x + tmD.speed.x * 12.0, tmD.pos.y + tmD.speed.y * 12.0);
                    hasTeammateTarget = true;
                } else {
                    auto ranked = getRankedSetPieceTeammates(authWorld, myPlayerId, myPl->team, activeSetPieceType);
                    if (!ranked.empty()) {
                        targetPt = ranked[0].predPos;
                        hasTeammateTarget = true;
                    }
                }
            } else {
                // Shoot / Clear: pick the open corner of opponent's goal away from the nearest enemy GK!
                double goalX = attackDirX * bgW;
                double gMinY = -105.0, gMaxY = 105.0;
                if (authWorld.stadium && !authWorld.stadium->goals.empty()) {
                    for (const auto& g : authWorld.stadium->goals) {
                        if (g.team != 0 && g.team != myPl->team) {
                            goalX = (g.p0.x + g.p1.x) * 0.5;
                            gMinY = std::min(g.p0.y, g.p1.y) + 26.0;
                            gMaxY = std::max(g.p0.y, g.p1.y) - 26.0;
                            break;
                        }
                    }
                }
                double gkY = 0.0;
                double bestGkDist = 1e9;
                for (const auto& op : authWorld.players) {
                    if (op.team == 0 || op.team == myPl->team) continue;
                    if (op.discIndex < 0 || op.discIndex >= (int)authWorld.discs.size()) continue;
                    const Disc& opD = authWorld.discs[op.discIndex];
                    double dG = std::hypot(opD.pos.x - goalX, opD.pos.y);
                    if (dG < bestGkDist) { bestGkDist = dG; gkY = opD.pos.y; }
                }
                double aimY = (bestGkDist < 280.0) ? ((gkY >= 0.0) ? gMinY : gMaxY) : 0.0;
                targetPt = Vec2(goalX, aimY);
            }

            bool isCornerScore = (activeSetPieceType == SetPieceType::Corner && autoCornerMode == 0);
            bool useCurve = isCornerScore || (autoCornerMode == 0) || (autoCornerMode == 2 && autoCornerUseCurve);
            int reqChargeTicks = (activeSetPieceType == SetPieceType::ThrowIn || (smartGkEnabled && !rsRoomDetected)) ? 0 : 84; // 1.4s on RS set pieces, 0 on throw-ins/non-RS

            double tdx = targetPt.x - bD.pos.x;
            double tdy = targetPt.y - bD.pos.y;
            double tDist = std::max(1.0, std::hypot(tdx, tdy));
            double baseAngle = std::atan2(tdy, tdx);

            // Spin sign: on corners curve toward goal line (gx * cy); elsewhere curve around the nearest blocker/GK
            double spinSign = (activeSetPieceType == SetPieceType::Corner)
                ? (gx * cy)
                : static_cast<double>(autoCornerSpinSign != 0 ? autoCornerSpinSign : 1);

            // Compute ideal flush hold spot (behind ball for direct; ~42 deg before release along -spinSign for curve)
            double holdR = sumR - 1.8;
            double hx = bD.pos.x, hy = bD.pos.y;
            if (isCornerScore) {
                hx = bD.pos.x + gx * (holdR * 0.74);
                hy = bD.pos.y + cy * (holdR * 0.67);
            } else if (useCurve) {
                // Launch vector is rotated by -spinSign * ~0.16; player radial vector is opposite (+pi),
                // and hold spot is ~0.72 rad (~41 deg) before release along -spinSign!
                double holdAngle = baseAngle + 3.141592653589793 - spinSign * 0.85;
                hx = bD.pos.x + std::cos(holdAngle) * holdR;
                hy = bD.pos.y + std::sin(holdAngle) * holdR;
            } else {
                // Direct shot/pass: hold flush directly opposite the target vector!
                double holdAngle = baseAngle + 3.141592653589793;
                hx = bD.pos.x + std::cos(holdAngle) * holdR;
                hy = bD.pos.y + std::sin(holdAngle) * holdR;
            }

            if (autoCornerStage == 1) {
                double dH = std::hypot(meD.pos.x - hx, meD.pos.y - hy);
                if (gap <= 1.8 && dH <= 11.0) {
                    autoCornerStage = (reqChargeTicks > 0) ? 2 : 3;
                    autoCornerChargeTicks = 0;
                } else {
                    double coastFactor = pDamp / std::max(1e-4, 1.0 - pDamp);
                    uint32_t bestM = 0u;
                    double bestCost = 1e18;
                    for (uint32_t m : kDirs) {
                        double ix, iy;
                        maskToIn(m, ix, iy);
                        double nvx = meD.speed.x + ix * pAcc;
                        double nvy = meD.speed.y + iy * pAcc;
                        double npx = meD.pos.x + nvx;
                        double npy = meD.pos.y + nvy;
                        nvx = pDamp * (nvx + meD.gravity.x);
                        nvy = pDamp * (nvy + meD.gravity.y);
                        double restX = npx + nvx * coastFactor * 0.35;
                        double restY = npy + nvy * coastFactor * 0.35;
                        double cost = std::hypot(restX - hx, restY - hy);
                        if (cost < bestCost) { bestCost = cost; bestM = m; }
                    }
                    outMask = (outMask & ~15u) | bestM;
                    outMask &= ~16u;
                    return outMask;
                }
            }

            if (autoCornerStage == 2) {
                // Stage 2: Hold contact on the ball for 1.4s (84 ticks) to charge full power
                if (isNewTick) {
                    if (gap <= 2.2) autoCornerChargeTicks++;
                    else autoCornerChargeTicks = 0;
                }
                if (autoCornerChargeTicks >= reqChargeTicks) {
                    autoCornerStage = 3;
                } else {
                    uint32_t bestM = 0u;
                    double bestCost = 1e18;
                    for (uint32_t m : kDirs) {
                        double ix, iy;
                        maskToIn(m, ix, iy);
                        double npx = meD.pos.x + meD.speed.x + ix * pAcc;
                        double npy = meD.pos.y + meD.speed.y + iy * pAcc;
                        double cost = std::hypot(npx - hx, npy - hy);
                        if (cost < bestCost) { bestCost = cost; bestM = m; }
                    }
                    outMask = (outMask & ~15u) | bestM;
                    outMask &= ~16u;
                    return outMask;
                }
            }

            if (autoCornerStage == 3 && dist > 1e-4) {
                double ux = rx / dist;
                double uy = ry / dist;
                bool inKickRange = (gap < 3.6);
                bool readyToKick = (myPl->kickCooldown <= 0 && myPl->kickRateCounter >= 0);

                if (!useCurve) {
                    // Direct precision shot / throw-in pass: align flush along opposite of target vector and fire!
                    double lx = tdx / tDist;
                    double ly = tdy / tDist;
                    double alignDot = (-ux) * lx + (-uy) * ly;
                    if (inKickRange && readyToKick && (alignDot >= 0.996 || (autoCornerTicks > 180 && alignDot >= 0.97))) {
                        if ((lastSentMask & 16u) != 0 && !myPl->isKicking) {
                            forcedReleaseTick = simTick;
                            outMask &= ~16u;
                            return outMask;
                        }
                        outMask |= 16u;
                        activeKickPulseTick = simTick;
                        suppressLocalKickHalo = false;
                        kickJustPulsed = true;
                        fakeShotCooldownRemainingTicks = std::max(fakeShotCooldownRemainingTicks, 10);
                        cancelAutoCorner();
                        return outMask;
                    }
                    uint32_t bestM = 0u;
                    double bestCost = 1e18;
                    for (uint32_t m : kDirs) {
                        double ix, iy;
                        maskToIn(m, ix, iy);
                        double npx = meD.pos.x + meD.speed.x + ix * pAcc;
                        double npy = meD.pos.y + meD.speed.y + iy * pAcc;
                        double cost = std::hypot(npx - hx, npy - hy);
                        if (cost < bestCost) { bestCost = cost; bestM = m; }
                    }
                    outMask = (outMask & ~15u) | bestM;
                    outMask &= ~16u;
                    return outMask;
                }

                // Curved Shoot / Curved Pass: flush whip along +spinSign and release at curve-compensated angle!
                double tx = -spinSign * uy;
                double ty =  spinSign * ux;
                double tangSpeed = meD.speed.x * tx + meD.speed.y * ty;
                bool atReleaseAngle = false;
                bool hasGoodSpin = (tangSpeed >= 0.75 || autoCornerTicks >= 240);

                if (isCornerScore) {
                    double sinTheta = ux * gx;
                    double cosTheta = uy * cy;
                    double targetSinTheta = std::clamp(0.155 + 0.025 * std::max(0.0, tangSpeed), 0.180, 0.205);
                    atReleaseAngle = (cosTheta > 0.96 && sinTheta <= targetSinTheta && sinTheta >= 0.155);
                } else {
                    // Curve-compensated launch angle for Free Kicks, Goal Kicks, and Curved Teammate Passes!
                    double curveRad = std::clamp(0.055 * std::max(0.0, tangSpeed) * (tDist / 520.0), 0.05, 0.28);
                    double launchAngle = baseAngle - spinSign * curveRad;
                    double lx = std::cos(launchAngle);
                    double ly = std::sin(launchAngle);
                    double alignDot = (-ux) * lx + (-uy) * ly;
                    atReleaseAngle = (alignDot >= 0.985) || (alignDot >= 0.95 && autoCornerTicks >= 200);
                }

                if (inKickRange && readyToKick && atReleaseAngle && hasGoodSpin) {
                    if ((lastSentMask & 16u) != 0 && !myPl->isKicking) {
                        forcedReleaseTick = simTick;
                        outMask &= ~16u;
                        return outMask;
                    }
                    outMask |= 16u;
                    activeKickPulseTick = simTick;
                    suppressLocalKickHalo = false;
                    kickJustPulsed = true;
                    fakeShotCooldownRemainingTicks = std::max(fakeShotCooldownRemainingTicks, 10);
                    cancelAutoCorner();
                    return outMask;
                }

                // Press INTO the frozen ball (targetR = sumR - 1.5) while maximizing tangential curl speed
                double targetR = sumR - 1.5;
                uint32_t bestM = 0u;
                double bestScore = -1e18;
                for (uint32_t m : kDirs) {
                    double ix, iy;
                    maskToIn(m, ix, iy);
                    double nvx = meD.speed.x + ix * pAcc;
                    double nvy = meD.speed.y + iy * pAcc;
                    double npx = meD.pos.x + nvx;
                    double npy = meD.pos.y + nvy;
                    double nDist = std::hypot(npx - bD.pos.x, npy - bD.pos.y);

                    double tangVel = nvx * tx + nvy * ty;
                    double radErr = std::abs(nDist - targetR);
                    double liftPen = (nDist > sumR + 0.8) ? ((nDist - (sumR + 0.8)) * 90.0) : 0.0;
                    double score = tangVel * 12.0 - radErr * 6.0 - liftPen;
                    if (score > bestScore) { bestScore = score; bestM = m; }
                }

                outMask = (outMask & ~15u) | bestM;
                outMask &= ~16u;
                return outMask;
            }
        }
    }

    // Slow movement modulation while holding 'M':
    // Modulates movement direction bits (1, 2, 4, 8) based on slowSpeedPercent (10%..90%).
    // Modulate movement speed if holding slow walk key
    // Uses high-frequency fractional rate modulation (Bresenham dither)
    // so active ticks are interleaved evenly across every single tick,
    // completely eliminating stutter and maintaining silky smooth velocity
    if (holdingSlowKey && (outMask & 15u) != 0) {
        if (isNewTick) {
            slowAccumulator += std::clamp(slowSpeedPercent, 10, 90);
            if (slowAccumulator >= 100) {
                slowAccumulator -= 100;
                lastSlowMoveAllowed = true;
            } else {
                lastSlowMoveAllowed = false;
            }
        }
        if (!lastSlowMoveAllowed) {
            outMask &= ~15u; // Glide tick: clear direction so velocity dampens smoothly
        }
    } else {
        if (isNewTick) {
            slowAccumulator = 0;
            lastSlowMoveAllowed = true;
        }
    }

    // First-Touch / Trap Cushion (1-Tick Recoil Absorb):
    // When a fast pass or clearance is about to collide with our player disc on the very next 0ms tick (t = 1)
    // 0b. First-Touch / Velvet Trap Cushion (Upgraded 18-Tick Predictive Momentum-Match Trap!)
    // Detects incoming passes up to 18 ticks (~300ms) ahead, builds strong retreat velocity WITH the ball
    // while staying strictly in its path, and directly minimizes exact post-collision bounce speed so the
    // ball dies softly right at your feet instead of ricocheting off!
    if (firstTouchCushionEnabled && !isOrbitingBall && !isAutoShaking && !isAxisAligning && !isAutoCornerActive() &&
        (manualKeyMask & 16u) == 0 && !holdingRealShotKey &&
        myPl && myPl->discIndex >= 0 && myPl->discIndex < (int)authWorld.discs.size() && !authWorld.discs.empty()) {
        const Disc& meD = authWorld.discs[myPl->discIndex];
        const Disc& bD = authWorld.discs[0];
        double bSpeed = std::hypot(bD.speed.x, bD.speed.y);
        double dx0 = bD.pos.x - meD.pos.x;
        double dy0 = bD.pos.y - meD.pos.y;
        double dist0 = std::hypot(dx0, dy0);
        double minDist = bD.radius + meD.radius;
        double gap0 = dist0 - minDist;

        if (bSpeed >= 1.5 && dist0 > 1e-4 && gap0 > 0.02 && gap0 <= bSpeed * 18.0 + 18.0) {
            double nx = dx0 / dist0; // Unit normal from player to ball
            double ny = dy0 / dist0;
            double closingSpeed = -((bD.speed.x - meD.speed.x) * nx + (bD.speed.y - meD.speed.y) * ny);
            if (closingSpeed >= 1.30) {
                const auto& pp = authWorld.stadium ? authWorld.stadium->playerPhysics : PlayerPhysics{};
                double pAcc  = (pp.acceleration > 0.001) ? pp.acceleration : 0.1;
                double pDamp = (pp.damping > 0.5 && pp.damping < 1.0) ? pp.damping : 0.96;
                double bDamp = (bD.damping > 0.5 && bD.damping < 1.0) ? bD.damping : 0.99;

                uint32_t curDir = outMask & 15u;
                double cix = ((curDir & 8u) ? 1.0 : 0.0) - ((curDir & 4u) ? 1.0 : 0.0);
                double ciy = ((curDir & 2u) ? 1.0 : 0.0) - ((curDir & 1u) ? 1.0 : 0.0);
                if (cix != 0.0 && ciy != 0.0) { cix *= 0.7071067811865475; ciy *= 0.7071067811865475; }

                // Predict if the ball is genuinely heading into us within 1..18 ticks under current input
                int maxLeadTicks = (closingSpeed >= 5.0) ? 18 : ((closingSpeed >= 3.2) ? 14 : 10);
                Vec2 bp = bD.pos, bv = bD.speed;
                Vec2 mp = meD.pos, mv = meD.speed;
                int impactTick = -1;
                for (int t = 1; t <= maxLeadTicks; ++t) {
                    mv.x += cix * pAcc; mv.y += ciy * pAcc;
                    mp.x += mv.x; mp.y += mv.y;
                    mv.x = pDamp * (mv.x + meD.gravity.x);
                    mv.y = pDamp * (mv.y + meD.gravity.y);

                    bp.x += bv.x; bp.y += bv.y;
                    bv.x = bDamp * (bv.x + bD.gravity.x);
                    bv.y = bDamp * (bv.y + bD.gravity.y);

                    double dd = std::hypot(bp.x - mp.x, bp.y - mp.y);
                    if (dd - minDist <= 0.65) {
                        impactTick = t;
                        break;
                    }
                }

                if (impactTick >= 1 && impactTick <= maxLeadTicks) {
                    // Evaluate all 9 movement masks by simulating the EXACT HaxBall collision
                    // and minimizing post-impact ball speed & relative rebound!
                    static constexpr uint32_t kDirs[9] = { 0u, 1u, 2u, 4u, 8u, 5u, 9u, 6u, 10u };
                    uint32_t bestCushionDir = curDir;
                    double bestCost = 1e18;
                    double massSum = bD.invMass + meD.invMass;
                    double massRatio = (massSum > 1e-6) ? (bD.invMass / massSum) : 0.75;
                    double rest = bD.bCoef * meD.bCoef + 1.0;

                    for (uint32_t dMask : kDirs) {
                        double ix = ((dMask & 8u) ? 1.0 : 0.0) - ((dMask & 4u) ? 1.0 : 0.0);
                        double iy = ((dMask & 2u) ? 1.0 : 0.0) - ((dMask & 1u) ? 1.0 : 0.0);
                        if (ix != 0.0 && iy != 0.0) { ix *= 0.7071067811865475; iy *= 0.7071067811865475; }

                        Vec2 tbp = bD.pos, tbv = bD.speed;
                        Vec2 tmp = meD.pos, tmv = meD.speed;
                        bool hit = false;
                        double postBallSpd = 1e9;
                        double postRelSpd = 1e9;

                        for (int t = 1; t <= impactTick + 8; ++t) {
                            tmv.x += ix * pAcc; tmv.y += iy * pAcc;
                            tmp.x += tmv.x; tmp.y += tmv.y;
                            tmv.x = pDamp * (tmv.x + meD.gravity.x);
                            tmv.y = pDamp * (tmv.y + meD.gravity.y);

                            tbp.x += tbv.x; tbp.y += tbv.y;
                            tbv.x = bDamp * (tbv.x + bD.gravity.x);
                            tbv.y = bDamp * (tbv.y + bD.gravity.y);

                            double ddx = tbp.x - tmp.x, ddy = tbp.y - tmp.y;
                            double d = std::hypot(ddx, ddy);
                            if (d <= minDist + 0.35 && d > 1e-5) {
                                double cnx = ddx / d, cny = ddy / d;
                                double rv = cnx * (tbv.x - tmv.x) + cny * (tbv.y - tmv.y);
                                Vec2 bAfter = tbv;
                                Vec2 mAfter = tmv;
                                if (rv < 0.0) {
                                    double imp = rv * rest;
                                    bAfter.x -= cnx * (massRatio * imp);
                                    bAfter.y -= cny * (massRatio * imp);
                                    mAfter.x += cnx * ((1.0 - massRatio) * imp);
                                    mAfter.y += cny * ((1.0 - massRatio) * imp);
                                }
                                postBallSpd = std::hypot(bAfter.x, bAfter.y);
                                postRelSpd  = std::hypot(bAfter.x - mAfter.x, bAfter.y - mAfter.y);
                                hit = true;
                                break;
                            }
                        }

                        if (hit) {
                            // Minimize BOTH ball speed after trap AND relative speed between ball & player!
                            double cost = postRelSpd * 2.2 + postBallSpd * 1.0;
                            if (cost < bestCost) {
                                bestCost = cost;
                                bestCushionDir = dMask;
                            }
                        }
                    }
                    outMask = (outMask & ~15u) | bestCushionDir;
                }
            }
        }
    }

    // Decrement cooldown timers strictly once per server tick
    if (isNewTick) {
        if (fakeShotCooldownRemainingTicks > 0) {
            fakeShotCooldownRemainingTicks--;
        }
        if (kickCooldownWaitTicks > 0) {
            kickCooldownWaitTicks--;
        }
    }

    // 1. Hold 'N' for Real Shot: repeated shooting everywhere, even on the ball!
    if (realShotEnabled && holdingRealShotKey) {
        isRealShooting = true;
        if (isNewTick) {
            realShotCadenceCounter++;
        }
        // If set to 0ms: instantaneous every-other-tick max frequency pulse (press tick 1, release tick 2, press tick 3)
        // If > 0ms: wait calculated cadence interval
        if (realShotIntervalMs <= 0) {
            if ((realShotCadenceCounter & 1) == 1) {
                outMask |= 16u;  // Press kick (tick t)
            } else {
                outMask &= ~16u; // Release kick (tick t+1) so Haxball registers another kick on tick t+2!
            }
        } else {
            int cadenceTicks = std::max(2, static_cast<int>(std::round(std::clamp(realShotIntervalMs, 0, 1000) / 16.6667)));
            if ((realShotCadenceCounter % cadenceTicks) == 1) {
                outMask |= 16u;  // Press kick
            } else {
                outMask &= ~16u; // Release kick so next cycle triggers a fresh kick
            }
        }
        return outMask;
    } else {
        isRealShooting = false;
        if (isNewTick) realShotCadenceCounter = 0;
    }

    // 2. Evaluate 0ms Real Server World (authW)
    const World& authW = (realWorld && realWorld->hasMatch && !realWorld->discs.empty()) ? *realWorld : renderWorld;
    const Player* realMe = authW.getPlayer(myPlayerId);

    // 2. Real Soccer Slide & Sprint Macros (relying directly on server websocket headlessAvatar!)
    if (rsHelperEnabled && (rsMacroSlideTriggered || rsMacroSprintTriggered || rsDoubleSlideStage > 0)) {
        if (isNewTick && (rsMacroSlideTriggered || rsMacroSprintTriggered)) rsMacroElapsedTicks++;
        std::string currentAv = (realMe && realMe->headlessAvatar.has_value()) ? *realMe->headlessAvatar : "";

        // Helper: 8-way directional mask to steer player toward a target world position
        auto steerMaskToward = [](const Vec2& fromPos, const Vec2& toPos) -> uint32_t {
            double dx = toPos.x - fromPos.x;
            double dy = toPos.y - fromPos.y;
            if (dx * dx + dy * dy < 4.0) return 0u;
            double ang = std::atan2(dy, dx); // -pi .. +pi
            // Quantize into 8 octants (45 deg each)
            int oct = static_cast<int>(std::floor((ang + M_PI / 8.0) / (M_PI / 4.0)));
            oct = ((oct % 8) + 8) % 8;
            static constexpr uint32_t kOctMasks[8] = {
                8u,       // 0: East (+X)
                8u | 2u,  // 1: South-East (+X, +Y)
                2u,       // 2: South (+Y)
                4u | 2u,  // 3: South-West (-X, +Y)
                4u,       // 4: West (-X)
                4u | 1u,  // 5: North-West (-X, -Y)
                1u,       // 6: North (-Y)
                8u | 1u   // 7: North-East (+X, -Y)
            };
            return kOctMasks[oct];
        };

        // Compute live distance & closing speed to ball
        bool hasBallInfo = (realMe && realMe->discIndex >= 0 && realMe->discIndex < (int)authW.discs.size() && !authW.discs.empty());
        double ballGap = 1e9;
        double closingSpeed = 0.0;
        Vec2 pPos{0.0, 0.0}, pVel{0.0, 0.0}, bPos{0.0, 0.0}, bVel{0.0, 0.0};
        if (hasBallInfo) {
            const Disc& pD = authW.discs[realMe->discIndex];
            const Disc& bD = authW.discs[0];
            pPos = pD.pos; pVel = pD.speed;
            bPos = bD.pos; bVel = bD.speed;
            double dx = bPos.x - pPos.x;
            double dy = bPos.y - pPos.y;
            double dist = std::hypot(dx, dy);
            ballGap = dist - (bD.radius + pD.radius);
            if (dist > 1e-6) {
                double ux = dx / dist, uy = dy / dist;
                closingSpeed = (pVel.x - bVel.x) * ux + (pVel.y - bVel.y) * uy;
            }
        }

        // Smart Armed Double Slide [C] / Sprint -> Slide [V] State Machine
        if (rsDoubleSlideStage > 0) {
            if (rsDoubleSlideStage == 1) {
                // Stage 1: ARMED — player moves freely toward the ball; auto-start Kick charge at the exact approach window
                if (isNewTick) rsDoubleSlideArmTicks++;
                if (rsDoubleSlideArmTicks >= 300) { // 5s safety disarm
                    rsDoubleSlideStage = 0;
                    rsDoubleSlideArmTicks = 0;
                    rsSlideChainRemaining = 0;
                } else if (hasBallInfo && ballGap > 5.0) {
                    // Estimate ticks until contact using closing speed
                    double effClose = (closingSpeed > 0.35) ? std::max(closingSpeed, 1.8) : 0.0;
                    double ttc = (effClose > 0.1) ? (ballGap / effClose) : 999.0;
                    // Sprint needs ~61t to arm ⚡/💨; Slide needs ~22t to arm 👟.
                    double ttcThresh = rsComboSprintToSlide ? 72.0 : 34.0;
                    double gapThresh = rsComboSprintToSlide ? 145.0 : 72.0;
                    if ((ttc <= ttcThresh && closingSpeed > 0.35) || (ballGap <= gapThresh && closingSpeed > 0.15)) {
                        rsDoubleSlideStage = 2;
                        rsMacroSlideTriggered = true;
                        rsMacroElapsedTicks = 0;
                        outMask |= 16u;
                        return outMask;
                    }
                }
                // Stay unobtrusive while armed in Stage 1 (let normal manual movement/controls run)
            } else if (rsDoubleSlideStage == 2) {
                // Stage 2: PRE-TOUCH CHARGE — hold Kick while approaching, release RIGHT before touching the ball!
                bool chargeReady = rsComboSprintToSlide
                    ? (currentAv == "⚡" || currentAv == "💨" || rsMacroElapsedTicks >= 62)
                    : (currentAv == "👟" || rsMacroElapsedTicks >= 23);
                int maxHoldTicks = rsComboSprintToSlide ? 95 : 54;
                double releaseGap = std::clamp(std::max(0.0, closingSpeed) * 2.6 + 5.0, 6.5, 16.0);

                if (!chargeReady && hasBallInfo && ballGap <= 5.5) {
                    // Arrived at ball before charge finished -> abort Kick hold so we don't accidentally shoot, re-arm Stage 1!
                    rsMacroSlideTriggered = false;
                    rsDoubleSlideStage = 1;
                    rsMacroElapsedTicks = 0;
                    outMask &= ~16u;
                    return outMask;
                }

                if ((chargeReady && hasBallInfo && ballGap <= releaseGap) || rsMacroElapsedTicks >= maxHoldTicks) {
                    // Release Kick RIGHT before touching the ball -> Slide #1 launches into the ball!
                    rsDoubleSlideStage = 3;
                    rsDoubleSlideGapTicks = 0;
                    rsDoubleSlideTouchedBall = false;
                    rsDoubleSlidePostTouchTicks = 0;
                    rsComboSprintShotDone = false;
                    rsMacroElapsedTicks = 0;
                    outMask &= ~16u;
                    return outMask;
                }

                // Soft-Touch Speed Control for Slide #1:
                // Slide multiplies pVel * 3.4, so if we're moving too fast (> 1.85 u/tick) right before
                // releasing Slide #1, briefly counter-steer to tap the ball softly so it stays in range for Slide #2!
                if (!rsComboSprintToSlide && chargeReady && hasBallInfo && ballGap <= releaseGap + 18.0) {
                    double pSpd = std::hypot(pVel.x, pVel.y);
                    if (pSpd > 1.85) {
                        uint32_t brakeMask = steerMaskToward(Vec2(0, 0), Vec2(-pVel.x, -pVel.y));
                        if (brakeMask != 0u) outMask = (outMask & ~15u) | brakeMask;
                    }
                }

                outMask |= 16u;
                return outMask;
            } else if (rsDoubleSlideStage == 3) {
                // Stage 3:
                // - Double Slide [C]: Slide #1 in flight -> detect ball touch -> Stage 4 (Guided Slide #2)
                // - Sprint -> Slide [V]: Sprint in flight (isKicking=false!) -> on ball contact, fire instant 1-tick shot
                //   -> then immediately enter Stage 4 (Guided Slide)!
                outMask &= ~16u;
                if (isNewTick) rsDoubleSlideGapTicks++;

                if (rsComboSprintToSlide) {
                    // Guide straight into the ball during Sprint approach
                    if (hasBallInfo) {
                        Vec2 predBall(bPos.x + bVel.x * 4.0, bPos.y + bVel.y * 4.0);
                        uint32_t sMask = steerMaskToward(pPos, predBall);
                        if (sMask != 0u) outMask = (outMask & ~15u) | sMask;
                    }
                    if (!rsComboSprintShotDone && hasBallInfo && rsDoubleSlideGapTicks >= 1 && ballGap < 3.95) {
                        // Instant 1-tick shot on ball contact without having held isKicking!
                        rsComboSprintShotDone = true;
                        rsDoubleSlideTouchedBall = true;
                        rsDoubleSlidePostTouchTicks = 0;
                        outMask |= 16u;
                        kickJustPulsed = true;
                        activeKickPulseTick = simTick;
                        forcedReleaseTick = simTick + 1;
                        return outMask;
                    }
                    if (rsComboSprintShotDone) {
                        if (isNewTick) rsDoubleSlidePostTouchTicks++;
                        // Wait 2 ticks so the 1-tick shot release finishes cleanly, then start charging Guided Slide!
                        if (rsDoubleSlidePostTouchTicks >= 2 && ballGap > 4.0) {
                            rsDoubleSlideStage = 4;
                            rsMacroElapsedTicks = 0;
                            rsDoubleSlideTouchedBall = false;
                            rsDoubleSlidePostTouchTicks = 0;
                        }
                    } else if (rsDoubleSlideGapTicks >= 45) {
                        // Missed ball during Sprint -> finish cleanly
                        rsMacroSlideTriggered = false;
                        rsDoubleSlideStage = 0;
                        rsDoubleSlideGapTicks = 0;
                        rsSlideChainRemaining = 0;
                        rsMacroElapsedTicks = 0;
                        rsCurrentState = RSSuperpowerState::None;
                        rsCooldownRemainingMs = 18000.0f;
                    }
                    return outMask;
                }

                if (hasBallInfo && rsDoubleSlideGapTicks >= 1 && ballGap <= 2.8) {
                    rsDoubleSlideTouchedBall = true;
                    rsDoubleSlidePostTouchTicks = 0;
                } else if (rsDoubleSlideTouchedBall && isNewTick) {
                    rsDoubleSlidePostTouchTicks++;
                }

                if (rsDoubleSlideTouchedBall) {
                    // Already start velocity-aligned steering toward the moving ball!
                    if (hasBallInfo) {
                        double tLead = std::clamp(ballGap / 8.0, 4.0, 14.0);
                        double geom = (1.0 - std::pow(0.989, tLead)) / (1.0 - 0.989);
                        Vec2 predBall(bPos.x + bVel.x * geom, bPos.y + bVel.y * geom);
                        Vec2 toPred(predBall.x - pPos.x, predBall.y - pPos.y);
                        double dLen = std::hypot(toPred.x, toPred.y);
                        if (dLen > 1e-4) {
                            Vec2 desiredVel(toPred.x / dLen * 3.0, toPred.y / dLen * 3.0);
                            Vec2 steerVec(desiredVel.x - pVel.x, desiredVel.y - pVel.y);
                            uint32_t sMask = steerMaskToward(Vec2(0, 0), steerVec);
                            if (sMask != 0u) outMask = (outMask & ~15u) | sMask;
                        }
                    }
                    if (ballGap > 4.0 || rsDoubleSlidePostTouchTicks >= 3) {
                        rsDoubleSlideStage = 4;
                        rsMacroElapsedTicks = 0;
                        rsDoubleSlideTouchedBall = false;
                        rsDoubleSlidePostTouchTicks = 0;
                    }
                } else if (rsDoubleSlideGapTicks >= 36) {
                    // Missed ball during Slide #1 -> finish cleanly
                    rsMacroSlideTriggered = false;
                    rsDoubleSlideStage = 0;
                    rsDoubleSlideGapTicks = 0;
                    rsSlideChainRemaining = 0;
                    rsMacroElapsedTicks = 0;
                    rsCurrentState = RSSuperpowerState::None;
                    rsCooldownRemainingMs = 18000.0f;
                }
                return outMask;
            } else if (rsDoubleSlideStage == 4) {
                // Stage 4: VELOCITY-ALIGNED GUIDED SLIDE #2
                // Slide launches along pVel * 3.4, so align pVel dead-on to the damped moving-ball intercept!
                double velAlign = 1.0;
                if (hasBallInfo) {
                    double pSpd = std::hypot(pVel.x, pVel.y);
                    double estSlideSpd = std::max(pSpd * 3.2, 5.5);
                    double tHit = std::clamp(ballGap / estSlideSpd, 3.0, 18.0);
                    double geom = (1.0 - std::pow(0.989, tHit)) / (1.0 - 0.989);
                    Vec2 predBall(bPos.x + bVel.x * geom, bPos.y + bVel.y * geom);
                    Vec2 toPred(predBall.x - pPos.x, predBall.y - pPos.y);
                    double dLen = std::hypot(toPred.x, toPred.y);
                    if (dLen > 1e-4) {
                        Vec2 aimDir(toPred.x / dLen, toPred.y / dLen);
                        if (pSpd > 0.25) {
                            velAlign = (pVel.x * aimDir.x + pVel.y * aimDir.y) / pSpd;
                        }
                        // Steer using velocity-error correction (desiredVel - pVel) to cancel lateral drift!
                        Vec2 desiredVel(aimDir.x * 2.8, aimDir.y * 2.8);
                        Vec2 steerVec(desiredVel.x - pVel.x, desiredVel.y - pVel.y);
                        uint32_t sMask = steerMaskToward(Vec2(0, 0), steerVec);
                        if (sMask != 0u) {
                            outMask = (outMask & ~15u) | sMask;
                        }
                    }
                }

                // Release immediately at 22t so the ball never rolls out of range!
                bool readyToRelease = (rsMacroElapsedTicks >= rsSlideFollowTicks);

                if (readyToRelease) {
                    // Release Kick for Guided Slide; if more slides remain (Triple Slide), loop back to Stage 3!
                    if (rsSlideChainRemaining > 1) {
                        rsSlideChainRemaining--;
                        rsDoubleSlideStage = 3;
                        rsDoubleSlideGapTicks = 0;
                        rsDoubleSlideTouchedBall = false;
                        rsDoubleSlidePostTouchTicks = 0;
                        rsMacroElapsedTicks = 0;
                    } else {
                        rsDoubleSlideStage = 5;
                        rsDoubleSlideGapTicks = 0;
                        rsDoubleSlidePostTouchTicks = 0;
                        rsSlideChainRemaining = 0;
                        rsMacroElapsedTicks = 0;
                        rsCurrentState = RSSuperpowerState::None;
                        rsCooldownRemainingMs = 18000.0f;
                    }
                    outMask &= ~16u;
                    return outMask;
                } else {
                    outMask |= 16u;
                    return outMask;
                }
            } else if (rsDoubleSlideStage == 5) {
                // Stage 5: Post-Slide #2 pursuit -> steer straight to ball and fire a crisp 1-tick shot on contact!
                if (isNewTick) rsDoubleSlideGapTicks++;
                if (hasBallInfo) {
                    Vec2 predBall(bPos.x + bVel.x * 4.0, bPos.y + bVel.y * 4.0);
                    uint32_t sMask = steerMaskToward(pPos, predBall);
                    if (sMask != 0u) {
                        outMask = (outMask & ~15u) | sMask;
                    }
                }
                if (hasBallInfo && rsDoubleSlideGapTicks >= 2 && ballGap < 3.95) {
                    rsMacroSlideTriggered = false;
                    rsDoubleSlideStage = 0;
                    rsDoubleSlideGapTicks = 0;
                    rsDoubleSlidePostTouchTicks = 0;
                    rsMacroElapsedTicks = 0;
                    outMask |= 16u;
                    kickJustPulsed = true;
                    activeKickPulseTick = simTick;
                    forcedReleaseTick = simTick + 1;
                    return outMask;
                }
                if (rsDoubleSlideGapTicks >= 35) {
                    rsMacroSlideTriggered = false;
                    rsDoubleSlideStage = 0;
                    rsDoubleSlideGapTicks = 0;
                    rsDoubleSlidePostTouchTicks = 0;
                    rsMacroElapsedTicks = 0;
                }
                outMask &= ~16u;
                return outMask;
            }
        } else if (rsMacroSlideTriggered) {
            // Normal single slide (Double Slide & Slide->Sprint both OFF):
            // As soon as the server's websocket broadcast says "👟", release immediately!
            if (currentAv == "👟" || rsMacroElapsedTicks >= 23) {
                rsMacroSlideTriggered = false;
                rsMacroElapsedTicks = 0;
                rsCurrentState = RSSuperpowerState::None;
                rsCooldownRemainingMs = 18000.0f;
                outMask &= ~16u;
                return outMask;
            } else {
                outMask |= 16u;
                return outMask;
            }
        } else if (rsMacroSprintTriggered) {
            if (currentAv == "⚡" || currentAv == "💨" || rsMacroElapsedTicks >= 62) {
                rsMacroSprintTriggered = false;
                rsMacroElapsedTicks = 0;
                rsCurrentState = RSSuperpowerState::None;
                rsCooldownRemainingMs = 18000.0f;
                outMask &= ~16u;
                return outMask;
            } else {
                outMask |= 16u;
                return outMask;
            }
        }
    }

    if (!realMe || realMe->discIndex < 0 || realMe->discIndex >= (int)authW.discs.size() || authW.discs.empty()) {
        return outMask;
    }

    const Disc& rMeDisc = authW.discs[realMe->discIndex];
    const Disc& rBall = authW.discs[0];
    double sumR = rBall.radius + rMeDisc.radius;
    double realDx = rBall.pos.x - rMeDisc.pos.x;
    double realDy = rBall.pos.y - rMeDisc.pos.y;
    double realDist = std::hypot(realDx, realDy);
    double realGap = realDist - sumR;

    // 2b. Same-Frame Cancellation Guard for mid-tick keyboard events:
    // If a keyboard event fires on the SAME server tick (`simTick`) where an assistant already emitted
    // a kick pulse or mandatory release, preserve the kick bit for this frame while letting WASD update instantly!
    if (!isNewTick) {
        if (activeKickPulseTick == simTick) {
            outMask |= 16u;
            return outMask;
        }
        if (forcedReleaseTick == simTick) {
            if ((manualKeyMask & 16u) == 0 || realGap > 4.0) {
                outMask &= ~16u;
            }
            return outMask;
        }
        // Otherwise let manual WASD/Spacebar go through immediately with zero latency
        return outMask;
    }

    // 3. Extended Fake Shot multi-tick hold continuation (with live exact t=0/t=1 hard safety cutoff!)
    if (fakeShotHoldRemainingTicks > 0) {
        if (!fakeShotEnabled || (manualKeyMask & 16u) != 0 || realMe->kickCooldown > 0 || realMe->kickRateCounter < 0) {
            fakeShotHoldRemainingTicks = 0;
            fakeShotJustPulsed = false;
            isFakeShooting = false;
        } else {
            const auto& ppH = authW.stadium ? authW.stadium->playerPhysics : PlayerPhysics{};
            double pAccH     = (ppH.acceleration > 0.001) ? ppH.acceleration : 0.1;
            double pKickAccH = (ppH.kickingAcceleration > 0.001) ? ppH.kickingAcceleration : 0.07;
            double pDampH    = (ppH.damping > 0.5 && ppH.damping < 1.0) ? ppH.damping : 0.96;
            double pKDampH   = (ppH.kickingDamping > 0.5 && ppH.kickingDamping < 1.0) ? ppH.kickingDamping : 0.96;
            double bDampH    = (rBall.damping > 0.5 && rBall.damping < 1.0) ? rBall.damping : 0.99;

            double axH = ((outMask & 8) ? 1.0 : 0.0) - ((outMask & 4) ? 1.0 : 0.0);
            double ayH = ((outMask & 2) ? 1.0 : 0.0) - ((outMask & 1) ? 1.0 : 0.0);
            if (axH != 0.0 && ayH != 0.0) { axH *= 0.7071067811865475; ayH *= 0.7071067811865475; }

            Vec2 pK = rMeDisc.pos, vK = rMeDisc.speed;
            if (axH != 0.0 || ayH != 0.0) { vK.x += axH * pKickAccH; vK.y += ayH * pKickAccH; }
            pK.x += vK.x; pK.y += vK.y;

            Vec2 pN = rMeDisc.pos, vN = rMeDisc.speed;
            if (axH != 0.0 || ayH != 0.0) { vN.x += axH * pAccH; vN.y += ayH * pAccH; }
            pN.x += vN.x; pN.y += vN.y;

            Vec2 bN = rBall.pos, bvN = rBall.speed;
            bN.x += bvN.x; bN.y += bvN.y;
            bvN.x = bDampH * (bvN.x + rBall.gravity.x);
            bvN.y = bDampH * (bvN.y + rBall.gravity.y);
            if (authW.stadium) {
                int tb = 0; double tpc = 1e9;
                resolveBallStaticCollisions(authW, rBall, bN, bvN, tb, tpc);
            }

            double g1K = std::hypot(bN.x - pK.x, bN.y - pK.y) - sumR;
            double g1N = std::hypot(bN.x - pN.x, bN.y - pN.y) - sumR;
            double worstG1 = std::min(g1K, g1N) - pAccH;

            // Safety gate:
            // - 0..5 (Auto/Safe): strict t=0 & t=1 zero-accidental-kick shield
            // - 6..9 (Razor Overdrive): relaxes t=1 margin, only cuts off if realGap < 4.02u
            // - 10..15 (Full Unsafe Overdrive): holds unconditionally for maximum fun extension!
            int extMode = std::clamp(fakeShotExtendTicks, 0, 15);
            bool safeToContinue = (extMode >= 10)
                ? true
                : ((extMode >= 6) ? (realGap >= 4.02)
                                  : (realGap >= 4.25 && g1K >= 4.18 && g1N >= 4.14 && worstG1 >= 4.06));

            if (safeToContinue) {
                fakeShotHoldRemainingTicks--;
                isFakeShooting = true;
                activeKickPulseTick = simTick;
                suppressHaloReleaseTicks = 2;
                suppressLocalKickHalo = true;
                outMask |= 16u;
                if (fakeShotHoldRemainingTicks == 0) {
                    fakeShotJustPulsed = true;
                }
                return outMask;
            } else {
                // Immediate hard safety cutoff before entering real kick range!
                fakeShotHoldRemainingTicks = 0;
                fakeShotJustPulsed = false;
                isFakeShooting = false;
                forcedReleaseTick = simTick;
                outMask &= ~16u;
                // If holding Fast-Fake [P], snap outward immediately on cutoff so we rebound cleanly!
                if (fastFakeEnabled && holdingFastFakeKey && realDist > 1e-4) {
                    double ux = realDx / realDist, uy = realDy / realDist;
                    static const uint32_t kDirs[8] = { 1u, 2u, 4u, 8u, 5u, 9u, 6u, 10u };
                    uint32_t bestOutDir = 0; double bestS = -1e9;
                    for (uint32_t dM : kDirs) {
                        double ix = ((dM & 8u) ? 1.0 : 0.0) - ((dM & 4u) ? 1.0 : 0.0);
                        double iy = ((dM & 2u) ? 1.0 : 0.0) - ((dM & 1u) ? 1.0 : 0.0);
                        if (ix != 0.0 && iy != 0.0) { ix *= 0.7071067811865475; iy *= 0.7071067811865475; }
                        double s = -(ix * ux + iy * uy);
                        if (s > bestS) { bestS = s; bestOutDir = dM; }
                    }
                    outMask = (outMask & ~15u) | bestOutDir;
                    fastFakeRetreatTicksRemaining = std::max(1, std::clamp(fastFakeSpeedTicks, 1, 10) - 1);
                }
                return outMask;
            }
        }
    }

    // 3b. If we just pulsed a fake shot on the previous tick:
    // FORCE release the kick bit on this tick!
    // This guarantees the kick was a 1-tick pulse and prevents the server from kicking
    // when the player enters < 4.0u contact range on subsequent ticks!
    if (fakeShotJustPulsed) {
        fakeShotJustPulsed = false;
        isFakeShooting = false;
        forcedReleaseTick = simTick;
        outMask &= ~16u;

        // If holding Fast-Fake [P], immediately snap outward away from the ball on this release tick
        // so we rebound off the fake-shot boundary without ever touching or real-kicking the ball!
        if (fastFakeEnabled && holdingFastFakeKey && realDist > 1e-4) {
            double ux = realDx / realDist;
            double uy = realDy / realDist;
            double tx = -uy;
            double ty = ux;
            double relVx = rMeDisc.speed.x - rBall.speed.x;
            double relVy = rMeDisc.speed.y - rBall.speed.y;
            double tangVel = relVx * tx + relVy * ty;

            static const uint32_t kDirs[8] = { 1u, 2u, 4u, 8u, 5u, 9u, 6u, 10u };
            uint32_t bestOutDir = 0;
            double bestScore = -1e9;
            for (uint32_t dMask : kDirs) {
                double ix = ((dMask & 8u) ? 1.0 : 0.0) - ((dMask & 4u) ? 1.0 : 0.0);
                double iy = ((dMask & 2u) ? 1.0 : 0.0) - ((dMask & 1u) ? 1.0 : 0.0);
                if (ix != 0.0 && iy != 0.0) { ix *= 0.7071067811865475; iy *= 0.7071067811865475; }
                double outProj = -(ix * ux + iy * uy);
                double tangCancel = -(ix * tx + iy * ty) * std::clamp(tangVel, -1.5, 1.5);
                double score = outProj * 4.0 + tangCancel * 1.2;
                if (score > bestScore) {
                    bestScore = score;
                    bestOutDir = dMask;
                }
            }
            outMask = (outMask & ~15u) | bestOutDir;
            fastFakeRetreatTicksRemaining = std::max(1, std::clamp(fastFakeSpeedTicks, 1, 10) - 1);
        }
        return outMask;
    }

    // 3a. Hold [P] Fast-Fake Oscillator (Debug & High-Extrap Visual Bait Machine):
    // Positions player on the 4.25u..5.5u boundary around the ball, oscillating inward and outward
    // across the fake-shot threshold and firing zero-halo 1-tick fake shots at the exact turnaround point
    // without ever touching or real-kicking the ball!
    if (fastFakeEnabled && holdingFastFakeKey &&
        (authW.matchState == 0 || authW.matchState == 1) && authW.pauseTickCounter == 0 &&
        realDist > 1e-4) {
        const auto& pp = authW.stadium ? authW.stadium->playerPhysics : PlayerPhysics{};
        double pAccel     = (pp.acceleration > 0.001) ? pp.acceleration : 0.1;
        double pKickAccel = (pp.kickingAcceleration > 0.001) ? pp.kickingAcceleration : 0.07;
        double pDamp      = (pp.damping > 0.5 && pp.damping < 1.0) ? pp.damping : 0.96;
        double pKickDamp  = (pp.kickingDamping > 0.5 && pp.kickingDamping < 1.0) ? pp.kickingDamping : 0.96;
        double bDamp      = (rBall.damping > 0.5 && rBall.damping < 1.0) ? rBall.damping : 0.99;

        double ux = realDx / realDist; // Unit vector from player toward ball
        double uy = realDy / realDist;
        double tx = -uy;
        double ty = ux;
        double relVx = rMeDisc.speed.x - rBall.speed.x;
        double relVy = rMeDisc.speed.y - rBall.speed.y;
        double tangVel = relVx * tx + relVy * ty;

        static const uint32_t kDirs[8] = { 1u, 2u, 4u, 8u, 5u, 9u, 6u, 10u };
        uint32_t bestInDir = 0;
        uint32_t bestOutDir = 0;
        double bestInScore = -1e9;
        double bestOutScore = -1e9;

        for (uint32_t dMask : kDirs) {
            double ix = ((dMask & 8u) ? 1.0 : 0.0) - ((dMask & 4u) ? 1.0 : 0.0);
            double iy = ((dMask & 2u) ? 1.0 : 0.0) - ((dMask & 1u) ? 1.0 : 0.0);
            if (ix != 0.0 && iy != 0.0) { ix *= 0.7071067811865475; iy *= 0.7071067811865475; }

            double inProj = (ix * ux + iy * uy);
            double outProj = -inProj;
            double tangCancel = -(ix * tx + iy * ty) * std::clamp(tangVel, -1.8, 1.8);

            double inScore = inProj * 4.0 + tangCancel * 1.5;
            double outScore = outProj * 4.0 + tangCancel * 1.2;
            if (inScore > bestInScore) { bestInScore = inScore; bestInDir = dMask; }
            if (outScore > bestOutScore) { bestOutScore = outScore; bestOutDir = dMask; }
        }

        double inX = ((bestInDir & 8u) ? 1.0 : 0.0) - ((bestInDir & 4u) ? 1.0 : 0.0);
        double inY = ((bestInDir & 2u) ? 1.0 : 0.0) - ((bestInDir & 1u) ? 1.0 : 0.0);
        if (inX != 0.0 && inY != 0.0) { inX *= 0.7071067811865475; inY *= 0.7071067811865475; }

        auto stepPlayerExact = [](Vec2& pos, Vec2& vel, double ax, double ay, double acc, double damp, const Vec2& grav) {
            if (ax != 0.0 || ay != 0.0) { vel.x += ax * acc; vel.y += ay * acc; }
            pos.x += vel.x;
            pos.y += vel.y;
            vel.x = damp * (vel.x + grav.x);
            vel.y = damp * (vel.y + grav.y);
        };
        auto stepBallExact = [&](Vec2& pos, Vec2& vel) {
            pos.x += vel.x;
            pos.y += vel.y;
            vel.x = bDamp * (vel.x + rBall.gravity.x);
            vel.y = bDamp * (vel.y + rBall.gravity.y);
            if (authW.stadium) {
                int tmpB = 0;
                double tmpPC = 1e9;
                resolveBallStaticCollisions(authW, rBall, pos, vel, tmpB, tmpPC);
            }
        };

        // Simulate t=1 under normal inward acceleration
        Vec2 nP1 = rMeDisc.pos, nPV1 = rMeDisc.speed;
        Vec2 nB1 = rBall.pos, nBV1 = rBall.speed;
        stepPlayerExact(nP1, nPV1, inX, inY, pAccel, pDamp, rMeDisc.gravity);
        stepBallExact(nB1, nBV1);
        double gap1Normal = std::hypot(nB1.x - nP1.x, nB1.y - nP1.y) - sumR;

        // Simulate t=1..7 under kicking inward acceleration
        Vec2 kP = rMeDisc.pos, kPV = rMeDisc.speed;
        Vec2 kB = rBall.pos, kBV = rBall.speed;
        double gap1Kick = 999.0, gap2Kick = 999.0;
        int ghostTick = -1;
        int maxLook = fakeShotExtendEnabled ? 7 : 5;
        for (int t = 1; t <= maxLook; ++t) {
            stepPlayerExact(kP, kPV, inX, inY, pKickAccel, pKickDamp, rMeDisc.gravity);
            stepBallExact(kB, kBV);
            double g = std::hypot(kB.x - kP.x, kB.y - kP.y) - sumR;
            if (t == 1) gap1Kick = g;
            if (t == 2) gap2Kick = g;
            if (t >= 2 && g < 3.98 && ghostTick < 0) {
                ghostTick = t;
                break;
            }
        }

        int speedSetting = std::clamp(fastFakeSpeedTicks, 1, 10);
        double outerTargetGap = 4.65 + (speedSetting - 1) * 0.35;

        if (fastFakeRetreatTicksRemaining > 0) {
            if (isNewTick) fastFakeRetreatTicksRemaining--;
            // Keep retreating outward until retreat ticks finish or we pass outerTargetGap
            if (realGap < outerTargetGap || realGap < 4.50) {
                outMask = (outMask & ~15u) | bestOutDir;
                outMask &= ~16u;
                return outMask;
            } else {
                fastFakeRetreatTicksRemaining = 0;
            }
        }

        // Hard zero-touch / zero-real-kick boundary protection:
        // If stepping inward on this tick would bring t=0 < 4.22u or t=1 < 4.10u, immediately reverse outward!
        if (realGap < 4.22 || gap1Kick < 4.12 || gap1Normal < 4.08) {
            outMask = (outMask & ~15u) | bestOutDir;
            outMask &= ~16u;
            return outMask;
        }

        // Lunge inward toward the fake-shot boundary
        outMask = (outMask & ~15u) | bestInDir;

        // Fire zero-halo fake shot (1-tick pulse, or auto-extended multi-tick hold when Extended Fake Shot is ON!)
        bool canPulseNow = (realMe->kickCooldown <= 0 && realMe->kickRateCounter >= 0 &&
                            (lastSentMask & 16u) == 0 && !realMe->isKicking);
        bool hitBoundary = (ghostTick == 2) ||
                           (ghostTick == 3 && gap2Kick < 4.75) ||
                           (ghostTick == 4 && realGap <= 5.65 && gap2Kick < 4.85) ||
                           (fakeShotExtendEnabled && ghostTick >= 3 && ghostTick <= 7);

        if (canPulseNow && hitBoundary) {
            isFakeShooting = true;
            activeKickPulseTick = simTick;
            suppressHaloReleaseTicks = 2;
            suppressLocalKickHalo = true;
            int extraHoldTicks = 0;
            if (fakeShotExtendEnabled) {
                if (fakeShotExtendTicks > 0) extraHoldTicks = std::clamp(fakeShotExtendTicks, 1, 15);
                else if (ghostTick >= 3) extraHoldTicks = std::clamp(ghostTick - 2, 0, 5);
            }
            if (extraHoldTicks > 0) {
                fakeShotHoldRemainingTicks = extraHoldTicks;
                fakeShotJustPulsed = false;
            } else {
                fakeShotHoldRemainingTicks = 0;
                fakeShotJustPulsed = true;
            }
            fastFakeRetreatTicksRemaining = speedSetting;
            outMask |= 16u;
            return outMask;
        }

        outMask &= ~16u;
        return outMask;
    }

    // 3b. Mandatory 1-tick off pulse after an automated kick pulse so Haxball re-arms
    if (kickJustPulsed) {
        kickJustPulsed = false;
        forcedReleaseTick = simTick;
        outMask &= ~16u;
        return outMask;
    }

    // 3c. Stealth Auto-Goal / Auto-Save 1-tick fast-ball pre-arm hold continuation
    if (autoGoalHoldTicks > 0 || autoSaveHoldTicks > 0) {
        if (realMe->kickCooldown > 0) {
            autoGoalHoldTicks = 0;
            autoSaveHoldTicks = 0;
            forcedReleaseTick = simTick;
            outMask &= ~16u;
            return outMask;
        }
        if (autoGoalHoldTicks > 0) autoGoalHoldTicks--;
        if (autoSaveHoldTicks > 0) autoSaveHoldTicks--;
        activeKickPulseTick = simTick;
        outMask |= 16u;
        if (autoGoalHoldTicks == 0 && autoSaveHoldTicks == 0) {
            kickJustPulsed = true;
        }
        return outMask;
    }

    // 4a0. Slide Shot Assist (also active during Assist Slide-Goal when Auto-Goal [0] is ON!):
    // When actively sliding (`speed > 1.30 * vMax` or 👟 avatar while sliding), automatically pulses Kick (`X`)
    // on the exact t=0 or t=1 contact tick (`gap < 3.98`) so your 3.4x slide momentum stacks with kickStrength!
    bool slideShotActive = (rsSlideShotEnabled && !rsSlideChainEnabled) ||
                           (!manualTriggerEnabled && autoGoalEnabled && assistAutoGoalEnabled && assistAutoGoalSlideEnabled);
    if (slideShotActive && (authW.matchState == 0 || authW.matchState == 1) &&
        authW.pauseTickCounter == 0 && realMe->team != 0) {
        const auto& pp = authW.stadium ? authW.stadium->playerPhysics : PlayerPhysics{};
        double pAccel = (pp.acceleration > 0.001) ? pp.acceleration : 0.1;
        double pDamp  = (pp.damping > 0.5 && pp.damping < 1.0) ? pp.damping : 0.96;
        double vMax   = pAccel / std::max(1.0 - pDamp, 1e-4);
        double mySpd  = std::hypot(rMeDisc.speed.x, rMeDisc.speed.y);
        bool avSlide  = (realMe->headlessAvatar.has_value() && *realMe->headlessAvatar == "👟" &&
                         !rsMacroSlideTriggered && (outMask & 16u) == 0);
        bool activelySliding = (mySpd > vMax * 1.30) || avSlide;
        bool kickCooldownReady = (realMe->kickCooldown <= 0 && realMe->kickRateCounter >= 0 && kickCooldownWaitTicks <= 0);

        if (activelySliding && kickCooldownReady) {
            bool hitNow = (realGap < 3.98);
            bool hitNext = false;
            if (!hitNow && realGap < mySpd + std::hypot(rBall.speed.x, rBall.speed.y) + 6.0) {
                Vec2 p1(rMeDisc.pos.x + rMeDisc.speed.x, rMeDisc.pos.y + rMeDisc.speed.y);
                Vec2 b1(rBall.pos.x + rBall.speed.x, rBall.pos.y + rBall.speed.y);
                double gap1 = std::hypot(b1.x - p1.x, b1.y - p1.y) - sumR;
                if (gap1 < 3.98) hitNext = true;
            }
            if (hitNow || hitNext) {
                int delayTicks = std::max(2, (int)authW.kickMin);
                if ((lastSentMask & 16u) != 0 && !realMe->isKicking) {
                    forcedReleaseTick = simTick;
                    outMask &= ~16u;
                    return outMask;
                }
                outMask |= 16u;
                activeKickPulseTick = simTick;
                suppressLocalKickHalo = false;
                if (hitNext && !hitNow) autoGoalHoldTicks = 1;
                else kickJustPulsed = true;
                kickCooldownWaitTicks = delayTicks;
                fakeShotCooldownRemainingTicks = std::max(fakeShotCooldownRemainingTicks, 6);
                return outMask;
            }
        }
    }

    // 4a. Manual Trigger (Click-to-Target Line): replaces Auto-Goal when enabled!
    // Simulates exact kick trajectory from (pPos -> bPos); if it passes through `manualTriggerPoint`,
    // turns the line GREEN and instantly shoots on contact!
    manualTriggerAligned = false;
    if (manualTriggerEnabled && manualTriggerHasPoint && (authW.matchState == 0 || authW.matchState == 1) &&
        authW.pauseTickCounter == 0 && realMe->team != 0) {
        auto hitsManualTarget = [&](const Vec2& pPos, const Vec2& bPos, const Vec2& bVel) -> bool {
            double dx = bPos.x - pPos.x;
            double dy = bPos.y - pPos.y;
            double d = std::hypot(dx, dy);
            if (d < 1e-5) return false;
            double nx = dx / d;
            double ny = dy / d;
            const auto& pp = authW.stadium ? authW.stadium->playerPhysics : PlayerPhysics{};
            double kickStr = (pp.kickStrength > 0.5) ? pp.kickStrength : 5.0;
            double bInvM = (rBall.invMass > 0.01) ? rBall.invMass : 1.0;
            double bDamp = (rBall.damping > 0.5 && rBall.damping < 1.0) ? rBall.damping : 0.99;
            double kickImp = kickStr * bInvM;
            double hitR = manualTriggerRadius + ((rBall.radius > 1.0) ? rBall.radius : 7.6);
            double hitRSq = hitR * hitR;

            Vec2 sp = bPos;
            Vec2 sv(bVel.x + nx * kickImp, bVel.y + ny * kickImp);
            Vec2 sg = rBall.gravity;
            int tmpB = 0;
            double tmpPost = 1e9;
            for (int t = 1; t <= 95; ++t) {
                Vec2 prev = sp;
                sp.x += sv.x;
                sp.y += sv.y;
                sv.x = (sv.x + sg.x) * bDamp;
                sv.y = (sv.y + sg.y) * bDamp;
                sg.x *= 0.95;
                sg.y *= 0.95;
                if (authW.stadium) {
                    resolveBallStaticCollisions(authW, rBall, sp, sv, tmpB, tmpPost);
                }
                // Closest point on segment prev -> sp to manualTriggerPoint
                double sx = sp.x - prev.x;
                double sy = sp.y - prev.y;
                double segLenSq = sx * sx + sy * sy;
                double u = (segLenSq > 1e-8)
                    ? std::clamp(((manualTriggerPoint.x - prev.x) * sx + (manualTriggerPoint.y - prev.y) * sy) / segLenSq, 0.0, 1.0)
                    : 0.0;
                double cx = prev.x + sx * u - manualTriggerPoint.x;
                double cy = prev.y + sy * u - manualTriggerPoint.y;
                if (cx * cx + cy * cy <= hitRSq) return true;
                if (sv.x * sv.x + sv.y * sv.y < 0.06) break;
            }
            return false;
        };

        manualTriggerAligned = hitsManualTarget(rMeDisc.pos, rBall.pos, rBall.speed);
        bool kickCooldownReady = (realMe->kickCooldown <= 0 && realMe->kickRateCounter >= 0 && kickCooldownWaitTicks <= 0);
        if (kickCooldownReady && realGap < 3.98 && manualTriggerAligned) {
            int delayTicks = std::max(2, (int)authW.kickMin);
            if ((lastSentMask & 16u) != 0 && !realMe->isKicking) {
                forcedReleaseTick = simTick;
                outMask &= ~16u;
                return outMask;
            }
            outMask |= 16u;
            activeKickPulseTick = simTick;
            suppressLocalKickHalo = false;
            kickJustPulsed = true;
            kickCooldownWaitTicks = delayTicks;
            fakeShotCooldownRemainingTicks = std::max(fakeShotCooldownRemainingTicks, 6);
            return outMask;
        }
    }

    // 4b. Stealth Auto-Goal (0-Extrapolation, Zero Visuals, Kick-Only, LDC Pass-Chain & Fast-Ball Aware)
    // Automatically fires ONLY the kick bit when kicking right now (t=0) or on the very next physics step (t=1)
    // is calculated to score into the opponent's goal with >= autoGoalAccuracy% confidence.
    // Never modifies movement bits and never produces any visual indicator or announcement.
    if (!manualTriggerEnabled && autoGoalEnabled && (authW.matchState == 0 || authW.matchState == 1) && authW.pauseTickCounter == 0 &&
        realMe->team != 0 && (!rsHelperEnabled || (!rsMacroSlideTriggered && !rsMacroSprintTriggered))) {
        bool kickCooldownReady = (realMe->kickCooldown <= 0 && realMe->kickRateCounter >= 0 && kickCooldownWaitTicks <= 0);
        double relSpeed = std::hypot(rBall.speed.x - rMeDisc.speed.x, rBall.speed.y - rMeDisc.speed.y);
        if (kickCooldownReady && realGap <= 4.0 + relSpeed + 4.0) {
            double reqAcc = static_cast<double>(std::clamp(autoGoalAccuracy, 30, 100));
            int delayTicks = std::max(2, (int)authW.kickMin);

            // Case A: Ball is already inside true 0ms kick range right now (t = 0)
            if (realGap < 3.98) {
                double acc0 = evaluateAutoGoalAccuracy(authW, myPlayerId, realMe->team, rMeDisc.pos, rBall.pos, rBall.speed, 0);
                if (acc0 >= reqAcc) {
                    if ((lastSentMask & 16u) != 0 && !realMe->isKicking) {
                        forcedReleaseTick = simTick;
                        outMask &= ~16u; // Force rising edge on next tick
                        return outMask;
                    }
                    outMask |= 16u;
                    activeKickPulseTick = simTick;
                    suppressLocalKickHalo = false;
                    kickJustPulsed = true;
                    assistAutoGoalTicks = 0;
                    kickCooldownWaitTicks = delayTicks;
                    fakeShotCooldownRemainingTicks = std::max(fakeShotCooldownRemainingTicks, 6);
                    return outMask;
                }
            } else {
                // Case B: Fast incoming ball / corner cross — exact 1-tick forward physics step (t = 1)
                const auto& pp = authW.stadium ? authW.stadium->playerPhysics : PlayerPhysics{};
                double pKickAccel = (pp.kickingAcceleration > 0.01) ? pp.kickingAcceleration : 0.07;
                double pKickDamp  = (pp.kickingDamping > 0.5 && pp.kickingDamping < 1.0) ? pp.kickingDamping : 0.96;
                double bDamp      = (rBall.damping > 0.5 && rBall.damping < 1.0) ? rBall.damping : 0.99;

                double ax = ((outMask & 8) ? 1.0 : 0.0) - ((outMask & 4) ? 1.0 : 0.0);
                double ay = ((outMask & 2) ? 1.0 : 0.0) - ((outMask & 1) ? 1.0 : 0.0);
                if (ax != 0.0 && ay != 0.0) { ax *= 0.7071067811865475; ay *= 0.7071067811865475; }

                Vec2 pPos1 = rMeDisc.pos;
                Vec2 pVel1 = rMeDisc.speed;
                if (ax != 0.0 || ay != 0.0) {
                    pVel1.x += ax * pKickAccel;
                    pVel1.y += ay * pKickAccel;
                }
                pPos1.x += pVel1.x;
                pPos1.y += pVel1.y;
                pVel1.x = pKickDamp * (pVel1.x + rMeDisc.gravity.x);
                pVel1.y = pKickDamp * (pVel1.y + rMeDisc.gravity.y);

                Vec2 bPos1 = rBall.pos;
                Vec2 bVel1 = rBall.speed;
                bPos1.x += bVel1.x;
                bPos1.y += bVel1.y;
                bVel1.x = bDamp * (bVel1.x + rBall.gravity.x);
                bVel1.y = bDamp * (bVel1.y + rBall.gravity.y);

                // Exact ball-player disc collision during stepPhysics(0)
                if ((rMeDisc.cMask & rBall.cGroup) != 0 && (rMeDisc.cGroup & rBall.cMask) != 0) {
                    double ux = bPos1.x - pPos1.x;
                    double vy = bPos1.y - pPos1.y;
                    double distSq = ux * ux + vy * vy;
                    double minDist = rBall.radius + rMeDisc.radius;
                    if (distSq > 0.0 && distSq <= minDist * minDist && (rBall.invMass + rMeDisc.invMass) > 0.0) {
                        double dist = std::sqrt(distSq);
                        ux /= dist;
                        vy /= dist;
                        double massRatio = rBall.invMass / (rBall.invMass + rMeDisc.invMass);
                        double overlap = minDist - dist;
                        double moveA = overlap * massRatio;
                        bPos1.x += ux * moveA;
                        bPos1.y += vy * moveA;
                        double moveB = overlap - moveA;
                        pPos1.x -= ux * moveB;
                        pPos1.y -= vy * moveB;

                        double relVel = ux * (bVel1.x - pVel1.x) + vy * (bVel1.y - pVel1.y);
                        if (relVel < 0.0) {
                            relVel *= rBall.bCoef * rMeDisc.bCoef + 1.0;
                            double impA = massRatio * relVel;
                            bVel1.x -= ux * impA;
                            bVel1.y -= vy * impA;
                            double impB = relVel - impA;
                            pVel1.x += ux * impB;
                            pVel1.y += vy * impB;
                        }
                    }
                }

                // Resolve static stadium collisions for ball on tick 0
                int tmpBounces = 0;
                double tmpPostClear = 1e9;
                if (authW.stadium) {
                    resolveBallStaticCollisions(authW, rBall, bPos1, bVel1, tmpBounces, tmpPostClear);
                }

                double gap1 = std::hypot(bPos1.x - pPos1.x, bPos1.y - pPos1.y) - sumR;
                if (gap1 < 3.98) {
                    double acc1 = evaluateAutoGoalAccuracy(authW, myPlayerId, realMe->team, pPos1, bPos1, bVel1, 1);
                    if (acc1 >= reqAcc) {
                        if ((lastSentMask & 16u) != 0 && !realMe->isKicking) {
                            forcedReleaseTick = simTick;
                            outMask &= ~16u; // Force rising edge
                            return outMask;
                        }
                        outMask |= 16u;
                        activeKickPulseTick = simTick;
                        suppressLocalKickHalo = false;
                        autoGoalHoldTicks = 1; // Keep kick armed through tick t=1 so server executes cleanly!
                        assistAutoGoalTicks = 0;
                        kickCooldownWaitTicks = std::max(3, delayTicks);
                        fakeShotCooldownRemainingTicks = std::max(fakeShotCooldownRemainingTicks, 8);
                        return outMask;
                    }
                }
            }
        }
    }

    // 4b2. Stealth Assist Autogoal (Subtle 0.3s - 0.5s micro-turn + instant shot when a goal is reachable)
    // Only activates when you are already close to the ball (never chases across the pitch) and a verified
    // scoring angle exists within <= 26 ticks (~0.43s). Caps continuous steering at 30 ticks (0.50s) so
    // it looks completely natural and human!
    // Performance: only scans on new 60Hz ticks (30Hz when idle) and reuses cached plan on sub-frames!
    if (!manualTriggerEnabled && autoGoalEnabled && assistAutoGoalEnabled && !isAxisAligning && !isAutoShaking && !isAutoCornerActive() &&
        (authW.matchState == 0 || authW.matchState == 1) && authW.pauseTickCounter == 0 &&
        realMe->team != 0 && authW.stadium && !authW.stadium->goals.empty() &&
        (!rsHelperEnabled || (!rsMacroSlideTriggered && !rsMacroSprintTriggered))) {
        double relSpeed = std::hypot(rBall.speed.x - rMeDisc.speed.x, rBall.speed.y - rMeDisc.speed.y);
        int neededCdTicks = std::max({0, static_cast<int>(realMe->kickCooldown), kickCooldownWaitTicks});
        double maxTriggerGap = std::min(85.0, 42.0 + relSpeed * 4.0);

        if (neededCdTicks <= 8 && realGap <= maxTriggerGap && assistAutoGoalTicks < 30) {
            if (!isNewTick) {
                if (assistAutoGoalCachedPlan) {
                    outMask = (outMask & ~15u) | assistAutoGoalCachedMask;
                    outMask &= ~16u;
                    return outMask;
                }
            } else if (assistAutoGoalTicks == 0 && (++assistAutoGoalScanDivider & 1) != 0) {
                // Idle scan runs at 30Hz (every 2nd tick) for zero FPS impact
                if (assistAutoGoalCachedPlan) {
                    outMask = (outMask & ~15u) | assistAutoGoalCachedMask;
                    outMask &= ~16u;
                    return outMask;
                }
            } else {
            double reqAcc = static_cast<double>(std::clamp(autoGoalAccuracy, 30, 100));
            const auto& pp = authW.stadium->playerPhysics;
            double pAccel = (pp.acceleration > 0.01) ? pp.acceleration : 0.1;
            double pDamp  = (pp.damping > 0.5 && pp.damping < 1.0) ? pp.damping : 0.96;
            double bDamp  = (rBall.damping > 0.5 && rBall.damping < 1.0) ? rBall.damping : 0.99;

            // Gather candidate goals once (also used as cheap geometric pre-filter before evaluateAutoGoalAccuracy!)
            std::vector<const Goal*> candidateGoals;
            if (!autoGoalAnyGoal) {
                for (const auto& g : authW.stadium->goals) {
                    if (g.team != realMe->team && g.team != 0) candidateGoals.push_back(&g);
                }
                if (candidateGoals.empty()) {
                    for (const auto& g : authW.stadium->goals) {
                        double gx = (g.p0.x + g.p1.x) * 0.5;
                        if ((realMe->team == 1 && gx > 0.0) || (realMe->team == 2 && gx < 0.0)) candidateGoals.push_back(&g);
                    }
                }
            } else {
                for (const auto& g : authW.stadium->goals) {
                    if (autoGoalExcludeColor >= 0 &&
                        getGoalColor(*authW.stadium, g) == static_cast<uint32_t>(autoGoalExcludeColor)) {
                        continue;
                    }
                    candidateGoals.push_back(&g);
                }
            }

            auto roughlyAimedAtAnyGoal = [&](const Vec2& mp, const Vec2& bp) -> bool {
                Vec2 kd = safeNormalize(Vec2(bp.x - mp.x, bp.y - mp.y));
                for (const Goal* g : candidateGoals) {
                    Vec2 gc((g->p0.x + g->p1.x) * 0.5, (g->p0.y + g->p1.y) * 0.5);
                    Vec2 tg = safeNormalize(Vec2(gc.x - bp.x, gc.y - bp.y));
                    if (kd.x * tg.x + kd.y * tg.y > 0.25) return true;
                }
                return false;
            };

            constexpr int kAssistMaxTicks = 26; // ~0.43s max turn horizon
            Vec2 bPosArr[kAssistMaxTicks + 1];
            Vec2 bVelArr[kAssistMaxTicks + 1];
            bPosArr[0] = rBall.pos;
            bVelArr[0] = rBall.speed;
            for (int t = 1; t <= kAssistMaxTicks; ++t) {
                Vec2 bp = bPosArr[t - 1];
                Vec2 bv = bVelArr[t - 1];
                bp.x += bv.x; bp.y += bv.y;
                bv.x = bDamp * (bv.x + rBall.gravity.x);
                bv.y = bDamp * (bv.y + rBall.gravity.y);
                int tmpB = 0; double tmpPC = 1e9;
                resolveBallStaticCollisions(authW, rBall, bp, bv, tmpB, tmpPC);
                bPosArr[t] = bp;
                bVelArr[t] = bv;
            }

            uint32_t rawMoveMask = outMask & 15u;
            bool foundPlan = false;
            uint32_t bestMoveMask = rawMoveMask;
            int bestTick = kAssistMaxTicks + 1;
            double bestAcc = 0.0;

            auto considerPlan = [&](uint32_t moveM, int tickHit, double accHit) {
                if (accHit < reqAcc) return;
                if (!foundPlan ||
                    tickHit < bestTick ||
                    (tickHit == bestTick && (accHit > bestAcc + 1.0 || (std::abs(accHit - bestAcc) <= 1.0 && moveM == rawMoveMask)))) {
                    foundPlan = true;
                    bestMoveMask = moveM;
                    bestTick = tickHit;
                    bestAcc = accHit;
                }
            };

            auto dirToMask = [](double dx, double dy) -> uint32_t {
                if (dx * dx + dy * dy < 1e-6) return 0u;
                double ang = std::atan2(dy, dx);
                // Quantize to 8-way HaxBall input (Up=1, Down=2, Left=4, Right=8)
                int oct = static_cast<int>(std::round(ang / (3.14159265358979323846 / 4.0)));
                oct = ((oct % 8) + 8) % 8;
                static constexpr uint32_t kOctMask[8] = {
                    8u,       // 0: E  (Right)
                    8u | 2u,  // 1: SE (Right+Down)
                    2u,       // 2: S  (Down)
                    4u | 2u,  // 3: SW (Left+Down)
                    4u,       // 4: W  (Left)
                    4u | 1u,  // 5: NW (Left+Up)
                    1u,       // 6: N  (Up)
                    8u | 1u   // 7: NE (Right+Up)
                };
                return kOctMask[oct];
            };

            // Layer A: Clean 1-direction constant-input rollouts (<= 18 ticks = 0.30s)
            // Most natural-looking human turn/step + shot!
            static constexpr uint32_t kCandMasks[9] = {0u, 1u, 2u, 4u, 8u, 5u, 9u, 6u, 10u};
            for (uint32_t cm : kCandMasks) {
                double ax = ((cm & 8u) ? 1.0 : 0.0) - ((cm & 4u) ? 1.0 : 0.0);
                double ay = ((cm & 2u) ? 1.0 : 0.0) - ((cm & 1u) ? 1.0 : 0.0);
                if (ax != 0.0 && ay != 0.0) { ax *= 0.7071067811865475; ay *= 0.7071067811865475; }

                Vec2 mp = rMeDisc.pos, mv = rMeDisc.speed;
                Vec2 bp = rBall.pos, bv = rBall.speed;
                int maxT = std::min(18, bestTick);
                for (int t = 1; t <= maxT; ++t) {
                    if (ax != 0.0 || ay != 0.0) { mv.x += ax * pAccel; mv.y += ay * pAccel; }
                    mp.x += mv.x; mp.y += mv.y;
                    mv.x = pDamp * (mv.x + rMeDisc.gravity.x);
                    mv.y = pDamp * (mv.y + rMeDisc.gravity.y);

                    bp.x += bv.x; bp.y += bv.y;
                    bv.x = bDamp * (bv.x + rBall.gravity.x);
                    bv.y = bDamp * (bv.y + rBall.gravity.y);

                    if ((rMeDisc.cMask & rBall.cGroup) != 0 && (rMeDisc.cGroup & rBall.cMask) != 0) {
                        double ux = bp.x - mp.x, vy = bp.y - mp.y;
                        double dSq = ux * ux + vy * vy;
                        if (dSq > 0.0 && dSq <= sumR * sumR && (rBall.invMass + rMeDisc.invMass) > 0.0) {
                            double d = std::sqrt(dSq);
                            ux /= d; vy /= d;
                            double mr = rBall.invMass / (rBall.invMass + rMeDisc.invMass);
                            double ov = sumR - d;
                            bp.x += ux * ov * mr; bp.y += vy * ov * mr;
                            mp.x -= ux * ov * (1.0 - mr); mp.y -= vy * ov * (1.0 - mr);
                            double rv = ux * (bv.x - mv.x) + vy * (bv.y - mv.y);
                            if (rv < 0.0) {
                                rv *= rBall.bCoef * rMeDisc.bCoef + 1.0;
                                double impA = mr * rv;
                                bv.x -= ux * impA; bv.y -= vy * impA;
                                double impB = rv - impA;
                                mv.x += ux * impB; mv.y += vy * impB;
                            }
                        }
                    }
                    int tmpB = 0; double tmpPC = 1e9;
                    resolveBallStaticCollisions(authW, rBall, bp, bv, tmpB, tmpPC);

                    if (t >= std::max(2, neededCdTicks)) {
                        double gapT = std::hypot(bp.x - mp.x, bp.y - mp.y) - sumR;
                        if (gapT < 3.98 && roughlyAimedAtAnyGoal(mp, bp)) {
                            double accT = evaluateAutoGoalAccuracy(authW, myPlayerId, realMe->team, mp, bp, bv, t);
                            if (accT >= reqAcc) {
                                considerPlan(cm, t, accT);
                                break;
                            }
                        }
                    }
                }
            }

            // Layer B: Subtle curved wrap-around to optimal strike spot (<= 26 ticks = 0.43s)
            // Only runs if Layer A didn't already find a super-fast shot (<= 10 ticks).
            if (!foundPlan || bestTick > 10) {
                static constexpr double kAimFracs[2] = {0.35, 0.65};
                static constexpr int kHorizons[2] = {12, 20};

                for (const Goal* g : candidateGoals) {
                    for (double frac : kAimFracs) {
                        Vec2 aimPt(
                            g->p0.x + (g->p1.x - g->p0.x) * frac,
                            g->p0.y + (g->p1.y - g->p0.y) * frac
                        );
                        for (int hT : kHorizons) {
                            if (foundPlan && hT >= bestTick + 4) continue;
                            Vec2 bAim = bPosArr[hT];
                            Vec2 toGoal = safeNormalize(Vec2(aimPt.x - bAim.x, aimPt.y - bAim.y));
                            if (toGoal.x == 0.0 && toGoal.y == 0.0) continue;

                            Vec2 strikeTarget(
                                bAim.x - toGoal.x * (sumR + 2.0),
                                bAim.y - toGoal.y * (sumR + 2.0)
                            );

                            double maxPossibleReach = (pAccel / std::max(1e-4, 1.0 - pDamp)) * 24.0 + std::hypot(rMeDisc.speed.x, rMeDisc.speed.y) * 14.0;
                            if (std::hypot(strikeTarget.x - rMeDisc.pos.x, strikeTarget.y - rMeDisc.pos.y) > maxPossibleReach + 20.0) {
                                continue;
                            }

                            Vec2 mp = rMeDisc.pos, mv = rMeDisc.speed;
                            uint32_t firstMask = rawMoveMask;
                            int maxSimT = std::min(kAssistMaxTicks, bestTick);
                            for (int t = 1; t <= maxSimT; ++t) {
                                Vec2 bNow = bPosArr[std::min(t, kAssistMaxTicks)];
                                Vec2 dynDir = safeNormalize(Vec2(aimPt.x - bNow.x, aimPt.y - bNow.y));
                                Vec2 dynTarget(
                                    bNow.x - dynDir.x * (sumR + 2.0),
                                    bNow.y - dynDir.y * (sumR + 2.0)
                                );

                                Vec2 steer(
                                    (dynTarget.x - mp.x) - mv.x * 4.5,
                                    (dynTarget.y - mp.y) - mv.y * 4.5
                                );

                                Vec2 toB(bNow.x - mp.x, bNow.y - mp.y);
                                double dB = std::hypot(toB.x, toB.y);
                                double dT = std::hypot(dynTarget.x - mp.x, dynTarget.y - mp.y);
                                if (dB > 1e-4 && dB < dT && dB < sumR + 18.0) {
                                    double alignB = (toB.x * (dynTarget.x - mp.x) + toB.y * (dynTarget.y - mp.y)) / (dB * std::max(1e-4, dT));
                                    if (alignB > 0.55) {
                                        double cross = toB.x * dynDir.y - toB.y * dynDir.x;
                                        double side = (cross >= 0.0) ? -1.0 : 1.0;
                                        steer.x += (-toB.y / dB) * side * 28.0;
                                        steer.y += ( toB.x / dB) * side * 28.0;
                                    }
                                }

                                uint32_t stepMask = dirToMask(steer.x, steer.y);
                                if (t == 1) firstMask = stepMask;

                                double ax = ((stepMask & 8u) ? 1.0 : 0.0) - ((stepMask & 4u) ? 1.0 : 0.0);
                                double ay = ((stepMask & 2u) ? 1.0 : 0.0) - ((stepMask & 1u) ? 1.0 : 0.0);
                                if (ax != 0.0 && ay != 0.0) { ax *= 0.7071067811865475; ay *= 0.7071067811865475; }
                                if (ax != 0.0 || ay != 0.0) { mv.x += ax * pAccel; mv.y += ay * pAccel; }
                                mp.x += mv.x; mp.y += mv.y;
                                mv.x = pDamp * (mv.x + rMeDisc.gravity.x);
                                mv.y = pDamp * (mv.y + rMeDisc.gravity.y);

                                double gapT = std::hypot(bPosArr[t].x - mp.x, bPosArr[t].y - mp.y) - sumR;
                                if (gapT < -1.0) break;
                                if (t >= std::max(2, neededCdTicks) && gapT < 3.98 && roughlyAimedAtAnyGoal(mp, bPosArr[t])) {
                                    double accT = evaluateAutoGoalAccuracy(authW, myPlayerId, realMe->team, mp, bPosArr[t], bVelArr[t], t);
                                    if (accT >= reqAcc) {
                                        considerPlan(firstMask, t, accT);
                                        break;
                                    }
                                }
                            }
                        }
                    }
                }
            }

            assistAutoGoalCachedPlan = foundPlan;
            assistAutoGoalCachedMask = bestMoveMask;
            if (foundPlan) {
                assistAutoGoalTicks++;
                outMask = (outMask & ~15u) | bestMoveMask;
                outMask &= ~16u; // Wait for exact t=0/t=1 arrival strike!
                return outMask;
            } else {
                assistAutoGoalTicks = 0;
            }
            } // end else (new tick scan)
        } else {
            assistAutoGoalTicks = 0;
            assistAutoGoalCachedPlan = false;
        }
    } else {
        assistAutoGoalTicks = 0;
        assistAutoGoalCachedPlan = false;
    }

    // 4b3. Assist Slide-Goal (ONLY when Auto-Goal [0] + Assist Autogoal + Assist Slide-Goal are ALL enabled!)
    // Simulates exact 3.4x slide burst + drag + enemy interception & foul-corridor trajectories over 1..18 ticks.
    // Releases armed slide (👟) on the exact tick a foul-free, unintercepted goal is verified!
    if (!manualTriggerEnabled && autoGoalEnabled && assistAutoGoalEnabled && assistAutoGoalSlideEnabled &&
        rsRoomDetected && !isAxisAligning && !isAutoShaking && !isAutoCornerActive() &&
        (authW.matchState == 0 || authW.matchState == 1) && authW.pauseTickCounter == 0 &&
        realMe->team != 0 && authW.stadium && !authW.stadium->goals.empty()) {
        const std::string avStr = realMe->headlessAvatar.has_value() ? *realMe->headlessAvatar : std::string();
        bool powerBlocked = (avStr == "🚫");
        bool slideReadyNow = (avStr == "👟");
        const auto& pp = authW.stadium->playerPhysics;
        double pAccel = (pp.acceleration > 0.001) ? pp.acceleration : 0.1;
        double pDamp  = (pp.damping > 0.5 && pp.damping < 1.0) ? pp.damping : 0.96;
        double bDamp  = (rBall.damping > 0.5 && rBall.damping < 1.0) ? rBall.damping : 0.99;
        double vMax   = pAccel / std::max(1.0 - pDamp, 1e-4);
        double mySpd  = std::hypot(rMeDisc.speed.x, rMeDisc.speed.y);
        double myR    = (rMeDisc.radius > 1.0) ? rMeDisc.radius : 14.0;
        double bR     = (rBall.radius > 1.0) ? rBall.radius : 7.6;

        if (!powerBlocked && mySpd >= vMax * 0.65 && mySpd < vMax * 1.28 &&
            realGap >= 22.0 && realGap <= 215.0) {
            double reqAcc = static_cast<double>(std::clamp(autoGoalAccuracy, 30, 100));
            Vec2 sp = rMeDisc.pos;
            Vec2 sv(rMeDisc.speed.x * 3.4, rMeDisc.speed.y * 3.4);
            Vec2 sg(-rMeDisc.speed.x * 0.026, -rMeDisc.speed.y * 0.026);
            Vec2 bp = rBall.pos;
            Vec2 bv = rBall.speed;
            Vec2 bg = rBall.gravity;
            int tmpB = 0;
            double tmpPost = 1e9;
            bool pathBlocked = false;
            bool foundSlideGoal = false;

            for (int t = 1; t <= 18; ++t) {
                sp.x += sv.x;
                sp.y += sv.y;
                sv.x = (sv.x + sg.x) * pDamp;
                sv.y = (sv.y + sg.y) * pDamp;

                bp.x += bv.x;
                bp.y += bv.y;
                bv.x = (bv.x + bg.x) * bDamp;
                bv.y = (bv.y + bg.y) * bDamp;
                bg.x *= 0.95;
                bg.y *= 0.95;
                resolveBallStaticCollisions(authW, rBall, bp, bv, tmpB, tmpPost);

                // Predict every opponent's trajectory: abort if we'd foul them OR if they intercept the ball first!
                double maxOppExtra = std::min(vMax * t, 0.5 * pAccel * t * t);
                for (const auto& op : authW.players) {
                    if (op.team == 0 || op.team == realMe->team) continue;
                    if (op.discIndex < 0 || op.discIndex >= (int)authW.discs.size()) continue;
                    const Disc& od = authW.discs[op.discIndex];
                    double oR = (od.radius > 1.0) ? od.radius : 14.0;
                    Vec2 oPred(od.pos.x + od.speed.x * t * 0.85, od.pos.y + od.speed.y * t * 0.85);
                    if (std::hypot(sp.x - oPred.x, sp.y - oPred.y) < myR + oR + 24.0) {
                        pathBlocked = true;
                        break;
                    }
                    double oppDistBall = std::hypot(bp.x - oPred.x, bp.y - oPred.y) - (oR + bR + 3.0);
                    if (oppDistBall <= maxOppExtra) {
                        pathBlocked = true;
                        break;
                    }
                }
                if (pathBlocked) break;

                if (std::hypot(bp.x - sp.x, bp.y - sp.y) - sumR < 3.98) {
                    double acc = evaluateAutoGoalAccuracy(authW, myPlayerId, realMe->team, sp, bp, bv, t);
                    if (acc >= reqAcc) {
                        foundSlideGoal = true;
                    }
                    break;
                }
            }

            if (foundSlideGoal) {
                if (slideReadyNow) {
                    rsMacroSlideTriggered = false;
                    rsMacroElapsedTicks = 0;
                    outMask &= ~16u;
                    return outMask;
                } else if (!rsMacroSlideTriggered && !rsMacroSprintTriggered && (outMask & 16u) == 0 && realGap >= 65.0) {
                    rsMacroSlideTriggered = true;
                    rsMacroElapsedTicks = 0;
                    outMask |= 16u;
                    return outMask;
                }
            }
        }
    }

    // 4c. Stealth Smart Auto-Save (0-Extrapolation, Zero Visuals, Faster Than Human Reaction Time!)
    // Completely invisible during normal play (only activates when an incoming ball is mathematically proven
    // to score into our OWN goal!). Two seamless layers:
    //   Layer 1: Frame-perfect t=0 & t=1 pre-armed fingertip save kick (uses the extra 4.0u kick reach,
    //            strictly zero own-goal guarantee via 45-tick post-kick bounce simulation).
    //   Layer 2: Zero-interference superhuman reflex dive (fires on tick 1 = 16.6ms vs 200ms human reaction
    //            ONLY when a proven goal-bound shot is heading past you while defending your box AND your
    //            current trajectory would concede, stopping instantaneously once saved!).
    if (autoSaveEnabled && (authW.matchState == 0 || authW.matchState == 1) && authW.pauseTickCounter == 0 &&
        realMe->team != 0 && authW.stadium && (!rsHelperEnabled || (!rsMacroSlideTriggered && !rsMacroSprintTriggered))) {
        const Goal* ownGoal = nullptr;
        for (const auto& g : authW.stadium->goals) {
            if (g.team == realMe->team) {
                ownGoal = &g;
                break;
            }
        }

        if (ownGoal) {
            double goalX = 0.5 * (ownGoal->p0.x + ownGoal->p1.x);
            double goalMinY = std::min(ownGoal->p0.y, ownGoal->p1.y);
            double goalMaxY = std::max(ownGoal->p0.y, ownGoal->p1.y);
            double goalCenterY = 0.5 * (goalMinY + goalMaxY);
            double goalHalfW = std::max(20.0, 0.5 * (goalMaxY - goalMinY));
            double inwardSign = (goalX > 0.0) ? -1.0 : 1.0;

            double bSpeed = std::hypot(rBall.speed.x, rBall.speed.y);
            double bTowardGoal = rBall.speed.x * (-inwardSign);

            // Fast exit if ball is slow or not heading toward our own goal (0% effect on normal play!)
            if (bSpeed >= 1.35 && bTowardGoal > 0.15) {
                const auto& pp = authW.stadium->playerPhysics;
                double pAccel     = (pp.acceleration > 0.001) ? pp.acceleration : 0.1;
                double pKickAccel = (pp.kickingAcceleration > 0.001) ? pp.kickingAcceleration : 0.07;
                double pDamp      = (pp.damping > 0.5 && pp.damping < 1.0) ? pp.damping : 0.96;
                double pKickDamp  = (pp.kickingDamping > 0.5 && pp.kickingDamping < 1.0) ? pp.kickingDamping : 0.96;
                double kickStr    = (pp.kickStrength > 0.5) ? pp.kickStrength : 5.0;
                double bDamp      = (rBall.damping > 0.5 && rBall.damping < 1.0) ? rBall.damping : 0.99;
                double bInvM      = (rBall.invMass > 0.01) ? rBall.invMass : 1.0;
                double myR        = (rMeDisc.radius > 1.0) ? rMeDisc.radius : 14.0;
                double bR         = (rBall.radius > 1.0) ? rBall.radius : 7.6;

                double postOffset = (std::abs(goalX) > 1000.0) ? 11.45 : 8.0;
                double postX = goalX + inwardSign * postOffset;
                double pitchHalfX = std::max(200.0, std::abs(postX));
                double boxDepth = pitchHalfX * 0.27;

                // Roll out 135 ticks BOTH unobstructed AND with our passive player disc (no kick)
                // to know for sure if the ball will actually score on us without intervention!
                // Uses realistic curved-ball gravity decay (~0.95/tick matches JJRS/LDC rotateBall *= 0.735 per 6 ticks).
                constexpr int kSaveRollTicks = 135;
                Vec2 saveBallPath[kSaveRollTicks + 1];
                saveBallPath[0] = rBall.pos;

                bool rawBallScores = false;
                bool passiveBallScores = false;
                double goalCrossY = goalCenterY;
                int tGoalCross = -1;
                bool crossesMyPlane = false;
                double myPlaneCrossY = goalCenterY;
                int tMyPlaneCross = -1;

                {
                    Vec2 sp = rBall.pos, sv = rBall.speed;
                    Vec2 curGrav = rBall.gravity;
                    int tmpB = 0; double tmpPC = 1e9;
                    for (int t = 1; t <= kSaveRollTicks; ++t) {
                        Vec2 prev = sp;
                        sp.x += sv.x; sp.y += sv.y;
                        sv.x = bDamp * (sv.x + curGrav.x);
                        sv.y = bDamp * (sv.y + curGrav.y);
                        curGrav.x *= 0.95; curGrav.y *= 0.95;
                        resolveBallStaticCollisions(authW, rBall, sp, sv, tmpB, tmpPC);
                        saveBallPath[t] = sp;

                        if (!crossesMyPlane) {
                            double dPrev = (prev.x - rMeDisc.pos.x) * inwardSign;
                            double dCur  = (sp.x - rMeDisc.pos.x) * inwardSign;
                            if (dPrev >= 0.0 && dCur <= 0.0) {
                                double frac = (dPrev - dCur > 1e-6) ? std::clamp(dPrev / (dPrev - dCur), 0.0, 1.0) : 0.0;
                                myPlaneCrossY = prev.y + (sp.y - prev.y) * frac;
                                tMyPlaneCross = t;
                                crossesMyPlane = true;
                            }
                        }
                        if (ownGoal->check(sp, prev)) {
                            double dPrev = (prev.x - goalX) * inwardSign;
                            double dCur  = (sp.x - goalX) * inwardSign;
                            double frac = (dPrev - dCur > 1e-6) ? std::clamp(dPrev / (dPrev - dCur), 0.0, 1.0) : 0.0;
                            goalCrossY = prev.y + (sp.y - prev.y) * frac;
                            tGoalCross = t;
                            rawBallScores = true;
                            break;
                        }
                        if (std::hypot(sv.x, sv.y) < 0.08) break;
                    }
                }

                if (rawBallScores) {
                    // Simulate WITH our passive player disc moving on current manual input (no kick)
                    double axM = ((outMask & 8) ? 1.0 : 0.0) - ((outMask & 4) ? 1.0 : 0.0);
                    double ayM = ((outMask & 2) ? 1.0 : 0.0) - ((outMask & 1) ? 1.0 : 0.0);
                    if (axM != 0.0 && ayM != 0.0) { axM *= 0.7071067811865475; ayM *= 0.7071067811865475; }

                    Vec2 bp = rBall.pos, bv = rBall.speed;
                    Vec2 curGrav = rBall.gravity;
                    Vec2 mp = rMeDisc.pos, mv = rMeDisc.speed;
                    int tmpB = 0; double tmpPC = 1e9;
                    int simLimit = std::min(kSaveRollTicks, tGoalCross + 25);
                    for (int t = 1; t <= simLimit; ++t) {
                        Vec2 prevB = bp;
                        if (axM != 0.0 || ayM != 0.0) { mv.x += axM * pAccel; mv.y += ayM * pAccel; }
                        mp.x += mv.x; mp.y += mv.y;
                        mv.x = pDamp * (mv.x + rMeDisc.gravity.x);
                        mv.y = pDamp * (mv.y + rMeDisc.gravity.y);

                        bp.x += bv.x; bp.y += bv.y;
                        bv.x = bDamp * (bv.x + curGrav.x);
                        bv.y = bDamp * (bv.y + curGrav.y);
                        curGrav.x *= 0.95; curGrav.y *= 0.95;

                        // Passive disc-disc collision between our player and the ball
                        if ((rMeDisc.cMask & rBall.cGroup) != 0 && (rMeDisc.cGroup & rBall.cMask) != 0) {
                            double ux = bp.x - mp.x, vy = bp.y - mp.y;
                            double dSq = ux * ux + vy * vy;
                            if (dSq > 0.0 && dSq <= sumR * sumR && (rBall.invMass + rMeDisc.invMass) > 0.0) {
                                double d = std::sqrt(dSq);
                                ux /= d; vy /= d;
                                double mr = rBall.invMass / (rBall.invMass + rMeDisc.invMass);
                                double ov = sumR - d;
                                bp.x += ux * ov * mr; bp.y += vy * ov * mr;
                                mp.x -= ux * ov * (1.0 - mr); mp.y -= vy * ov * (1.0 - mr);
                                double rv = ux * (bv.x - mv.x) + vy * (bv.y - mv.y);
                                if (rv < 0.0) {
                                    rv *= rBall.bCoef * rMeDisc.bCoef + 1.0;
                                    bv.x -= ux * mr * rv; bv.y -= vy * mr * rv;
                                    mv.x += ux * (1.0 - mr) * rv; mv.y += vy * (1.0 - mr) * rv;
                                }
                            }
                        }
                        resolveBallStaticCollisions(authW, rBall, bp, bv, tmpB, tmpPC);
                        if (ownGoal->check(bp, prevB)) {
                            passiveBallScores = true;
                            break;
                        }
                        if (std::hypot(bv.x, bv.y) < 0.08) break;
                    }

                    // INSTANT REFLEX AUTO-SAVE (Body-Block Only — NEVER Shoots!)
                    // Overrides wrong-way instinctual WASD for up to 1.0s (60 ticks) when:
                    //  1) Ball is mathematically proven to score in ownGoal with your current input (passiveBallScores)
                    //  2) Shot is heading in (bSpeed >= 1.5, tGoalCross in [2..80])
                    //  3) You are defending in/near your box AND the intercept is a short reaction move (<= 135u)
                    //  4) Stops instantaneously the moment the ball is blocked/deflected or 60 ticks elapse!
                    double myDepthFromGoal = (rMeDisc.pos.x - postX) * inwardSign;
                    if (!autoSaveReflexExhausted && passiveBallScores && bSpeed >= 1.5 && tGoalCross >= 2 && tGoalCross <= 80 &&
                        myDepthFromGoal > -18.0 && myDepthFromGoal < boxDepth * 1.30) {

                        double clampGoalMinY = goalMinY + myR + 1.0;
                        double clampGoalMaxY = goalMaxY - myR - 1.0;
                        double saveY = std::clamp(crossesMyPlane ? myPlaneCrossY : goalCrossY, clampGoalMinY, clampGoalMaxY);
                        int tAvail = (crossesMyPlane && tMyPlaneCross > 0) ? tMyPlaneCross : tGoalCross;

                        // Confirm we are the primary saver on our team (don't pull outfielders when GK is closer)
                        double myDistToGoalCross = std::hypot(rMeDisc.pos.x - postX, rMeDisc.pos.y - goalCrossY);
                        bool isPrimarySaver = true;
                        for (const auto& tm : authW.players) {
                            if (tm.team != realMe->team || tm.id == myPlayerId) continue;
                            if (tm.discIndex < 0 || tm.discIndex >= (int)authW.discs.size()) continue;
                            const Disc& tmD = authW.discs[tm.discIndex];
                            double tmDepth = (tmD.pos.x - postX) * inwardSign;
                            if (tmDepth < myDepthFromGoal - 18.0 &&
                                std::hypot(tmD.pos.x - postX, tmD.pos.y - goalCrossY) + 18.0 < myDistToGoalCross) {
                                isPrimarySaver = false;
                                break;
                            }
                        }

                        if (isPrimarySaver) {
                            constexpr double kMaxReflexDist = 135.0; // Short reaction lunge only (never drags you far!)
                            double reachMargin = myR + bR - 1.0;     // Solid body-block contact (no kick!)
                            auto solve1D = [&](double pos, double vel, double target) -> int {
                                double brakeP = pos, v = vel;
                                int bDir = (v > 0.0) ? -1 : ((v < 0.0) ? 1 : 0);
                                if (bDir != 0) {
                                    for (int s = 0; s < 80; ++s) {
                                        double nv = v + bDir * pAccel;
                                        if ((v > 0.0 && nv <= 0.0) || (v < 0.0 && nv >= 0.0)) break;
                                        v = nv; brakeP += v; v *= pDamp;
                                    }
                                }
                                if (std::abs(target - pos) <= 1.8 && std::abs(vel) <= pAccel * 1.4) return 0;
                                if (vel > 0.05) {
                                    if (target > brakeP + 0.8) return 1;
                                    if (target < brakeP - 0.8) return -1;
                                    return 0;
                                } else if (vel < -0.05) {
                                    if (target < brakeP - 0.8) return -1;
                                    if (target > brakeP + 0.8) return 1;
                                    return 0;
                                }
                                return (target > pos + 1.8) ? 1 : ((target < pos - 1.8) ? -1 : 0);
                            };

                            // Option A: Pure vertical reflex dive on current X-plane (100% Y accel!)
                            bool usePureVertical = false;
                            int tReachVert = 999;
                            if (crossesMyPlane && tMyPlaneCross > 0) {
                                double yDiff = saveY - rMeDisc.pos.y;
                                if (std::abs(yDiff) <= kMaxReflexDist) {
                                    double neededDist = std::max(0.0, std::abs(yDiff) - reachMargin);
                                    int dirY = (yDiff > 0.0) ? 1 : -1;
                                    double simY = 0.0, simV = rMeDisc.speed.y * dirY;
                                    if (neededDist <= 0.0) {
                                        tReachVert = 0;
                                    } else {
                                        for (int t = 1; t <= tMyPlaneCross + 2; ++t) {
                                            simV += pAccel;
                                            simY += simV;
                                            simV *= pDamp;
                                            if (simY >= neededDist) { tReachVert = t; break; }
                                        }
                                    }
                                    if (tReachVert <= tMyPlaneCross + 1) {
                                        usePureVertical = true;
                                    }
                                }
                            }

                            if (usePureVertical) {
                                if (isNewTick) {
                                    autoSaveReflexTicks++;
                                    if (autoSaveReflexTicks >= 60) autoSaveReflexExhausted = true;
                                }
                                int needY = solve1D(rMeDisc.pos.y, rMeDisc.speed.y, saveY);
                                outMask &= ~15u; // Override wrong-way instinctual WASD cleanly!
                                if (needY < 0) outMask |= 1u;
                                else if (needY > 0) outMask |= 2u;
                                return outMask;
                            }

                            // Option B: Short-range 2D Diagonal Reflex Intercept (<= 135u)
                            bool foundDiagSave = false;
                            Vec2 diagTarget(postX + inwardSign * (myR + 2.0), std::clamp(goalCrossY, clampGoalMinY, clampGoalMaxY));
                            int tStart = std::max(2, crossesMyPlane ? tMyPlaneCross : 2);
                            for (int t = tStart; t <= tGoalCross; ++t) {
                                Vec2 bp = (t < tGoalCross)
                                    ? saveBallPath[t]
                                    : Vec2(postX + inwardSign * (myR * 0.5), std::clamp(goalCrossY, clampGoalMinY, clampGoalMaxY));
                                double dx = bp.x - rMeDisc.pos.x;
                                double dy = bp.y - rMeDisc.pos.y;
                                double dist = std::hypot(dx, dy);
                                if (dist > kMaxReflexDist) continue;
                                double needD = std::max(0.0, dist - reachMargin);
                                if (needD <= 0.0) {
                                    diagTarget = bp;
                                    foundDiagSave = true;
                                    break;
                                }
                                double nx = dx / dist, ny = dy / dist;
                                double simPos = 0.0, simV = rMeDisc.speed.x * nx + rMeDisc.speed.y * ny;
                                for (int s = 1; s <= t + 2; ++s) {
                                    simV += pAccel;
                                    simPos += simV;
                                    simV *= pDamp;
                                    if (simPos >= needD) {
                                        diagTarget = bp;
                                        foundDiagSave = true;
                                        break;
                                    }
                                }
                                if (foundDiagSave) break;
                            }

                            if (foundDiagSave) {
                                if (isNewTick) {
                                    autoSaveReflexTicks++;
                                    if (autoSaveReflexTicks >= 60) autoSaveReflexExhausted = true;
                                }
                                int needX = solve1D(rMeDisc.pos.x, rMeDisc.speed.x, diagTarget.x);
                                int needY = solve1D(rMeDisc.pos.y, rMeDisc.speed.y, diagTarget.y);
                                outMask &= ~15u; // Override wrong-way instinctual WASD cleanly!
                                if (needY < 0) outMask |= 1u;
                                else if (needY > 0) outMask |= 2u;
                                if (needX < 0) outMask |= 4u;
                                else if (needX > 0) outMask |= 8u;
                                return outMask;
                            }

                            // Option C: EMERGENCY SLIDE SAVE!
                            // Ball is 100% going in and normal movement CANNOT reach it in time ->
                            // if Real Soccer Slide is off cooldown and there's time to charge 👟 (tGoalCross >= 24),
                            // steer toward the goal-line intercept and trigger an emergency slide!
                            if (rsHelperEnabled && rsCooldownRemainingMs <= 0.0f && !rsMacroSlideTriggered &&
                                !rsMacroSprintTriggered && rsDoubleSlideStage == 0 && tGoalCross >= 24) {
                                Vec2 emTarget(postX + inwardSign * (myR * 0.5), std::clamp(goalCrossY, clampGoalMinY, clampGoalMaxY));
                                double emDist = std::hypot(emTarget.x - rMeDisc.pos.x, emTarget.y - rMeDisc.pos.y);
                                if (emDist <= 260.0) {
                                    int needX = solve1D(rMeDisc.pos.x, rMeDisc.speed.x, emTarget.x);
                                    int needY = solve1D(rMeDisc.pos.y, rMeDisc.speed.y, emTarget.y);
                                    outMask &= ~15u;
                                    if (needY < 0) outMask |= 1u;
                                    else if (needY > 0) outMask |= 2u;
                                    if (needX < 0) outMask |= 4u;
                                    else if (needX > 0) outMask |= 8u;
                                    triggerSlideMacro();
                                    outMask |= 16u;
                                    return outMask;
                                }
                            }
                        }
                    } else if (!passiveBallScores) {
                        autoSaveReflexTicks = 0;
                        autoSaveReflexExhausted = false;
                    }
                } else {
                    autoSaveReflexTicks = 0;
                    autoSaveReflexExhausted = false;
                }
            } else {
                autoSaveReflexTicks = 0;
                autoSaveReflexExhausted = false;
            }
        }
    }

    // 5. If fake shot cooldown is active (> 0):
    // The user has faked (or shot) recently.
    if (fakeShotCooldownRemainingTicks > 0) {
        isFakeShooting = false;
        // Post-shot 100% full-speed protection: during server kick cooldown, holding kick (16u)
        // cannot kick the ball anyway and ONLY triggers HaxBall's 70% kickingAcceleration slowdown!
        bool chargingRsPower = (rsHelperEnabled && rsRoomDetected && rsManualKickTicks > 4);
        if (!chargingRsPower && (realMe->kickCooldown > 0 || realMe->kickRateCounter < 0)) {
            outMask &= ~16u;
            return outMask;
        }
        // Never block or clear user's manual spacebar kick when able to kick!
        if ((manualKeyMask & 16u) == 0 && realGap <= 25.0) {
            outMask &= ~16u;
        }
        if ((manualKeyMask & 16u) != 0) {
            return outMask; // Keep user's manual kick!
        }
        return outMask;
    }

    // 5b. Global Post-Shot 100% Full-Speed Guard:
    // Whenever server kickCooldown > 0 or kickRateCounter < 0, HaxBall rejects kicks anyway,
    // so stripping bit 16u prevents the 70% kickingAcceleration slowdown after every shot!
    if ((outMask & 16u) != 0 && (realMe->kickCooldown > 0 || realMe->kickRateCounter < 0)) {
        bool chargingRsPower = (rsHelperEnabled && rsRoomDetected && rsManualKickTicks > 4);
        if (!chargingRsPower) {
            outMask &= ~16u;
        }
    }

    // 7. If you are on the ball on the 0ms server (realGap <= 4.0u):
    // ALWAYS allow normal shooting with Spacebar / X when not on cooldown!
    if (realGap <= 4.0) {
        isFakeShooting = false;
        rsManualKickTicks = 0;
        if (rsCurrentState != RSSuperpowerState::None) {
            rsCurrentState = RSSuperpowerState::None;
            rsChargeProgress = 0.0f;
        }
        if ((manualKeyMask & 16) != 0) {
            // Real kick executed on the ball!
            // Start cooldown so receding ball doesn't trigger an immediate fake shot
            int cooldownTicks = std::max(2, static_cast<int>(std::round(std::clamp(fakeShotIntervalMs, 50, 1000) / 16.6667)));
            fakeShotCooldownRemainingTicks = cooldownTicks;
            return outMask;
        }
        return outMask;
    }

    // 6. Manual Kick Holding away from ball for Real Soccer superpowers
    if (rsHelperEnabled && (rsRoomDetected || rsManualKickTicks > 0 || (manualKeyMask & 16u) != 0)) {
        if ((manualKeyMask & 16u) != 0) {
            rsManualKickTicks++;
            if (rsCurrentState == RSSuperpowerState::None) {
                rsCurrentState = RSSuperpowerState::Charging;
            }
        } else if (rsManualKickTicks > 0) {
            if (rsCurrentState == RSSuperpowerState::SlideReady || rsCurrentState == RSSuperpowerState::SprintReady) {
                rsCooldownRemainingMs = 18000.0f; // 18 seconds shared cooldown for either power
            }
            rsManualKickTicks = 0;
            rsCurrentState = RSSuperpowerState::None;
        }
    }

    if (!fakeShotEnabled) {
        return outMask;
    }

    // Never interfere with active match pause/goal celebration, manual kick holds, or kick cooldown
    if ((authW.matchState != 0 && authW.matchState != 1) || authW.pauseTickCounter > 0) {
        return outMask;
    }
    if ((manualKeyMask & 16u) != 0 || (lastSentMask & 16u) != 0 || realMe->isKicking) {
        return outMask;
    }
    if (realMe->kickCooldown > 0 || realMe->kickRateCounter < 0) {
        return outMask;
    }

    // Intelligent Zero-Halo Fake Shot (Speed-Adaptive, Opponent-Distance-Independent, Zero Accidental Kicks):
    // 1) Runs exact Haxball-order physics from 0ms real state (authW) with kickingAcceleration & wall/post collisions.
    // 2) Enforces strict multi-tick zero-accidental-kick safety (t=0 AND t=1 under both kicking accel, full accel,
    //    worst-case user direction reversal, and nearby other-player deflection guard).
    // 3) Waits for the exact razor-edge last safe tick where opponent extrapolation crosses gap < 4.0u on tick t=2
    //    (or t=3 right before t=2 becomes unsafe). Because Haxball clears isKicking = false on that ghost-kick tick,
    //    high-extrap opponents see a full-power ghost launch with ZERO white halo, while local halo is also suppressed!
    double relSpeedMag = std::hypot(rBall.speed.x - rMeDisc.speed.x, rBall.speed.y - rMeDisc.speed.y);
    double maxEvalGap = std::clamp(18.0 + relSpeedMag * 4.5, 18.0, 65.0);
    if (realGap > maxEvalGap) {
        return outMask;
    }

    const auto& pp = authW.stadium ? authW.stadium->playerPhysics : PlayerPhysics{};
    double pAccel     = (pp.acceleration > 0.001) ? pp.acceleration : 0.1;
    double pKickAccel = (pp.kickingAcceleration > 0.001) ? pp.kickingAcceleration : 0.07;
    double pDamp      = (pp.damping > 0.5 && pp.damping < 1.0) ? pp.damping : 0.96;
    double pKickDamp  = (pp.kickingDamping > 0.5 && pp.kickingDamping < 1.0) ? pp.kickingDamping : 0.96;
    double bDamp      = (rBall.damping > 0.5 && rBall.damping < 1.0) ? rBall.damping : 0.99;

    double ax = ((outMask & 8) ? 1.0 : 0.0) - ((outMask & 4) ? 1.0 : 0.0);
    double ay = ((outMask & 2) ? 1.0 : 0.0) - ((outMask & 1) ? 1.0 : 0.0);
    if (ax != 0.0 && ay != 0.0) { ax *= 0.7071067811865475; ay *= 0.7071067811865475; }

    // Check if another player is right on the ball (could kick/deflect it straight into us on t=0)
    bool otherPlayerNearBall = false;
    for (const auto& op : authW.players) {
        if (op.id == myPlayerId || op.discIndex < 0 || op.discIndex >= (int)authW.discs.size()) continue;
        const Disc& oD = authW.discs[op.discIndex];
        double oGap = std::hypot(rBall.pos.x - oD.pos.x, rBall.pos.y - oD.pos.y) - (rBall.radius + oD.radius);
        if (oGap < 5.5) {
            otherPlayerNearBall = true;
            break;
        }
    }

    // Hard t=0 safety gate
    double minGap0 = otherPlayerNearBall ? 5.15 : 4.25;
    if (realGap < minGap0) {
        return outMask;
    }

    // Exact Haxball-order multi-tick check under BOTH kicking accel (normal arrival) AND full accel (late press arrival)
    auto stepPlayerExact = [](Vec2& pos, Vec2& vel, double inX, double inY, double acc, double damp, const Vec2& grav) {
        if (inX != 0.0 || inY != 0.0) {
            vel.x += inX * acc;
            vel.y += inY * acc;
        }
        pos.x += vel.x;
        pos.y += vel.y;
        vel.x = damp * (vel.x + grav.x);
        vel.y = damp * (vel.y + grav.y);
    };

    auto stepBallExact = [&](Vec2& pos, Vec2& vel) {
        pos.x += vel.x;
        pos.y += vel.y;
        vel.x = bDamp * (vel.x + rBall.gravity.x);
        vel.y = bDamp * (vel.y + rBall.gravity.y);
        if (authW.stadium) {
            int tmpB = 0;
            double tmpPC = 1e9;
            resolveBallStaticCollisions(authW, rBall, pos, vel, tmpB, tmpPC);
        }
    };

    // Normal-accel t=1 (worst case if press packet arrives 1 tick late on real server)
    Vec2 normP1 = rMeDisc.pos;
    Vec2 normPV1 = rMeDisc.speed;
    stepPlayerExact(normP1, normPV1, ax, ay, pAccel, pDamp, rMeDisc.gravity);
    Vec2 bPos1Check = rBall.pos;
    Vec2 bVel1Check = rBall.speed;
    stepBallExact(bPos1Check, bVel1Check);
    double gap1Normal = std::hypot(bPos1Check.x - normP1.x, bPos1Check.y - normP1.y) - sumR;

    // Exact forward rollout under kicking physics (t = 1 .. 8)
    Vec2 curP = rMeDisc.pos;
    Vec2 curPV = rMeDisc.speed;
    Vec2 curB = rBall.pos;
    Vec2 curBV = rBall.speed;

    double gap1Kick = 999.0;
    double gap2Kick = 999.0;
    double gap3Kick = 999.0;
    int firstGhostKickTick = -1;

    for (int t = 1; t <= 8; ++t) {
        stepPlayerExact(curP, curPV, ax, ay, pKickAccel, pKickDamp, rMeDisc.gravity);
        stepBallExact(curB, curBV);

        double g = std::hypot(curB.x - curP.x, curB.y - curP.y) - sumR;
        if (t == 1) gap1Kick = g;
        if (t == 2) gap2Kick = g;
        if (t == 3) gap3Kick = g;
        if (t >= 2 && g < 3.98 && firstGhostKickTick < 0) {
            firstGhostKickTick = t;
            break;
        }
    }

    // Bulletproof t=1 accidental-kick shield:
    // Guarantees zero accidental real kicks even under 1-tick network jitter OR sudden direction reversal!
    double minGap1Kick = otherPlayerNearBall ? 4.68 : 4.18;
    double minGap1Normal = otherPlayerNearBall ? 4.58 : 4.14;
    double worstCaseGap1 = std::min(gap1Kick, gap1Normal) - pAccel;
    if (gap1Kick < minGap1Kick || gap1Normal < minGap1Normal || worstCaseGap1 < 4.06) {
        return outMask;
    }

    // Adaptive Razor-Edge Zero-Halo Trigger Window:
    // 1) Fires on tick t=0 when extrapolation crosses < 4.0u on tick t=2 (baits >= 33ms extrapolation with ZERO halo!)
    // 2) Fires when firstGhostKickTick == 3 right before t=1 becomes unsafe on the next tick (gap2Kick < minGap1Kick + 0.45)
    // 3) Fires during close-control dribbling/angling near the ball (realGap <= 5.8u & firstGhostKickTick in [3..5] & gap2Kick < 4.85)
    // 4) When Extended Fake Shot is ON: can also start earlier (firstGhostKickTick in [3..7]) and auto-compute
    //    the longest safe multi-tick hold duration based on current physics (capped at 5 extra ticks = 6 ticks total)!
    bool optimalZeroHaloWindow =
        (firstGhostKickTick == 2) ||
        (firstGhostKickTick == 3 && gap2Kick < (minGap1Kick + 0.45)) ||
        (firstGhostKickTick >= 3 && firstGhostKickTick <= 5 && realGap <= 5.80 && gap2Kick < 4.85) ||
        (fakeShotExtendEnabled && firstGhostKickTick >= 3 && firstGhostKickTick <= 7);

    if (optimalZeroHaloWindow) {
        // Trigger clean zero-halo fake shot (1-tick pulse, or auto-extended multi-tick hold when enabled!)
        isFakeShooting = true;
        activeKickPulseTick = simTick;
        suppressHaloReleaseTicks = 2; // Suppress self halo across pulse tick + release tick
        suppressLocalKickHalo = true;

        int extraHoldTicks = 0;
        if (fakeShotExtendEnabled) {
            if (fakeShotExtendTicks > 0) {
                extraHoldTicks = std::clamp(fakeShotExtendTicks, 1, 15);
            } else if (firstGhostKickTick >= 3) {
                // Auto-find longest safe hold: can safely hold up to (firstGhostKickTick - 2) extra ticks
                extraHoldTicks = std::clamp(firstGhostKickTick - 2, 0, 5);
            }
        }

        if (extraHoldTicks > 0) {
            fakeShotHoldRemainingTicks = extraHoldTicks;
            fakeShotJustPulsed = false;
        } else {
            fakeShotHoldRemainingTicks = 0;
            fakeShotJustPulsed = true;
        }

        int cooldownTicks = std::max(2, static_cast<int>(std::round(std::clamp(fakeShotIntervalMs, 50, 1000) / 16.6667)));
        fakeShotCooldownRemainingTicks = cooldownTicks;
        outMask |= 16u;
        return outMask;
    } else {
        isFakeShooting = false;
        // Only clear kick bit if the user isn't manually pressing Kick!
        if ((manualKeyMask & 16u) == 0) {
            outMask &= ~16u;
        }
    }

    return outMask;
}

uint32_t TacticalAssistant::computePenaltyGkInput(const World& authW, uint32_t gkPlayerId) const {
    if (!authW.hasMatch || !authW.stadium || authW.discs.empty()) return 0u;
    const Player* gkPl = authW.getPlayer(gkPlayerId);
    if (!gkPl || gkPl->team == 0 || gkPl->discIndex < 0 || gkPl->discIndex >= (int)authW.discs.size()) return 0u;

    const Disc& gkDisc = authW.discs[gkPl->discIndex];
    const Disc& ball = authW.discs[0];

    // Pick whichever goal is CLOSEST to the GK (in LDC/JJRS penalty shootouts, both Red and Blue
    // defend the right goal — never run across the pitch to the opposite team's normal goal!)
    const Goal* ownGoal = nullptr;
    double bestGoalDist = 1e9;
    for (const auto& g : authW.stadium->goals) {
        double gx = 0.5 * (g.p0.x + g.p1.x);
        double gy = 0.5 * (g.p0.y + g.p1.y);
        double d = std::hypot(gkDisc.pos.x - gx, gkDisc.pos.y - gy);
        if (d < bestGoalDist) {
            bestGoalDist = d;
            ownGoal = &g;
        }
    }
    if (!ownGoal) return 0u;
    const auto& pp = authW.stadium->playerPhysics;
    double pAccel = (pp.acceleration > 0.001) ? pp.acceleration : 0.1;
    double pDamp  = (pp.damping > 0.5 && pp.damping < 1.0) ? pp.damping : 0.96;
    double bDamp  = (ball.damping > 0.5 && ball.damping < 1.0) ? ball.damping : 0.99;
    double gkR    = (gkDisc.radius > 1.0) ? gkDisc.radius : 14.0;
    double bR     = (ball.radius > 1.0) ? ball.radius : 7.6;

    double goalX = 0.5 * (ownGoal->p0.x + ownGoal->p1.x);
    double goalMinY = std::min(ownGoal->p0.y, ownGoal->p1.y);
    double goalMaxY = std::max(ownGoal->p0.y, ownGoal->p1.y);
    double goalCenterY = 0.5 * (goalMinY + goalMaxY);
    double goalHalfW = 0.5 * (goalMaxY - goalMinY);
    double inwardSign = (goalX > 0.0) ? -1.0 : 1.0; // Points from own goal into the pitch

    // Optimal GK standing X: on LDC RS (|goalX| ~ 1161.45), stand right on the goal line (x = ±1150);
    // on smaller maps, stand right on the goal line.
    double standOffset = (std::abs(goalX) > 1000.0) ? 11.45 : (gkR + 2.0);
    double gkLineX = goalX + inwardSign * standOffset;

    double postMargin = gkR + 3.0;
    double clampMinY = goalMinY + postMargin;
    double clampMaxY = goalMaxY - postMargin;
    if (clampMinY > clampMaxY) {
        clampMinY = clampMaxY = goalCenterY;
    }

    // Exact 1D bang-bang time-optimal controller with zero overshoot
    auto decideAxis = [&](double pos, double vel, double target, double deadzone) -> int {
        double err = target - pos;
        if (std::abs(err) <= deadzone && std::abs(vel) <= pAccel * 1.4) {
            return 0;
        }
        // Compute exact stopping position under full reverse braking
        double brakePos = pos;
        double v = vel;
        int brakeDir = (v > 0.0) ? -1 : ((v < 0.0) ? 1 : 0);
        if (brakeDir != 0) {
            for (int step = 0; step < 80; ++step) {
                double nextV = v + brakeDir * pAccel;
                if ((v > 0.0 && nextV <= 0.0) || (v < 0.0 && nextV >= 0.0)) {
                    break;
                }
                v = nextV;
                brakePos += v;
                v *= pDamp;
            }
        }
        if (vel > 0.05) {
            if (target > brakePos + 0.75) return 1;
            if (target < brakePos - 0.75) return -1;
            return 0;
        } else if (vel < -0.05) {
            if (target < brakePos - 0.75) return -1;
            if (target > brakePos + 0.75) return 1;
            return 0;
        }
        if (err > deadzone) return 1;
        if (err < -deadzone) return -1;
        return 0;
    };

    double ballSpeed = std::hypot(ball.speed.x, ball.speed.y);
    double ballTowardGoalVel = ball.speed.x * (-inwardSign); // > 0 means heading toward own goal

    double targetX = gkLineX;
    double targetY = goalCenterY;
    bool urgentDive = false;
    bool rushClear = false;

    // -------------------------------------------------------------------------
    // STAGE 2: BALL IN FLIGHT TOWARD OWN GOAL -> Instant 1-Tick Exact Intercept
    // -------------------------------------------------------------------------
    if (ballTowardGoalVel > 0.45 && ballSpeed > 0.75) {
        Vec2 simPos = ball.pos;
        Vec2 simVel = ball.speed;
        bool foundCross = false;
        double crossY = ball.pos.y;
        int crossTick = 0;
        int tmpBounces = 0;
        double tmpPostClear = 1e9;

        double planeX = gkDisc.pos.x;
        // If GK is slightly behind or ahead of gkLineX, aim intercept at GK's actual X plane
        // (unless ball is already past GK, then intercept at goal line)
        bool ballAlreadyPastGk = ((simPos.x - planeX) * inwardSign < 0.0);
        if (ballAlreadyPastGk) {
            planeX = goalX;
        }

        for (int t = 1; t <= 120; ++t) {
            Vec2 prevPos = simPos;
            simPos.x += simVel.x;
            simPos.y += simVel.y;
            simVel.x = bDamp * (simVel.x + ball.gravity.x);
            simVel.y = bDamp * (simVel.y + ball.gravity.y);
            resolveBallStaticCollisions(authW, ball, simPos, simVel, tmpBounces, tmpPostClear);

            // Check if segment prevPos -> simPos crossed planeX heading toward own goal
            double dPrev = (prevPos.x - planeX) * inwardSign;
            double dCur  = (simPos.x - planeX) * inwardSign;
            if (dPrev >= 0.0 && dCur <= 0.0) {
                double denom = dPrev - dCur;
                double frac = (denom > 1e-6) ? std::clamp(dPrev / denom, 0.0, 1.0) : 0.0;
                crossY = prevPos.y + (simPos.y - prevPos.y) * frac;
                crossTick = t;
                foundCross = true;
                break;
            }
            if (std::hypot(simVel.x, simVel.y) < 0.08) break;
        }

        if (foundCross) {
            // Only chase shots near the goal frame (ignore shots flying far wide)
            if (std::abs(crossY - goalCenterY) <= goalHalfW + 65.0) {
                targetY = std::clamp(crossY, clampMinY, clampMaxY);
                urgentDive = true;

                // If shot is slow/medium and we're already lined up on Y, step out slightly to cut angle & clear
                double distToBallX = (ball.pos.x - gkDisc.pos.x) * inwardSign;
                if (ballSpeed < 4.2 && distToBallX > 0.0 && distToBallX < 130.0 &&
                    std::abs(targetY - gkDisc.pos.y) < 10.0 && crossTick > 10) {
                    targetX = ball.pos.x;
                    rushClear = true;
                }
            }
        }
    } else {
        // -------------------------------------------------------------------------
        // STAGE 1: PRE-KICK INERTIA SHADOWING (Predict shot 3-5 ticks before kick!)
        // -------------------------------------------------------------------------
        const Disc* takerDisc = nullptr;
        double bestTakerDist = 1e9;
        for (const auto& op : authW.players) {
            if (op.team == 0 || op.team == gkPl->team) continue;
            if (op.discIndex < 0 || op.discIndex >= (int)authW.discs.size()) continue;
            const Disc& oD = authW.discs[op.discIndex];
            double d = std::hypot(ball.pos.x - oD.pos.x, ball.pos.y - oD.pos.y);
            if (d < bestTakerDist) {
                bestTakerDist = d;
                takerDisc = &oD;
            }
        }

        if (takerDisc) {
            double tR = (takerDisc->radius > 1.0) ? takerDisc->radius : gkR;
            double sumR = tR + bR;
            double takerGap = bestTakerDist - sumR;

            // Estimate ticks until kick contact under current momentum
            Vec2 projP = takerDisc->pos;
            Vec2 projV = takerDisc->speed;
            int tContact = 20;
            if (takerGap <= 4.0) {
                tContact = 0;
            } else {
                for (int t = 1; t <= 20; ++t) {
                    projP.x += projV.x;
                    projP.y += projV.y;
                    projV.x *= pDamp;
                    projV.y *= pDamp;
                    double g = std::hypot(ball.pos.x - projP.x, ball.pos.y - projP.y) - sumR;
                    if (g <= 4.0) {
                        tContact = t;
                        break;
                    }
                }
            }

            // Ray from a taker kick position through ball to GK's goal line
            auto projectRayToGkLine = [&](const Vec2& fromPos, double& outY) -> bool {
                Vec2 dir = safeNormalize(Vec2(ball.pos.x - fromPos.x, ball.pos.y - fromPos.y));
                if (dir.x * (-inwardSign) <= 0.08) return false;
                double s = (gkLineX - ball.pos.x) / dir.x;
                if (s < 0.0) return false;
                outY = std::clamp(ball.pos.y + dir.y * s, clampMinY, clampMaxY);
                return true;
            };

            // MINIMAX POINT-OF-NO-RETURN REACHABLE CONE:
            // Simulate BOTH extreme counterfactual futures for the taker over (tContact + 2) ticks:
            //   - Extreme A: taker slams MAX UP (ay = -1) right now (tries to switch shot downward)
            //   - Extreme B: taker slams MAX DOWN (ay = +1) right now (tries to switch shot upward)
            // The GK stands at the exact midpoint of [coneMinY, coneMaxY].
            // - While BOTH corners remain physically reachable (early fake / zig-zag), midpoint == 0 (dead center -> UNBAITABLE!).
            // - The exact tick the taker passes the Point of No Return (opposite corner becomes physically impossible),
            //   the cone collapses to the only reachable side and the GK commits cleanly!
            if (tContact <= 10 && takerGap <= 42.0) {
                int effTicks = tContact + 2; // +2 ticks safety margin in case taker brakes slightly to cut

                auto simCounterfactual = [&](double steerY) -> Vec2 {
                    Vec2 p = takerDisc->pos;
                    Vec2 v = takerDisc->speed;
                    for (int t = 0; t < effTicks; ++t) {
                        // Allow taker to cut vertically at full acceleration while continuing into the ball
                        v.y += steerY * pAccel;
                        p.x += v.x;
                        p.y += v.y;
                        v.x *= pDamp;
                        v.y *= pDamp;
                        double g = std::hypot(ball.pos.x - p.x, ball.pos.y - p.y) - sumR;
                        if (g <= 3.95 && t >= tContact - 1) break;
                    }
                    return p;
                };

                Vec2 pExtremeUp   = simCounterfactual(-1.0);
                Vec2 pExtremeDown = simCounterfactual(+1.0);

                double aimFromUp = clampMaxY;
                double aimFromDown = clampMinY;
                bool okUp   = projectRayToGkLine(pExtremeUp, aimFromUp);
                bool okDown = projectRayToGkLine(pExtremeDown, aimFromDown);

                if (okUp && okDown) {
                    double coneMinY = std::min(aimFromUp, aimFromDown);
                    double coneMaxY = std::max(aimFromUp, aimFromDown);
                    targetY = std::clamp(0.5 * (coneMinY + coneMaxY), clampMinY, clampMaxY);

                    // Only treat as urgent pre-kick lean once the cone has meaningfully collapsed (past point of no return)
                    double coneWidth = coneMaxY - coneMinY;
                    if (coneWidth < goalHalfW * 1.15 && tContact <= 4) {
                        urgentDive = true;
                    }
                } else if (okUp || okDown) {
                    double validAim = okUp ? aimFromUp : aimFromDown;
                    targetY = std::clamp(0.5 * (goalCenterY + validAim), clampMinY, clampMaxY);
                } else {
                    targetY = goalCenterY;
                }
            } else {
                // Taker is too far away (still has full freedom to fake either way) -> stay disciplined at center!
                targetY = goalCenterY;
            }
        }
    }

    // Compute Y axis first
    int iy = decideAxis(gkDisc.pos.y, gkDisc.speed.y, targetY, urgentDive ? 1.5 : 2.2);

    // CRITICAL HAXBALL PHYSICS RULE:
    // Diagonal input scales acceleration by 0.7071 (losing 29.3% vertical dive speed!).
    // During an urgent dive where we still need vertical movement (|targetY - y| > 7.5u),
    // forbid X input so 100% of acceleration goes into the vertical save!
    int ix = 0;
    double yErrAbs = std::abs(targetY - gkDisc.pos.y);
    if (!urgentDive || yErrAbs <= 7.5 || rushClear) {
        ix = decideAxis(gkDisc.pos.x, gkDisc.speed.x, targetX, rushClear ? 2.0 : 3.5);
    }

    uint32_t mask = 0u;
    if (iy < 0) mask |= 1u;      // Up
    else if (iy > 0) mask |= 2u; // Down
    if (ix < 0) mask |= 4u;      // Left
    else if (ix > 0) mask |= 8u; // Right

    // Safe Auto-Clear Kick on save contact (only kick if pushing ball AWAY from own goal!)
    double curDist = std::hypot(ball.pos.x - gkDisc.pos.x, ball.pos.y - gkDisc.pos.y);
    double curGap = curDist - (gkR + bR);
    if (curGap < 3.95 && gkPl->kickCooldown <= 0 && gkPl->kickRateCounter >= 0 && !gkPl->isKicking) {
        double clearDirX = (ball.pos.x - gkDisc.pos.x) / std::max(curDist, 1e-4);
        if (clearDirX * inwardSign > 0.15) {
            mask |= 16u;
        }
    }

    return mask;
}

uint32_t TacticalAssistant::computeSmartGkInput(const World& authW, uint32_t gkPlayerId) const {
    if (!authW.hasMatch || !authW.stadium || authW.discs.empty()) return 0u;
    const Player* gkPl = authW.getPlayer(gkPlayerId);
    if (!gkPl || gkPl->team == 0 || gkPl->discIndex < 0 || gkPl->discIndex >= (int)authW.discs.size()) return 0u;

    const Disc& gkDisc = authW.discs[gkPl->discIndex];
    const Disc& ball = authW.discs[0];

    // 1. Locate our team's defended goal (fallback to closest goal if team has none)
    const Goal* ownGoal = nullptr;
    for (const auto& g : authW.stadium->goals) {
        if (g.team == gkPl->team) {
            ownGoal = &g;
            break;
        }
    }
    if (!ownGoal) {
        double bestD = 1e9;
        for (const auto& g : authW.stadium->goals) {
            double gx = 0.5 * (g.p0.x + g.p1.x);
            double gy = 0.5 * (g.p0.y + g.p1.y);
            double d = std::hypot(gkDisc.pos.x - gx, gkDisc.pos.y - gy);
            if (d < bestD) { bestD = d; ownGoal = &g; }
        }
    }
    if (!ownGoal) return 0u;

    const auto& pp = authW.stadium->playerPhysics;
    double pAccel  = (pp.acceleration > 0.001) ? pp.acceleration : 0.1;
    double pDamp   = (pp.damping > 0.5 && pp.damping < 1.0) ? pp.damping : 0.96;
    double kickStr = (pp.kickStrength > 0.5) ? pp.kickStrength : 5.0;
    double bDamp   = (ball.damping > 0.5 && ball.damping < 1.0) ? ball.damping : 0.99;
    double bInvM   = (ball.invMass > 0.01) ? ball.invMass : 1.0;
    double gkR     = (gkDisc.radius > 1.0) ? gkDisc.radius : 14.0;
    double bR      = (ball.radius > 1.0) ? ball.radius : 7.6;
    double vMax    = pAccel / std::max(1.0 - pDamp, 1e-4);

    double goalX       = 0.5 * (ownGoal->p0.x + ownGoal->p1.x);
    double goalMinY    = std::min(ownGoal->p0.y, ownGoal->p1.y);
    double goalMaxY    = std::max(ownGoal->p0.y, ownGoal->p1.y);
    double goalCenterY = 0.5 * (goalMinY + goalMaxY);
    double goalHalfW   = std::max(20.0, 0.5 * (goalMaxY - goalMinY));
    double inwardSign  = (goalX > 0.0) ? -1.0 : 1.0; // Points from own goal into the pitch

    // Exact goalpost X (e.g. ±1150 on LDC RS where score line is ±1161.45)
    double postOffset = (std::abs(goalX) > 1000.0) ? 11.45 : 8.0;
    double postX = goalX + inwardSign * postOffset;
    double pitchHalfX = std::max(200.0, std::abs(postX));
    double boxDepth = pitchHalfX * 0.27;       // ~310u on LDC RS, ~150u on Big, ~100u on Classic
    double sixYardDepth = pitchHalfX * 0.105;  // ~120u on LDC RS, ~58u on Big, ~39u on Classic

    // Dynamic potential shot speed (accounts for LDC/JJRS powerball & teamplay invMass boosts up to ~2.9!)
    double potShotSpd = kickStr * bInvM;
    double powerFactor = std::clamp((potShotSpd - 6.0) / 8.5, 0.0, 1.0); // 0=normal, 1=full powerball (~14.5-16.4 u/t)
    double maxShotRange = (potShotSpd + 1.2) / std::max(1.0 - bDamp, 1e-4);

    double minStandX = postX + inwardSign * (gkR + 4.0);
    // Allow true HaxBall RS sweeper-keeper to cross midfield into opponent's half (up to 1.38x half) when safe!
    double maxStandX = postX + inwardSign * (pitchHalfX * 1.38);
    double clampMinY = goalMinY + gkR + 2.0;
    double clampMaxY = goalMaxY - gkR - 2.0;
    if (clampMinY > clampMaxY) clampMinY = clampMaxY = goalCenterY;

    // Exact 1D stopping-distance time-optimal bang-bang axis controller (zero overshoot)
    auto decideAxis = [&](double pos, double vel, double target, double deadzone) -> int {
        double err = target - pos;
        if (std::abs(err) <= deadzone && std::abs(vel) <= pAccel * 1.45) {
            return 0;
        }
        double brakePos = pos;
        double v = vel;
        int brakeDir = (v > 0.0) ? -1 : ((v < 0.0) ? 1 : 0);
        if (brakeDir != 0) {
            for (int step = 0; step < 80; ++step) {
                double nextV = v + brakeDir * pAccel;
                if ((v > 0.0 && nextV <= 0.0) || (v < 0.0 && nextV >= 0.0)) break;
                v = nextV;
                brakePos += v;
                v *= pDamp;
            }
        }
        if (vel > 0.05) {
            if (target > brakePos + 0.8) return 1;
            if (target < brakePos - 0.8) return -1;
            return 0;
        } else if (vel < -0.05) {
            if (target < brakePos - 0.8) return -1;
            if (target > brakePos + 0.8) return 1;
            return 0;
        }
        if (err > deadzone) return 1;
        if (err < -deadzone) return -1;
        return 0;
    };

    // Estimate ticks for a disc at (pPos, pVel) to reach targetPos within `margin`
    auto estimateTicksToReach = [&](const Vec2& pPos, const Vec2& pVel, const Vec2& tgt, double margin) -> double {
        double dist = std::hypot(tgt.x - pPos.x, tgt.y - pPos.y) - margin;
        if (dist <= 0.0) return 0.0;
        double nx = (tgt.x - pPos.x) / std::max(dist + margin, 1e-4);
        double ny = (tgt.y - pPos.y) / std::max(dist + margin, 1e-4);
        double vAlong = pVel.x * nx + pVel.y * ny;
        double pos = 0.0;
        double v = vAlong;
        for (int t = 1; t <= 120; ++t) {
            v += pAccel;
            pos += v;
            v *= pDamp;
            if (pos >= dist) return static_cast<double>(t);
        }
        return 120.0 + (dist - pos) / std::max(vMax, 1.0);
    };

    // 2. Survey ALL opponents and teammates for multi-opponent threat & sweeper awareness
    struct ThreatInfo {
        const Disc* disc = nullptr;
        uint32_t id = 0;
        double distToBall = 1e9;
        double gapToBall = 1e9;
        double ticksToBall = 1e9;
        double depthFromGoal = 1e9;
    };

    ThreatInfo primaryOpp{};
    double bestOppTicks = 1e9;
    double deepestOppDepth = pitchHalfX * 2.0; // Closest opponent to our own goal (cherry-picker guard)
    double bestTmTicks = 1e9;
    double bestTmDistToBall = 1e9;

    std::vector<const Disc*> boxOpponents;
    std::vector<const Disc*> allTeammates;

    for (const auto& p : authW.players) {
        if (p.team == 0 || p.id == gkPlayerId) continue;
        if (p.discIndex < 0 || p.discIndex >= (int)authW.discs.size()) continue;
        const Disc& d = authW.discs[p.discIndex];
        double r = (d.radius > 1.0) ? d.radius : gkR;
        double distB = std::hypot(ball.pos.x - d.pos.x, ball.pos.y - d.pos.y);
        double tReach = estimateTicksToReach(d.pos, d.speed, ball.pos, r + bR + 3.5);
        double depthG = (d.pos.x - postX) * inwardSign;

        if (p.team != gkPl->team) {
            if (depthG < deepestOppDepth) {
                deepestOppDepth = depthG;
            }
            if (tReach < bestOppTicks) {
                bestOppTicks = tReach;
                primaryOpp.disc = &d;
                primaryOpp.id = p.id;
                primaryOpp.distToBall = distB;
                primaryOpp.gapToBall = distB - (r + bR);
                primaryOpp.ticksToBall = tReach;
                primaryOpp.depthFromGoal = depthG;
            }
            if (depthG > -10.0 && depthG < boxDepth * 1.15 && std::abs(d.pos.y - goalCenterY) < goalHalfW * 2.1) {
                boxOpponents.push_back(&d);
            }
        } else {
            allTeammates.push_back(&d);
            if (tReach < bestTmTicks) bestTmTicks = tReach;
            if (distB < bestTmDistToBall) bestTmDistToBall = distB;
        }
    }

    // Identify secondary / back-post open runner (for cutbacks & crosses in 2v1 / 3v3 / RS!)
    bool hasOpenSecondaryRunner = false;
    double secondaryRunnerY = goalCenterY;
    double bestRunnerScore = -1e9;
    for (const Disc* oD : boxOpponents) {
        if (primaryOpp.disc && oD == primaryOpp.disc) continue;
        // Check if this runner is unmarked by our teammates
        double nearestTm = 1e9;
        for (const Disc* tmD : allTeammates) {
            double td = std::hypot(oD->pos.x - tmD->pos.x, oD->pos.y - tmD->pos.y);
            if (td < nearestTm) nearestTm = td;
        }
        double depthG = (oD->pos.x - postX) * inwardSign;
        if (nearestTm > 35.0 && depthG < boxDepth * 1.05 && std::abs(oD->pos.y - goalCenterY) <= goalHalfW * 1.35) {
            double score = (boxDepth - depthG) + std::min(nearestTm, 120.0);
            if (score > bestRunnerScore) {
                bestRunnerScore = score;
                hasOpenSecondaryRunner = true;
                secondaryRunnerY = std::clamp(oD->pos.y + oD->speed.y * 10.0, clampMinY, clampMaxY);
            }
        }
    }

    // 3. Exact Ball Rollout (140 ticks with full stadium wall, corner & post bounces!)
    constexpr int kRollTicks = 140;
    Vec2 rollPos[kRollTicks + 1];
    Vec2 rollVel[kRollTicks + 1];
    rollPos[0] = ball.pos;
    rollVel[0] = ball.speed;

    bool shotOnTarget = false;
    bool crossesGkPlane = false;
    double goalCrossY = goalCenterY;
    int tGoalCross = -1;
    double gkPlaneCrossY = goalCenterY;
    int tGkPlaneCross = -1;

    double ballSpeed = std::hypot(ball.speed.x, ball.speed.y);
    double ballTowardGoalVel = ball.speed.x * (-inwardSign);
    double gkActualX = gkDisc.pos.x;
    bool ballPastGk = ((ball.pos.x - gkActualX) * inwardSign < 0.0);

    {
        Vec2 sp = ball.pos;
        Vec2 sv = ball.speed;
        Vec2 curGrav = ball.gravity;
        int tmpB = 0;
        double tmpPC = 1e9;
        for (int t = 1; t <= kRollTicks; ++t) {
            Vec2 prev = sp;
            sp.x += sv.x;
            sp.y += sv.y;
            sv.x = bDamp * (sv.x + curGrav.x);
            sv.y = bDamp * (sv.y + curGrav.y);
            // LDC/JJRS curved shot gravity decays smoothly (~0.95/tick) rather than pulling forever
            curGrav.x *= 0.95;
            curGrav.y *= 0.95;
            resolveBallStaticCollisions(authW, ball, sp, sv, tmpB, tmpPC);
            rollPos[t] = sp;
            rollVel[t] = sv;

            // Check GK plane crossing heading toward own goal
            if (!crossesGkPlane && !ballPastGk) {
                double dPrev = (prev.x - gkActualX) * inwardSign;
                double dCur  = (sp.x - gkActualX) * inwardSign;
                if (dPrev >= 0.0 && dCur <= 0.0) {
                    double frac = (dPrev - dCur > 1e-6) ? std::clamp(dPrev / (dPrev - dCur), 0.0, 1.0) : 0.0;
                    gkPlaneCrossY = prev.y + (sp.y - prev.y) * frac;
                    tGkPlaneCross = t;
                    crossesGkPlane = true;
                }
            }

            // Check own goal / post line crossing
            if (!shotOnTarget) {
                if (ownGoal->check(sp, prev)) {
                    double dPrev = (prev.x - goalX) * inwardSign;
                    double dCur  = (sp.x - goalX) * inwardSign;
                    double frac = (dPrev - dCur > 1e-6) ? std::clamp(dPrev / (dPrev - dCur), 0.0, 1.0) : 0.0;
                    goalCrossY = prev.y + (sp.y - prev.y) * frac;
                    tGoalCross = t;
                    shotOnTarget = true;
                } else {
                    double dPrev = (prev.x - postX) * inwardSign;
                    double dCur  = (sp.x - postX) * inwardSign;
                    if (dPrev >= 0.0 && dCur <= 0.0) {
                        double frac = (dPrev - dCur > 1e-6) ? std::clamp(dPrev / (dPrev - dCur), 0.0, 1.0) : 0.0;
                        double cy = prev.y + (sp.y - prev.y) * frac;
                        if (std::abs(cy - goalCenterY) <= goalHalfW + 24.0) {
                            goalCrossY = cy;
                            tGoalCross = t;
                            shotOnTarget = true;
                        }
                    }
                }
            }
            if (std::hypot(sv.x, sv.y) < 0.06) {
                for (int k = t + 1; k <= kRollTicks; ++k) {
                    rollPos[k] = sp;
                    rollVel[k] = Vec2(0.0, 0.0);
                }
                break;
            }
        }
    }

    double targetX = minStandX;
    double targetY = goalCenterY;
    bool urgentDive = false;
    bool pureVerticalDive = false;
    bool sweepingBall = false;
    bool activelyDistributing = false;
    bool fullThrottle = false;      // Aggressive max-speed movement without premature braking!
    bool wantSlideSave = false;     // Emergency dive slide ONLY when physically unreachable on foot with time to charge
    bool wantEmergencySprint = false; // Emergency counterattack sprint ONLY when caught high on an empty-net break!
    double gkDepthNowGlobal = (gkDisc.pos.x - postX) * inwardSign;

    // -------------------------------------------------------------------------
    // SMART DISTRIBUTION PLANNER: TEAMPLAY PASSING FIRST, OPEN-LANE CLEAR FALLBACK
    // Evaluates ALL open teammates (forward + wide wingbacks) with hospital-pass guard
    // -------------------------------------------------------------------------
    bool hasOpenPassTarget = false;
    Vec2 bestPassTarget(0.0, 0.0);
    Vec2 bestPassNormal(inwardSign, 0.0);
    double bestPassScore = -1e9;
    double bestPassClearance = 0.0;
    {
        double kickImp = potShotSpd;
        for (const Disc* tmD : allTeammates) {
            double upfieldDelta = (tmD->pos.x - ball.pos.x) * inwardSign;
            double tmAbsY = std::abs(tmD->pos.y - goalCenterY);
            double tmDepth = (tmD->pos.x - postX) * inwardSign;
            // Allow upfield passes AND wide/lateral outlets to defenders & wingers (never backward into own net!)
            bool isWideOutlet = (tmAbsY > goalHalfW * 0.95 && upfieldDelta > -55.0 && tmDepth > gkR + 28.0);
            if (upfieldDelta < 22.0 && !isWideOutlet) continue;

            double rawDist = std::hypot(tmD->pos.x - ball.pos.x, tmD->pos.y - ball.pos.y);
            if (rawDist < 65.0 || rawDist > pitchHalfX * 1.15) continue;

            // Lead teammate's run based on actual ball kick speed
            double estTicks = std::clamp(rawDist / std::max(kickImp * 0.88, 2.5), 4.0, 32.0);
            Vec2 leadPos(tmD->pos.x + tmD->speed.x * estTicks * 0.78,
                         tmD->pos.y + tmD->speed.y * estTicks * 0.78);
            Vec2 passVec(leadPos.x - ball.pos.x, leadPos.y - ball.pos.y);
            double passLen = std::hypot(passVec.x, passVec.y);
            if (passLen < 55.0) continue;
            Vec2 passDir(passVec.x / passLen, passVec.y / passLen);
            if (passDir.x * inwardSign < (isWideOutlet ? -0.18 : 0.14)) continue;

            // Check every opponent for passing-lane interception AND receiver future pressure
            double minLaneClearance = 1e9;
            double receiverOppSpace = 1e9;
            bool laneBlocked = false;
            bool crossesOwnBoxCenter = (tmDepth < boxDepth * 0.85 && std::abs(leadPos.y - goalCenterY) < goalHalfW * 1.0 &&
                                        (ball.pos.y - goalCenterY) * (leadPos.y - goalCenterY) < 0.0);
            for (const auto& op : authW.players) {
                if (op.team == 0 || op.team == gkPl->team) continue;
                if (op.discIndex < 0 || op.discIndex >= (int)authW.discs.size()) continue;
                const Disc& oD = authW.discs[op.discIndex];

                Vec2 oAtArrive(oD.pos.x + oD.speed.x * estTicks * 0.65, oD.pos.y + oD.speed.y * estTicks * 0.65);
                double dRec = std::hypot(oAtArrive.x - leadPos.x, oAtArrive.y - leadPos.y);
                if (dRec < receiverOppSpace) receiverOppSpace = dRec;

                double proj = (oD.pos.x - ball.pos.x) * passDir.x + (oD.pos.y - ball.pos.y) * passDir.y;
                if (proj < 14.0 || proj > passLen * 0.96) continue;
                double tAtOpp = std::clamp(proj / std::max(kickImp * 0.92, 2.5), 0.0, 28.0);
                Vec2 oFut(oD.pos.x + oD.speed.x * tAtOpp * 0.70, oD.pos.y + oD.speed.y * tAtOpp * 0.70);
                double perp = std::abs((oFut.x - ball.pos.x) * (-passDir.y) + (oFut.y - ball.pos.y) * passDir.x);
                if (perp < minLaneClearance) minLaneClearance = perp;
                double blockThresh = gkR + bR + 13.0 + tAtOpp * 0.35 + (crossesOwnBoxCenter ? 26.0 : 0.0);
                if (perp < blockThresh) {
                    laneBlocked = true;
                    break;
                }
            }
            if (laneBlocked) continue;
            if (receiverOppSpace < 48.0 && upfieldDelta < 220.0) continue;

            // Compute exact velocity-compensated kick normal (for moving passes, this aims cleanly!)
            Vec2 candKn = computeVelocityCompensatedKickNormal(ball.speed, kickImp, passDir);
            if (candKn.x * inwardSign < -0.25) continue;

            double distScore = 110.0 - std::abs(passLen - 340.0) * 0.12;
            double spaceScore = std::min(receiverOppSpace, 220.0) * 0.50;
            double laneScore = std::min(minLaneClearance, 160.0) * 0.55;
            double progScore = std::clamp(upfieldDelta, -50.0, 500.0) * 0.18;
            double flankBonus = std::min(std::abs(leadPos.y - goalCenterY), 280.0) * 0.14;
            double openScore = laneScore + spaceScore + distScore + progScore + flankBonus;
            if (openScore > bestPassScore) {
                bestPassScore = openScore;
                bestPassClearance = minLaneClearance;
                hasOpenPassTarget = true;
                bestPassTarget = leadPos;
                bestPassNormal = candKn;
            }
        }
    }

    // Also compute the safest open-lane clearance direction (11-ray scan away from pressing opponents & own goal)
    Vec2 bestClearNormal(inwardSign, 0.0);
    double bestClearScore = -1e9;
    {
        double kickImp = potShotSpd;
        // Prefer clearing toward the safer/wider flank away from goal center when deep
        for (int i = -5; i <= 5; ++i) {
            double ang = static_cast<double>(i) * (0.24); // -69 deg to +69 deg around inwardSign
            Vec2 dir(inwardSign * std::cos(ang), std::sin(ang));
            Vec2 kn = computeVelocityCompensatedKickNormal(ball.speed, kickImp, dir);
            if (kn.x * inwardSign < 0.10) continue;

            double minOppClear = 240.0;
            bool blockedClose = false;
            for (const auto& op : authW.players) {
                if (op.team == 0 || op.team == gkPl->team) continue;
                if (op.discIndex < 0 || op.discIndex >= (int)authW.discs.size()) continue;
                const Disc& oD = authW.discs[op.discIndex];
                double proj = (oD.pos.x - ball.pos.x) * dir.x + (oD.pos.y - ball.pos.y) * dir.y;
                if (proj < 6.0 || proj > 260.0) continue;
                double tAt = std::clamp(proj / std::max(kickImp, 3.0), 0.0, 20.0);
                Vec2 oFut(oD.pos.x + oD.speed.x * tAt * 0.65, oD.pos.y + oD.speed.y * tAt * 0.65);
                double perp = std::abs((oFut.x - ball.pos.x) * (-dir.y) + (oFut.y - ball.pos.y) * dir.x);
                if (perp < minOppClear) minOppClear = perp;
                if (proj < 130.0 && perp < gkR + bR + 12.0) blockedClose = true;
            }
            // Prefer wide clearance on the ball's current side (never clear across the front of our own goal!)
            double sameSideBonus = ((ball.pos.y - goalCenterY) * dir.y >= 0.0) ? 26.0 : -14.0;
            double upfieldBonus = dir.x * inwardSign * 42.0;
            double score = std::min(minOppClear, 180.0) * 1.1 + upfieldBonus + sameSideBonus - (blockedClose ? 160.0 : 0.0);
            if (score > bestClearScore) {
                bestClearScore = score;
                bestClearNormal = kn;
            }
        }
    }

    // -------------------------------------------------------------------------
    // PRIORITY 1: LIVE SHOT / BANK-SHOT REBOUND SAVE INTERCEPT
    // -------------------------------------------------------------------------
    bool activeShotThreat = shotOnTarget ||
        (crossesGkPlane && ballTowardGoalVel > 0.75 && std::abs(gkPlaneCrossY - goalCenterY) <= goalHalfW + 45.0 && tGkPlaneCross <= 65);

    double rawBallDepth = (ball.pos.x - postX) * inwardSign;
    double curDistToBall = std::hypot(ball.pos.x - gkDisc.pos.x, ball.pos.y - gkDisc.pos.y);
    double tGkToBallNow = estimateTicksToReach(gkDisc.pos, gkDisc.speed, ball.pos, gkR + bR + 1.0);

    // Explicit Present + Future Danger Model:
    // Recognizes immediate pressing, opponent sprint-closing speed, box crowding, and deep-box danger!
    double oppClosingSpd = 0.0;
    if (primaryOpp.disc && primaryOpp.distToBall > 1e-3) {
        Vec2 toBall((ball.pos.x - primaryOpp.disc->pos.x) / primaryOpp.distToBall,
                    (ball.pos.y - primaryOpp.disc->pos.y) / primaryOpp.distToBall);
        oppClosingSpd = primaryOpp.disc->speed.x * toBall.x + primaryOpp.disc->speed.y * toBall.y;
    }
    // Immediate panic danger (opponent literally about to steal/tackle right now -> instant emergency clear!)
    // vs normal pressure (still take 0.2s to circle the ball tightly and AIM the pass to an open teammate!)
    bool panicTackle = (primaryOpp.disc && (primaryOpp.gapToBall < 24.0 || primaryOpp.ticksToBall <= 5.5));
    bool highDanger = activeShotThreat || panicTackle ||
        (primaryOpp.disc && (primaryOpp.distToBall < 85.0 || primaryOpp.ticksToBall < 10.5 ||
                             (oppClosingSpd > 1.5 && primaryOpp.distToBall < 130.0)));

    bool moderateDanger = highDanger ||
        (primaryOpp.disc && (primaryOpp.distToBall < 230.0 || primaryOpp.ticksToBall < 24.0)) ||
        (rawBallDepth < boxDepth * 1.15);

    bool underPassPressure = panicTackle || activeShotThreat;

    // ALWAYS prefer an aimed teammate pass over a blind clear unless facing an active shot or instant tackle with no clean lane!
    bool preferPassOverClear = hasOpenPassTarget && !activeShotThreat && (!panicTackle || bestPassClearance > 30.0);
    Vec2 desiredKickNormal = preferPassOverClear ? bestPassNormal : bestClearNormal;

    // Tight, High-Speed Tangential Ball-Circling Approach:
    // Hugs the ball closely (no wide shy swinging!) and whips cleanly around onto `-desiredKickNormal` at full speed!
    auto computeKickApproachTarget = [&](const Vec2& ballPt, double& outX, double& outY) {
        Vec2 kn = safeNormalize(desiredKickNormal, Vec2(inwardSign, 0.0));
        double contactR = gkR + bR + 1.0;
        Vec2 ideal(ballPt.x - kn.x * contactR, ballPt.y - kn.y * contactR);

        Vec2 gkRel(gkDisc.pos.x - ballPt.x, gkDisc.pos.y - ballPt.y);
        double distNow = std::hypot(gkRel.x, gkRel.y);
        double along = gkRel.x * kn.x + gkRel.y * kn.y; // negative = already behind ball on kick side!
        double perpSigned = gkRel.x * (-kn.y) + gkRel.y * kn.x;

        if (along <= -contactR * 0.55) {
            // Already behind the ball -> drive straight into the exact strike point!
            outX = ideal.x;
            outY = ideal.y;
        } else if (distNow < 110.0) {
            // Side or front of ball -> tight tangential whip around the ball (hugging close at +6.5u, NOT shying wide!)
            double side = (std::abs(perpSigned) > 3.0) ? ((perpSigned > 0.0) ? 1.0 : -1.0)
                                                       : ((ballPt.y > goalCenterY) ? -1.0 : 1.0);
            double tightR = gkR + bR + 6.5;
            Vec2 radial = safeNormalize(gkRel, Vec2(-kn.y * side, kn.x * side));
            // Tangent pointing from current angle around the ball toward `ideal` (-kn)
            Vec2 tang(-radial.y * side, radial.x * side);
            // Make sure tangent actually advances toward `-kn`
            if (tang.x * (-kn.x) + tang.y * (-kn.y) < 0.0) {
                tang.x = -tang.x;
                tang.y = -tang.y;
            }
            // Blend 65% tight orbit point + 35% pull directly toward `ideal` for fast curving whip-around!
            Vec2 orbitPt(ballPt.x + (radial.x * 0.45 + tang.x * 0.89) * tightR,
                         ballPt.y + (radial.y * 0.45 + tang.y * 0.89) * tightR);
            outX = orbitPt.x * 0.65 + ideal.x * 0.35;
            outY = orbitPt.y * 0.65 + ideal.y * 0.35;
        } else {
            outX = ideal.x;
            outY = ideal.y;
        }
    };

    // Detect LDC/JJRS set-piece blocker discs (large radius >= 50u placed around the ball for FK/PK/Corner/GK)
    bool blockerNearBall = false;
    for (size_t di = 1; di < authW.discs.size(); ++di) {
        const Disc& bd = authW.discs[di];
        if (bd.radius >= 50.0 && std::hypot(bd.pos.x - ball.pos.x, bd.pos.y - ball.pos.y) < 200.0) {
            blockerNearBall = true;
            break;
        }
    }
    bool isDeadBall = (ballSpeed < 0.35);
    bool isOwnGoalKick = false;
    bool isSoloKickoff = allTeammates.empty() && (
        (authW.matchState == 0 && (authW.goalConcedingTeam == gkPl->team || authW.goalConcedingTeam == 0)) ||
        (isDeadBall && std::hypot(ball.pos.x, ball.pos.y) < 35.0 && (!primaryOpp.disc || primaryOpp.distToBall > 95.0)));

    // Detect if a teammate is TRULY controlling the ball vs just PASSED it away toward us!
    // (Old bug: a teammate who just back-passed to GK was still within 44u of the ball, so GK retreated!)
    bool teammateTrulyControlling = false;
    const Disc* passerTm = nullptr;
    for (const Disc* tmD : allTeammates) {
        double dTm = std::hypot(ball.pos.x - tmD->pos.x, ball.pos.y - tmD->pos.y);
        if (dTm < 160.0 && ballSpeed > 1.0) {
            Vec2 awayFromTm = safeNormalize(Vec2(ball.pos.x - tmD->pos.x, ball.pos.y - tmD->pos.y));
            double vAway = ball.speed.x * awayFromTm.x + ball.speed.y * awayFromTm.y;
            if (vAway > 1.15) {
                passerTm = tmD;
            }
        }
        if (dTm < 42.0 && ballSpeed < 2.1) {
            Vec2 awayFromTm = safeNormalize(Vec2(ball.pos.x - tmD->pos.x, ball.pos.y - tmD->pos.y));
            double vAway = ball.speed.x * awayFromTm.x + ball.speed.y * awayFromTm.y;
            if (vAway < 1.1 && bestTmTicks + 2.0 < bestOppTicks) {
                teammateTrulyControlling = true;
            }
        }
    }

    // UNIFIED FUTURE-TRAJECTORY INTERCEPT ENGINE (Proactive Duel & Pass Reception!)
    // Scans the ENTIRE curved ball trajectory (t = 0..84) for ANY point inside our active zone
    // (including across midfield up to 1.28x half when goal-side of enemies!) where GK arrives
    // BEFORE every enemy — eliminating passive retreat when we can win the ball first!
    bool canInterceptBallFirst = false;
    bool isBackPassReception = false;
    Vec2 interceptPos = ball.pos;
    int interceptTick = 0;
    {
        double maxIntDepth = std::max(boxDepth * 1.25, std::min(pitchHalfX * 1.28, deepestOppDepth - 28.0));
        double maxIntY = std::max(goalHalfW * 3.4, pitchHalfX * 0.52);
        if (!blockerNearBall && !teammateTrulyControlling && ballSpeed <= 11.5) {
            for (int t = 0; t <= 84; t += 2) {
                const Vec2& bp = rollPos[t];
                double bpD = (bp.x - postX) * inwardSign;
                if (bpD < gkR + 4.0 || bpD > maxIntDepth) continue;
                if (std::abs(bp.y - goalCenterY) > maxIntY) continue;

                double tGk = estimateTicksToReach(gkDisc.pos, gkDisc.speed, bp, gkR + bR - 1.0);
                double arrivalWindow = std::max(static_cast<double>(t), 2.0);
                if (tGk > arrivalWindow + 2.5) continue;

                // Compare exact race time against EVERY opponent at `bp`!
                double minOppAtBp = 1e9;
                for (const auto& op : authW.players) {
                    if (op.team == 0 || op.team == gkPl->team) continue;
                    if (op.discIndex < 0 || op.discIndex >= (int)authW.discs.size()) continue;
                    const Disc& oD = authW.discs[op.discIndex];
                    double r = (oD.radius > 1.0) ? oD.radius : gkR;
                    double to = estimateTicksToReach(oD.pos, oD.speed, bp, r + bR + 1.5);
                    if (to < minOppAtBp) minOppAtBp = to;
                }
                // Must genuinely beat opponents (or reach before the ball gets there while opponent is still behind!)
                if (tGk >= minOppAtBp - 0.5) continue;
                // Don't jump in front of a teammate who already has an easy, uncontested claim (excluding our passer!)
                bool uncontestedOtherTm = false;
                for (const Disc* tmD : allTeammates) {
                    if (tmD == passerTm) continue;
                    double tTm = estimateTicksToReach(tmD->pos, tmD->speed, bp, gkR + bR + 2.0);
                    double tmDistBp = std::hypot(bp.x - tmD->pos.x, bp.y - tmD->pos.y);
                    // Only yield to a teammate if they clearly beat both GK AND opponents safely!
                    if ((tmDistBp < 52.0 || tTm + 2.5 < tGk) && (tTm + 3.0 < minOppAtBp)) {
                        uncontestedOtherTm = true;
                        break;
                    }
                }
                if (uncontestedOtherTm) continue;

                canInterceptBallFirst = true;
                interceptPos = bp;
                interceptTick = t;
                Vec2 toGk = safeNormalize(Vec2(gkDisc.pos.x - ball.pos.x, gkDisc.pos.y - ball.pos.y));
                double velTowardGk = ball.speed.x * toGk.x + ball.speed.y * toGk.y;
                isBackPassReception = (passerTm != nullptr) || (velTowardGk > 0.75 && minOppAtBp > tGk + 5.0);
                break;
            }
        }
    }

    // If a teammate cleanly back-passed to us (controllable, GK easily beats opponents to it, not a fast shot missile),
    // receive & distribute it actively instead of panicking back onto the goal line!
    bool isCleanBackPassReception = canInterceptBallFirst && isBackPassReception &&
                                    (!shotOnTarget || (ballSpeed < 6.5 && interceptTick >= 4));

    if (activeShotThreat && !isCleanBackPassReception) {
        urgentDive = true;

        // If ball is already behind GK, sprint straight to goal-line crossing!
        if (ballPastGk && shotOnTarget) {
            targetX = postX;
            targetY = std::clamp(goalCrossY, clampMinY, clampMaxY);
        } else {
            // Check earliest clean forward intercept vs pure vertical dive on GK's current X plane
            int maxT = (tGoalCross > 0) ? tGoalCross : ((tGkPlaneCross > 0) ? tGkPlaneCross : 60);
            double saveY = crossesGkPlane ? std::clamp(gkPlaneCrossY, clampMinY, clampMaxY)
                                          : std::clamp(goalCrossY, clampMinY, clampMaxY);

            // Can we cleanly cut off the shot BEFORE it reaches our X-plane (for medium/slow shots or rebounds)?
            // Never over-rush fast powerball missiles — hold line and maximize pure-Y dive speed!
            bool foundEarlyIntercept = false;
            Vec2 bestIntercept(gkActualX, saveY);
            if ((ballSpeed < 5.8 && maxT > 18) || maxT > 34) {
                for (int t = 4; t <= std::min(maxT, 85); t += 2) {
                    const Vec2& bp = rollPos[t];
                    double bDepth = (bp.x - postX) * inwardSign;
                    if (bDepth < gkR + 2.0 || bDepth > pitchHalfX * 0.88) continue;
                    if (std::abs(bp.y - goalCenterY) > goalHalfW * 3.2) continue;
                    double tReach = estimateTicksToReach(gkDisc.pos, gkDisc.speed, bp, gkR + bR - 2.0);
                    if (tReach <= static_cast<double>(t) - 3.0) {
                        // Also make sure rushing out beats any opponent to that point!
                        if (!primaryOpp.disc || tReach + 2.5 < primaryOpp.ticksToBall) {
                            bestIntercept = bp;
                            foundEarlyIntercept = true;
                            break;
                        }
                    }
                }
            }

            if (foundEarlyIntercept) {
                computeKickApproachTarget(bestIntercept, targetX, targetY);
                sweepingBall = true;
                activelyDistributing = true;
                fullThrottle = true;
            } else {
                // Fast shot save! Hold X line and give 100% acceleration to pure vertical Y dive when tight!
                targetX = std::clamp(gkActualX, std::min(minStandX, maxStandX), std::max(minStandX, maxStandX));
                targetY = saveY;
                fullThrottle = true;
                if (std::abs(targetY - gkDisc.pos.y) > 7.0 && (ballSpeed > 4.2 || maxT <= 24)) {
                    pureVerticalDive = true;
                }
                // Emergency Dive Slide ONLY when shot is 100% going in, unreachable on foot, AND enough flight time
                // (>=25 ticks) to actually charge 👟 without the 0.07 kickingAcceleration penalty costing us the save!
                double tToSave = estimateTicksToReach(gkDisc.pos, gkDisc.speed, Vec2(targetX, targetY), gkR + bR - 2.0);
                if (shotOnTarget && maxT >= 25 && maxT <= 65 && tToSave > static_cast<double>(maxT) + 2.0) {
                    wantSlideSave = true;
                }
            }
        }
    } else {
        // ---------------------------------------------------------------------
        // PRIORITY 2: SET-PIECE RECOGNITION + ACTIVE RECEPTION / DISTRIBUTION
        // ---------------------------------------------------------------------
        Vec2 leadBall = rollPos[std::min(8, kRollTicks)];
        double ballDepth = (leadBall.x - postX) * inwardSign;
        double tGkToBall = estimateTicksToReach(gkDisc.pos, gkDisc.speed, leadBall, gkR + bR + 1.0);
        double gkDepthNow = (gkDisc.pos.x - postX) * inwardSign;

        bool teammateAlreadyControlling = teammateTrulyControlling;
        bool tmUnderHighPressure = teammateAlreadyControlling &&
            (primaryOpp.disc && (bestOppTicks < bestTmTicks + 7.5 || primaryOpp.distToBall < 110.0));
        bool teamHasPossession = (bestTmTicks + 3.5 < bestOppTicks) && !tmUnderHighPressure;
        bool oppHasPossession = (primaryOpp.disc && bestOppTicks + 2.0 < bestTmTicks);

        // Set-piece detectors (calibrated to LDC/JJRS Real Soccer geometry & blocker discs)
        bool isOppPenalty = isDeadBall &&
            std::abs(rawBallDepth - pitchHalfX * 0.186) < 35.0 &&
            std::abs(ball.pos.y - goalCenterY) < 30.0 &&
            (blockerNearBall || (primaryOpp.disc && primaryOpp.ticksToBall < 14.0 && bestTmTicks > bestOppTicks + 5.0));

        isOwnGoalKick = isDeadBall &&
            rawBallDepth > 30.0 && rawBallDepth < sixYardDepth * 1.25 &&
            std::abs(ball.pos.y - goalCenterY) < goalHalfW * 0.60 &&
            deepestOppDepth > boxDepth * 0.80 &&
            (bInvM > 1.35 || blockerNearBall || (tGkToBallNow < bestOppTicks - 8.0));

        bool isOppGoalKick = isDeadBall &&
            rawBallDepth > pitchHalfX * 1.72 &&
            std::abs(ball.pos.y - goalCenterY) < goalHalfW * 0.90;

        bool isOppCorner = !isOppPenalty && !isOwnGoalKick &&
            (ballDepth < boxDepth * 0.50 && std::abs(leadBall.y - goalCenterY) > goalHalfW * 2.15 && ballSpeed < 3.5);

        bool isOppFreeKick = isDeadBall && blockerNearBall && !isOppPenalty && !isOwnGoalKick && !isOppCorner &&
            rawBallDepth >= boxDepth * 0.35 && rawBallDepth < pitchHalfX * 1.18 &&
            (oppHasPossession || (primaryOpp.disc && primaryOpp.distToBall < 180.0));

        bool isOppThrowIn = isDeadBall && !isOppCorner && !isOppFreeKick &&
            std::abs(ball.pos.y - goalCenterY) > goalHalfW * 3.2 &&
            rawBallDepth >= boxDepth * 0.48 && rawBallDepth < pitchHalfX * 1.35 &&
            oppHasPossession;

        // Teammate-in-the-way Goal-Mouth Occlusion Solver:
        // Projects defending teammates between ball B and GK onto the goal line [goalMinY+bR, goalMaxY-bR]
        // and returns the midpoint of the largest UNBLOCKED opening so GK never stacks behind a defender/wall!
        auto computeUnblockedGoalAnchor = [&](const Vec2& B, double gkDepthRef, double& outOpenCenterY, double& outBlockedFrac) -> bool {
            double gLo = goalMinY + bR;
            double gHi = goalMaxY - bR;
            double totalW = gHi - gLo;
            if (totalW < 20.0) return false;
            double bD = (B.x - postX) * inwardSign;
            if (bD < 35.0) return false;

            std::vector<std::pair<double, double>> blocked;
            for (const Disc* tmD : allTeammates) {
                double tD = (tmD->pos.x - postX) * inwardSign;
                // Only teammates genuinely between ball and GK (standing in the shooting lane / wall)
                if (tD <= gkDepthRef + 14.0 || tD >= bD - 10.0) continue;
                double dx = tmD->pos.x - B.x;
                double dy = tmD->pos.y - B.y;
                double distTm = std::hypot(dx, dy);
                if (distTm < 15.0) continue;
                double tmR = (tmD->radius > 1.0) ? tmD->radius : gkR;
                // Ray-project defender's left/right physical blocking edges (tmR + bR + 4u) onto postX
                double blockHalf = tmR + bR + 4.0;
                double px = -dy / distTm;
                double py =  dx / distTm;
                double yVals[2];
                bool ok = true;
                for (int s = 0; s < 2; ++s) {
                    double sign = (s == 0) ? -1.0 : 1.0;
                    double ex = tmD->pos.x + px * blockHalf * sign;
                    double ey = tmD->pos.y + py * blockHalf * sign;
                    double rdx = ex - B.x;
                    double rdy = ey - B.y;
                    if (rdx * (-inwardSign) <= 1e-3) { ok = false; break; }
                    double tRay = (postX - B.x) / rdx;
                    if (tRay <= 0.0) { ok = false; break; }
                    yVals[s] = B.y + rdy * tRay;
                }
                if (!ok) continue;
                double iLo = std::clamp(std::min(yVals[0], yVals[1]), gLo, gHi);
                double iHi = std::clamp(std::max(yVals[0], yVals[1]), gLo, gHi);
                if (iHi - iLo > 4.0) blocked.emplace_back(iLo, iHi);
            }
            if (blocked.empty()) return false;

            std::sort(blocked.begin(), blocked.end());
            std::vector<std::pair<double, double>> merged;
            for (const auto& iv : blocked) {
                if (merged.empty() || iv.first > merged.back().second) merged.push_back(iv);
                else merged.back().second = std::max(merged.back().second, iv.second);
            }
            double totalBlocked = 0.0;
            for (const auto& iv : merged) totalBlocked += (iv.second - iv.first);
            outBlockedFrac = totalBlocked / totalW;
            if (outBlockedFrac < 0.16 || outBlockedFrac > 0.92) return false;

            // Find widest unblocked gap on the goal line
            double bestGap = -1.0;
            double bestMid = goalCenterY;
            double cur = gLo;
            for (const auto& iv : merged) {
                if (iv.first - cur > bestGap) {
                    bestGap = iv.first - cur;
                    bestMid = 0.5 * (cur + iv.first);
                }
                cur = std::max(cur, iv.second);
            }
            if (gHi - cur > bestGap) {
                bestGap = gHi - cur;
                bestMid = 0.5 * (cur + gHi);
            }
            if (bestGap < 16.0) return false;
            outOpenCenterY = std::clamp(bestMid, clampMinY, clampMaxY);
            return true;
        };

        // Aggressive Sweeper & Heavy-Touch Pounce Zone (extends across midfield up to 1.25x half when safe!)
        double maxSweepDepth = (deepestOppDepth > boxDepth * 1.10)
            ? std::min(pitchHalfX * 1.25, deepestOppDepth - 25.0)
            : (boxDepth * 1.35);
        maxSweepDepth = std::max(maxSweepDepth, boxDepth * 1.15);
        bool ballInSweepZone = (ballDepth > gkR && ballDepth < maxSweepDepth &&
                                std::abs(leadBall.y - goalCenterY) < std::max(goalHalfW * 3.4, pitchHalfX * 0.52));
        // Don't let the teammate who JUST passed to us block us from winning the ball!
        double bestNonPasserTmTicks = 1e9;
        for (const Disc* tmD : allTeammates) {
            if (tmD == passerTm) continue;
            double tTm = estimateTicksToReach(tmD->pos, tmD->speed, leadBall, gkR + bR + 2.0);
            if (tTm < bestNonPasserTmTicks) bestNonPasserTmTicks = tTm;
        }
        // Aggressive race winning: pounce on any 50/50 or attacker touch we can beat!
        bool oppHeavyTouch = (primaryOpp.disc && primaryOpp.gapToBall > 16.0 && rawBallDepth < boxDepth * 1.45);
        bool gkWinsRace = (tGkToBall <= bestOppTicks + (oppHeavyTouch ? 1.5 : -0.5)) && (tGkToBall + 1.5 < bestNonPasserTmTicks);
        bool gkHasBallControl = (!blockerNearBall && !teammateAlreadyControlling &&
                                 curDistToBall < gkR + bR + 52.0 && rawBallDepth > gkR + 2.0 &&
                                 rawBallDepth < maxSweepDepth + 80.0 &&
                                 tGkToBallNow <= bestOppTicks + 2.0);
        bool safeToSweep = !hasOpenSecondaryRunner || (ballDepth < boxDepth * 0.95) || canInterceptBallFirst || gkHasBallControl;

        if (isSoloKickoff) {
            // SOLO KICKOFF: We are the only player on our team and must take kickoff -> sprint to ball and kick off!
            Vec2 koDir(inwardSign, (ball.pos.y >= 0.0) ? -0.18 : 0.18);
            koDir = safeNormalize(koDir, Vec2(inwardSign, 0.0));
            desiredKickNormal = koDir;
            computeKickApproachTarget(ball.pos, targetX, targetY);
            sweepingBall = true;
            activelyDistributing = true;
            fullThrottle = true;
            urgentDive = true;
        } else if (isOppPenalty) {
            // SET PIECE: OPPONENT PENALTY KICK — stay tight on line, shadow taker's inertia!
            targetX = postX + inwardSign * (gkR + 4.0);
            targetY = goalCenterY;
            if (primaryOpp.disc) {
                double tR = (primaryOpp.disc->radius > 1.0) ? primaryOpp.disc->radius : gkR;
                Vec2 pPred(primaryOpp.disc->pos.x + primaryOpp.disc->speed.x * 5.0,
                           primaryOpp.disc->pos.y + primaryOpp.disc->speed.y * 5.0);
                Vec2 shotDir = safeNormalize(Vec2(ball.pos.x - pPred.x, ball.pos.y - pPred.y));
                if (shotDir.x * (-inwardSign) > 0.20) {
                    double s = (targetX - ball.pos.x) / shotDir.x;
                    if (s > 0.0) {
                        double predY = std::clamp(ball.pos.y + shotDir.y * s, clampMinY, clampMaxY);
                        double trust = (primaryOpp.gapToBall < 24.0) ? 0.65 : 0.35;
                        targetY = std::clamp(goalCenterY * (1.0 - trust) + predY * trust, clampMinY, clampMaxY);
                    }
                }
                if (primaryOpp.gapToBall < 18.0) urgentDive = true;
            }
        } else if (isOwnGoalKick) {
            // SET PIECE: OWN GOAL KICK
            // If a teammate is right next to the ball taking it, step back cleanly to goal line;
            // otherwise actively line up behind the ball and ping a crisp pass/clearance!
            if (bestTmDistToBall < 55.0 && bestTmDistToBall + 12.0 < curDistToBall) {
                targetX = postX + inwardSign * (gkR + 12.0);
                targetY = goalCenterY;
            } else {
                computeKickApproachTarget(ball.pos, targetX, targetY);
                double loX = std::min(minStandX, maxStandX);
                double hiX = std::max(minStandX, maxStandX);
                targetX = std::clamp(targetX, loX, hiX);
                targetY = std::clamp(targetY, goalCenterY - goalHalfW * 1.25, goalCenterY + goalHalfW * 1.25);
                sweepingBall = true;
                activelyDistributing = true;
            }
        } else if (isOppCorner) {
            // SET PIECE: OPPONENT CORNER KICK / DEEP CORNER BUILD-UP
            // Replay-calibrated (n=1129 LDCxERS samples: medDepth=19u, medNearPostBias=0.94!):
            // Hug right inside the near post to shut down direct curved Olympic corners AND explode across on crosses!
            double nearPostY = (leadBall.y > goalCenterY) ? (goalMaxY - gkR - 6.0) : (goalMinY + gkR + 6.0);
            targetX = postX + inwardSign * (gkR + 8.0);
            double nearWeight = (ballSpeed < 0.8) ? 0.88 : 0.78;
            targetY = nearPostY * nearWeight + goalCenterY * (1.0 - nearWeight);
            if (hasOpenSecondaryRunner) {
                double shadeW = (ballSpeed < 0.8) ? 0.14 : 0.22;
                targetY = std::clamp(targetY * (1.0 - shadeW) + secondaryRunnerY * shadeW, clampMinY, clampMaxY);
            }
            targetY = std::clamp(targetY, clampMinY, clampMaxY);
        } else if (isOppFreeKick) {
            // SET PIECE: OPPONENT FREE KICK (blocker disc active + potential powerball curve!)
            // Replay-calibrated (n=543 samples: p25=64, med=120, p75=306), adjusted for powerball & teammate wall!
            Vec2 B = ball.pos;
            double fkDepth = std::clamp(rawBallDepth * (0.28 - 0.08 * powerFactor), gkR + 18.0, boxDepth * 0.92);
            Vec2 pTop(postX, goalMinY), pBot(postX, goalMaxY);
            Vec2 uBis = safeNormalize(safeNormalize(Vec2(pTop.x - B.x, pTop.y - B.y)) +
                                      safeNormalize(Vec2(pBot.x - B.x, pBot.y - B.y)), Vec2(-inwardSign, 0.0));
            double anchorY = goalCenterY;
            if (std::abs(uBis.x) > 1e-4) {
                double s = (postX - B.x) / uBis.x;
                if (s > 0.0) anchorY = std::clamp(B.y + uBis.y * s, clampMinY, clampMaxY);
            }
            // Wall-aware shift: let teammate wall cover one half and guard the OPEN side of the net!
            double openY = anchorY, blockedFrac = 0.0;
            if (computeUnblockedGoalAnchor(B, fkDepth, openY, blockedFrac)) {
                double shiftW = std::clamp(0.45 + blockedFrac * 0.55, 0.45, 0.82);
                anchorY = std::clamp(anchorY * (1.0 - shiftW) + openY * shiftW, clampMinY, clampMaxY);
            }
            Vec2 outDir = safeNormalize(Vec2(B.x - postX, B.y - anchorY), Vec2(inwardSign, 0.0));
            double rayScale = fkDepth / std::max(outDir.x * inwardSign, 0.25);
            targetX = postX + outDir.x * rayScale;
            targetY = anchorY + outDir.y * rayScale;
            double loX = std::min(minStandX, maxStandX), hiX = std::max(minStandX, maxStandX);
            targetX = std::clamp(targetX, loX, hiX);
            targetY = std::clamp(targetY, clampMinY - 12.0, clampMaxY + 12.0);
        } else if (canInterceptBallFirst || gkHasBallControl ||
                   (ballInSweepZone && ballSpeed < 8.5 && gkWinsRace && !teammateAlreadyControlling && safeToSweep && !blockerNearBall)) {
            // PRIORITY 3: PROACTIVE INTERCEPT, PASS RECEPTION, HEAVY-TOUCH POUNCE & TIGHT CIRCLE-AND-PASS!
            Vec2 claimPt = canInterceptBallFirst
                ? interceptPos
                : (gkHasBallControl ? rollPos[std::min(2, kRollTicks)] : leadBall);
            computeKickApproachTarget(claimPt, targetX, targetY);
            sweepingBall = true;
            activelyDistributing = true;
            fullThrottle = true;
            if (highDanger || canInterceptBallFirst) urgentDive = true;
        } else {
            // -----------------------------------------------------------------
            // PRIORITY 4: AGGRESSIVE CROSS-MIDFIELD SWEEPER-KEEPER & TRUE DANGER VISION
            // -----------------------------------------------------------------
            // Future-play ball projection:
            // 1. If ball is moving toward an opponent who reaches it first -> anchor on WHERE they will touch it!
            // 2. If an opponent is dribbling/cutting inside (not aiming straight at goal yet) -> project their
            //    cut-inside trajectory 12 ticks ahead so GK reads the danger instead of drifting to goal center!
            int leadT = (ballSpeed > 1.5) ? 8 : 3;
            if (ballSpeed > 2.2 && primaryOpp.disc && bestOppTicks < tGkToBall && bestOppTicks < 32.0) {
                leadT = std::clamp(static_cast<int>(std::round(bestOppTicks)), 6, 28);
            }
            Vec2 B = rollPos[leadT];
            if (primaryOpp.disc && primaryOpp.distToBall < 75.0 && oppHasPossession) {
                double oppInwardVel = primaryOpp.disc->speed.x * (-inwardSign);
                double oppCenterVel = (goalCenterY - primaryOpp.disc->pos.y) * primaryOpp.disc->speed.y;
                if (oppInwardVel > 0.45 || oppCenterVel > 0.0) {
                    B.x += primaryOpp.disc->speed.x * 10.0;
                    B.y += primaryOpp.disc->speed.y * 10.0;
                }
            }
            double bDepth = (B.x - postX) * inwardSign;
            double bFrac = bDepth / std::max(pitchHalfX, 1.0); // 0=own goal, 1=midfield, 2=opp goal

            // Check if ball-carrier is aiming away from goal (preparing a cross/pass/cutback!)
            bool oppNotAimingAtGoal = false;
            if (primaryOpp.disc && primaryOpp.distToBall < 110.0) {
                Vec2 toBallFromOpp = safeNormalize(Vec2(ball.pos.x - primaryOpp.disc->pos.x, ball.pos.y - primaryOpp.disc->pos.y));
                Vec2 toGoalFromBall = safeNormalize(Vec2(postX - ball.pos.x, goalCenterY - ball.pos.y));
                double aimDot = toBallFromOpp.x * toGoalFromBall.x + toBallFromOpp.y * toGoalFromBall.y;
                oppNotAimingAtGoal = (aimDot < 0.48) || (std::abs(B.y - goalCenterY) > goalHalfW * 1.15);
            }

            // Danger Receiver / Cross-Slot Threat Detection (even when ball-carrier is NOT aiming at goal!):
            // Finds the most dangerous unmarked opponent in our box/slot who could receive a 1-touch pass or cross!
            bool hasDangerousReceiver = false;
            Vec2 dangerRecPos(postX + inwardSign * sixYardDepth, goalCenterY);
            double bestDangerRecScore = -1e9;
            if (oppHasPossession && bDepth < pitchHalfX * 1.15) {
                for (const auto& op : authW.players) {
                    if (op.team == 0 || op.team == gkPl->team) continue;
                    if (op.discIndex < 0 || op.discIndex >= (int)authW.discs.size()) continue;
                    const Disc& oD = authW.discs[op.discIndex];
                    if (primaryOpp.disc && &oD == primaryOpp.disc) continue;
                    Vec2 oPred(oD.pos.x + oD.speed.x * 14.0, oD.pos.y + oD.speed.y * 14.0);
                    double oDepth = (oPred.x - postX) * inwardSign;
                    if (oDepth < 10.0 || oDepth > boxDepth * 1.75) continue;
                    if (std::abs(oPred.y - goalCenterY) > goalHalfW * 2.2) continue;

                    double nearestTm = 1e9;
                    for (const Disc* tmD : allTeammates) {
                        double td = std::hypot(oPred.x - tmD->pos.x, oPred.y - tmD->pos.y);
                        if (td < nearestTm) nearestTm = td;
                    }
                    if (nearestTm < 32.0) continue; // Tightly marked
                    double slotBonus = std::max(0.0, goalHalfW * 1.8 - std::abs(oPred.y - goalCenterY));
                    double score = (boxDepth * 1.8 - oDepth) + std::min(nearestTm, 140.0) * 1.1 + slotBonus * 0.65;
                    if (score > bestDangerRecScore) {
                        bestDangerRecScore = score;
                        hasDangerousReceiver = true;
                        dangerRecPos = oPred;
                    }
                }
            }

            // Exact goal-cone angle bisector from B to both posts
            Vec2 pTop(postX, goalMinY);
            Vec2 pBot(postX, goalMaxY);
            Vec2 uTop = safeNormalize(Vec2(pTop.x - B.x, pTop.y - B.y));
            Vec2 uBot = safeNormalize(Vec2(pBot.x - B.x, pBot.y - B.y));
            Vec2 uBisect = safeNormalize(Vec2(uTop.x + uBot.x, uTop.y + uBot.y), Vec2(-inwardSign, 0.0));

            double bisectorGoalY = goalCenterY;
            if (std::abs(uBisect.x) > 1e-4) {
                double s = (postX - B.x) / uBisect.x;
                if (s > 0.0) {
                    bisectorGoalY = std::clamp(B.y + uBisect.y * s, clampMinY, clampMaxY);
                }
            }
            // Wide-ball near-post discipline: NEVER lazily drift to goalCenterY when ball is wide in our third!
            if (bDepth < boxDepth * 1.4 && std::abs(B.y - goalCenterY) > goalHalfW * 0.95) {
                double nearPostBiasY = (B.y > goalCenterY) ? (goalMaxY - gkR - 14.0) : (goalMinY + gkR + 14.0);
                double wideFrac = std::clamp((std::abs(B.y - goalCenterY) - goalHalfW * 0.95) / (goalHalfW * 1.5), 0.0, 1.0);
                bisectorGoalY = std::clamp(bisectorGoalY * (1.0 - 0.35 * wideFrac) + nearPostBiasY * (0.35 * wideFrac), clampMinY, clampMaxY);
            }

            // Aggressive Cross-Midfield HaxBall RS Depth Curve:
            // Pushes OVER midfield (up to 1.24x half!) when opponents are pinned deep, and SMOTHERS 1v1s!
            double distBallToGoal = std::hypot(B.x - postX, B.y - bisectorGoalY);
            double desiredDepth = gkR + 22.0;
            bool closingAngle = false;
            bool unchallengedByDefenders = (bestTmTicks > tGkToBallNow + 3.0);

            if (isOppGoalKick) {
                desiredDepth = pitchHalfX * 1.15;
            } else if (bFrac >= 1.45) {
                double t = std::clamp((bFrac - 1.45) / 0.55, 0.0, 1.0);
                desiredDepth = pitchHalfX * (1.02 + 0.22 * t); // Crosses midfield into opp half (~1170-1425u on LDC)!
            } else if (bFrac >= 1.00) {
                double t = (bFrac - 1.00) / 0.45;
                desiredDepth = pitchHalfX * (0.68 + 0.34 * t); // 68% -> 102% of half!
            } else if (bFrac >= 0.55) {
                double t = (bFrac - 0.55) / 0.45;
                desiredDepth = pitchHalfX * (0.38 + 0.30 * t); // Active midfield sweeper presence!
            } else if (bFrac >= 0.28) {
                double t = (bFrac - 0.28) / 0.27;
                desiredDepth = pitchHalfX * (0.22 + 0.16 * t);
                // If an attacker breaks into our defensive third unchallenged, STEP UP HARD to kill their space & angle!
                if ((!hasDangerousReceiver || unchallengedByDefenders) && oppHasPossession) {
                    desiredDepth = std::max(desiredDepth, std::min(distBallToGoal * 0.64, boxDepth * 1.08));
                    closingAngle = true;
                }
            } else if (bFrac >= 0.12) {
                if ((!hasDangerousReceiver && boxOpponents.size() <= 1) || unchallengedByDefenders) {
                    // Unchallenged attacker / 1v1 in box -> AGGRESSIVELY SMOTHER (68-75% of distance right onto their toes!)
                    desiredDepth = std::clamp(distBallToGoal * (0.74 - 0.08 * powerFactor), gkR + 24.0, boxDepth * 0.94);
                    closingAngle = true;
                } else {
                    desiredDepth = std::clamp(distBallToGoal * (0.48 - 0.06 * powerFactor), gkR + 18.0, boxDepth * 0.68);
                    closingAngle = true;
                }
            } else if (bDepth > 0.0) {
                if ((!hasDangerousReceiver && boxOpponents.size() <= 1) || unchallengedByDefenders) {
                    desiredDepth = std::clamp(distBallToGoal * 0.66, gkR + 18.0, sixYardDepth * 1.12);
                    closingAngle = true;
                } else {
                    desiredDepth = std::clamp(distBallToGoal * 0.40, gkR + 14.0, sixYardDepth * 0.90);
                }
            } else {
                desiredDepth = gkR + 8.0;
            }

            if (closingAngle) fullThrottle = true;

            // Clean, non-compounding safety cap:
            // 1. Always stay goal-side of cherry-picking opponents when pushed high/over midfield
            if (desiredDepth > boxDepth * 0.95 && deepestOppDepth < pitchHalfX * 1.95) {
                desiredDepth = std::min(desiredDepth, std::max(boxDepth * 0.88, deepestOppDepth - 80.0));
            }
            // 2. Sniper-Shot Retreat Check ONLY when opponent threatens a powerball sniper shot from range
            if (desiredDepth > boxDepth * 1.0 && powerFactor > 0.30 && primaryOpp.disc && primaryOpp.ticksToBall < 12.0 &&
                !teamHasPossession && bDepth > boxDepth * 1.2 && bDepth < maxShotRange * 0.85) {
                double ratio = 1.0 - (bDepth * (1.0 - bDamp)) / std::max(potShotSpd + 1.0, 5.0);
                double tShot = (ratio > 0.02) ? (std::log(ratio) / std::log(bDamp)) : 160.0;
                double maxRetreatDepth = sixYardDepth + std::max(0.0, (tShot - 12.0) * vMax * 0.90);
                desiredDepth = std::min(desiredDepth, maxRetreatDepth);
            }
            // 3. Future through-ball runner check (only when runner is sprinting behind our defensive line)
            if (oppHasPossession && desiredDepth > boxDepth * 1.15 && bDepth < pitchHalfX * 1.45) {
                for (const auto& op : authW.players) {
                    if (op.team == 0 || op.team == gkPl->team) continue;
                    if (op.discIndex < 0 || op.discIndex >= (int)authW.discs.size()) continue;
                    const Disc& oD = authW.discs[op.discIndex];
                    if (primaryOpp.disc && &oD == primaryOpp.disc) continue;
                    double runTowardGoal = oD.speed.x * (-inwardSign);
                    double oDepth = (oD.pos.x - postX) * inwardSign;
                    if (runTowardGoal > 1.15 && oDepth < bDepth - 45.0 && oDepth < pitchHalfX * 0.95) {
                        double futRunnerDepth = std::max(boxDepth * 0.75, oDepth - runTowardGoal * 18.0);
                        desiredDepth = std::min(desiredDepth, futRunnerDepth - 55.0);
                    }
                }
            }

            // Wide-angle byline seal: stay strong near post without getting dragged off the goal face
            if (std::abs(B.y - goalCenterY) > goalHalfW * 1.45 && bDepth < boxDepth * 0.55) {
                desiredDepth = std::min(desiredDepth, sixYardDepth * 0.80);
            }

            // Teammate in clean possession near our box -> offer an ACTIVE nearby back-pass triangle
            if (teammateAlreadyControlling && !tmUnderHighPressure && bDepth < boxDepth * 1.35) {
                desiredDepth = std::min(desiredDepth, std::max(gkR + 24.0, bDepth - 85.0));
            }

            // Teammate-in-the-way Shooting-Cone Occlusion:
            if (bDepth > 55.0 && bDepth < pitchHalfX * 0.85 && !teammateAlreadyControlling) {
                double openY = bisectorGoalY, blockedFrac = 0.0;
                if (computeUnblockedGoalAnchor(B, std::min(desiredDepth, gkDepthNow + 30.0), openY, blockedFrac)) {
                    double blendW = std::clamp(0.32 + blockedFrac * 0.45, 0.32, 0.62);
                    bisectorGoalY = std::clamp(bisectorGoalY * (1.0 - blendW) + openY * blendW, clampMinY, clampMaxY);
                }
            }

            // Place GK along the exact ray from (postX, bisectorGoalY) toward B at `desiredDepth`!
            Vec2 outDir = safeNormalize(Vec2(B.x - postX, B.y - bisectorGoalY), Vec2(inwardSign, 0.0));
            if (outDir.x * inwardSign < 0.20) {
                outDir = safeNormalize(Vec2(inwardSign * 0.35, outDir.y));
            }
            double rayScale = desiredDepth / std::max(outDir.x * inwardSign, 0.20);
            rayScale = std::min(rayScale, std::max(0.0, distBallToGoal - (gkR + bR + 12.0)));

            targetX = postX + outDir.x * rayScale;
            targetY = bisectorGoalY + outDir.y * rayScale;

            // Clamp X strictly inside cross-midfield sweeper bounds
            double loX = std::min(minStandX, maxStandX);
            double hiX = std::max(minStandX, maxStandX);
            targetX = std::clamp(targetX, loX, hiX);

            // Allow wider lateral Y coverage as GK pushes upfield/over midfield as an active pivot!
            double standDepthFrac = std::clamp(std::abs(targetX - postX) / std::max(pitchHalfX * 0.90, 1.0), 0.0, 1.0);
            double yLimit = (bDepth < boxDepth * 1.15)
                ? (goalHalfW * (1.00 + 0.95 * standDepthFrac))
                : (goalHalfW * (0.95 + 1.85 * standDepthFrac));
            targetY = std::clamp(targetY, goalCenterY - yLimit, goalCenterY + yLimit);

            // Point-of-No-Return Pre-Kick Read when primary attacker is about to shoot!
            if (primaryOpp.disc && primaryOpp.gapToBall <= 28.0 && primaryOpp.ticksToBall <= 7.0 && bDepth > 0.0 && bDepth < boxDepth * 1.35) {
                int effT = static_cast<int>(std::ceil(primaryOpp.ticksToBall)) + 2;
                double tR = (primaryOpp.disc->radius > 1.0) ? primaryOpp.disc->radius : gkR;
                double sumR = tR + bR;

                auto simCut = [&](double steerY) -> Vec2 {
                    Vec2 p = primaryOpp.disc->pos;
                    Vec2 v = primaryOpp.disc->speed;
                    for (int t = 0; t < effT; ++t) {
                        v.y += steerY * pAccel;
                        p.x += v.x;
                        p.y += v.y;
                        v.x *= pDamp;
                        v.y *= pDamp;
                        if (std::hypot(ball.pos.x - p.x, ball.pos.y - p.y) - sumR <= 3.95 && t >= effT - 3) break;
                    }
                    return p;
                };
                auto rayToGkX = [&](const Vec2& fromP, double& outY) -> bool {
                    Vec2 d = safeNormalize(Vec2(ball.pos.x - fromP.x, ball.pos.y - fromP.y));
                    if (d.x * (-inwardSign) <= 0.12) return false;
                    double s = (targetX - ball.pos.x) / d.x;
                    if (s < 0.0) return false;
                    outY = std::clamp(ball.pos.y + d.y * s, clampMinY, clampMaxY);
                    return true;
                };

                double aUp = clampMaxY, aDn = clampMinY;
                if (rayToGkX(simCut(-1.0), aUp) && rayToGkX(simCut(+1.0), aDn)) {
                    double cMin = std::min(aUp, aDn);
                    double cMax = std::max(aUp, aDn);
                    if ((cMax - cMin) < goalHalfW * 1.15) {
                        double minimaxY = 0.5 * (cMin + cMax);
                        targetY = std::clamp(0.40 * targetY + 0.60 * minimaxY, clampMinY, clampMaxY);
                        if (primaryOpp.ticksToBall <= 3.5) urgentDive = true;
                    }
                }
            }

            // TRUE DANGER VISION WHEN ENEMIES AREN'T AIMING DIRECTLY AT GOAL:
            // If enemy ball-carrier is wide / turned away and has a dangerous unmarked receiver in the slot/box,
            // read the NEXT shot cone (the cross/cutback receiver!) with strong weight (45-58%) instead of going to center!
            if (hasDangerousReceiver && (oppNotAimingAtGoal || std::abs(B.y - goalCenterY) > goalHalfW * 0.70 || isOppThrowIn)) {
                Vec2 rTop = safeNormalize(Vec2(postX - dangerRecPos.x, goalMinY - dangerRecPos.y));
                Vec2 rBot = safeNormalize(Vec2(postX - dangerRecPos.x, goalMaxY - dangerRecPos.y));
                Vec2 rBis = safeNormalize(Vec2(rTop.x + rBot.x, rTop.y + rBot.y), Vec2(-inwardSign, 0.0));
                double recGoalY = std::clamp(dangerRecPos.y, clampMinY, clampMaxY);
                if (std::abs(rBis.x) > 1e-4) {
                    double sr = (postX - dangerRecPos.x) / rBis.x;
                    if (sr > 0.0) recGoalY = std::clamp(dangerRecPos.y + rBis.y * sr, clampMinY, clampMaxY);
                }
                double recWeight = oppNotAimingAtGoal ? 0.52 : 0.34;
                targetY = std::clamp(targetY * (1.0 - recWeight) + recGoalY * recWeight, goalCenterY - yLimit, goalCenterY + yLimit);
                // Also step into optimal depth to smother the receiver's 1-touch strike!
                double recDepth = (dangerRecPos.x - postX) * inwardSign;
                if (recDepth > 25.0 && recDepth < boxDepth * 1.1) {
                    double recIdealX = postX + inwardSign * std::clamp(recDepth * 0.45, gkR + 18.0, sixYardDepth * 1.25);
                    targetX = targetX * (1.0 - recWeight * 0.5) + recIdealX * (recWeight * 0.5);
                }
            } else if (hasOpenSecondaryRunner && (std::abs(B.y - goalCenterY) > goalHalfW * 0.70 || isOppThrowIn)) {
                double runnerW = isOppThrowIn ? 0.25 : 0.30;
                targetY = std::clamp(targetY * (1.0 - runnerW) + secondaryRunnerY * runnerW, clampMinY, clampMaxY);
            }

            // Genuine Emergency Empty-Net Counterattack Recovery Sprint trigger:
            // ONLY when caught high (>1.55x boxDepth) AND an opponent is breaking past/level with us!
            double dTgtNow = std::hypot(targetX - gkDisc.pos.x, targetY - gkDisc.pos.y);
            if (gkDepthNowGlobal > boxDepth * 1.55 && oppHasPossession &&
                bDepth < gkDepthNowGlobal + 120.0 && dTgtNow > 360.0) {
                wantEmergencySprint = true;
                fullThrottle = true;
            }
        }

        // Only prevent literal body-overlap with teammates (never shy away from nearby players!)
        if (!urgentDive && !sweepingBall && !fullThrottle) {
            for (const Disc* tmD : allTeammates) {
                double dx = targetX - tmD->pos.x;
                double dy = targetY - tmD->pos.y;
                double d = std::hypot(dx, dy);
                double minSep = gkR * 1.95;
                if (d < minSep && d > 1e-3) {
                    double push = minSep - d;
                    targetX += (dx / d) * push * 0.6;
                    targetY += (dy / d) * push * 0.6;
                    double loX = std::min(minStandX, maxStandX), hiX = std::max(minStandX, maxStandX);
                    targetX = std::clamp(targetX, loX, hiX);
                }
            }
        }
    }

    // 4. Anti-Behind-Goal & Anti-Post-Snag Guard:
    // Handles: (A) trapped inside the net, (B) behind the back wall / side-net (e.g. mid-match spawn behind goal),
    // and (C) behind the goal line outside the net clearing forward past the post.
    double gkDepthFromPost = (gkDisc.pos.x - postX) * inwardSign;
    if (gkDepthFromPost < gkR * 0.35) {
        // Dynamically detect the defended goal net's back wall and outer side-net Y bounds from stadium segments
        double netBackDepth = -1e9;
        bool hasBackWall = false;
        double netMinY = goalMinY;
        double netMaxY = goalMaxY;
        if (authW.stadium) {
            const auto& verts = authW.stadium->vertices;
            int32_t gkTeamBit = (gkPl->team == 1) ? 2 : 4;
            for (const auto& seg : authW.stadium->segments) {
                if (seg.v0 < 0 || seg.v1 < 0 ||
                    seg.v0 >= (int)verts.size() || seg.v1 >= (int)verts.size()) continue;
                if ((seg.cMask & gkTeamBit) == 0 && (seg.cMask & gkDisc.cGroup) == 0) continue;
                const Vec2& p0 = verts[seg.v0].pos;
                const Vec2& p1 = verts[seg.v1].pos;
                double d0 = (p0.x - postX) * inwardSign;
                double d1 = (p1.x - postX) * inwardSign;
                double minD = std::min(d0, d1);
                double maxD = std::max(d0, d1);
                if (maxD > 12.0 || minD < -220.0) continue;
                double sMinY = std::min(p0.y, p1.y);
                double sMaxY = std::max(p0.y, p1.y);
                if (sMaxY < goalMinY - 40.0 || sMinY > goalMaxY + 40.0) continue;

                netMinY = std::min(netMinY, sMinY);
                netMaxY = std::max(netMaxY, sMaxY);

                // Vertical back-of-net wall spanning across the goal mouth behind postX
                if (minD < -8.0 && (sMaxY - sMinY) > goalHalfW * 0.7 && std::abs(d0 - d1) < 25.0) {
                    double wallDepth = 0.5 * (d0 + d1);
                    if (!hasBackWall || wallDepth < netBackDepth) {
                        netBackDepth = wallDepth;
                        hasBackWall = true;
                    }
                }
            }
        }

        bool behindBackWall = hasBackWall && (gkDepthFromPost <= netBackDepth + 2.0);
        bool insideGoalMouthY = (gkDisc.pos.y >= goalMinY + 2.0 && gkDisc.pos.y <= goalMaxY - 2.0);
        bool yClearOfNet = (gkDisc.pos.y <= netMinY - gkR - 10.0) || (gkDisc.pos.y >= netMaxY + gkR + 10.0);

        if (!behindBackWall && insideGoalMouthY) {
            // (A) Inside the goal net -> exit straight forward through the open goal mouth (away from the posts!)
            targetX = postX + inwardSign * (gkR + 18.0);
            targetY = std::clamp(targetY, goalMinY + gkR + 10.0, goalMaxY - gkR - 10.0);
            pureVerticalDive = false;
        } else if (!yClearOfNet) {
            // (B) Behind the back wall OR pressed against the outer side-net -> go vertically AROUND the net first!
            bool goBottom = (gkDisc.pos.y >= goalCenterY);
            double clearY = goBottom ? (netMaxY + gkR + 24.0) : (netMinY - gkR - 24.0);
            targetY = clearY;
            if (behindBackWall) {
                // Stay in the clean corridor just behind the back wall (avoids slamming the wall or outer corner pins)
                double safeBackX = postX + inwardSign * (netBackDepth - gkR - 8.0);
                targetX = safeBackX;
                pureVerticalDive = (std::abs(gkDisc.pos.x - safeBackX) < 10.0);
            } else {
                // Beside the outer side-net -> step purely vertically away from it before driving forward
                targetX = gkDisc.pos.x;
                pureVerticalDive = true;
            }
        } else {
            // (C) Behind the goal line AND vertically clear of the net -> drive forward past the post onto the pitch!
            double outsidePostY = (gkDisc.pos.y >= goalCenterY) ? (netMaxY + gkR + 24.0) : (netMinY - gkR - 24.0);
            targetX = postX + inwardSign * (gkR + 34.0);
            targetY = (gkDisc.pos.y >= goalCenterY)
                ? std::max(gkDisc.pos.y, outsidePostY)
                : std::min(gkDisc.pos.y, outsidePostY);
            pureVerticalDive = false;
        }
        fullThrottle = true;
    } else if (gkDepthFromPost < gkR + 10.0) {
        // Near post line -> if trying to cross directly over a goalpost disc, step slightly inward into the pitch first
        bool nearTopPost = (std::abs(gkDisc.pos.y - goalMinY) < gkR + 10.0);
        bool nearBotPost = (std::abs(gkDisc.pos.y - goalMaxY) < gkR + 10.0);
        if ((nearTopPost && targetY > goalMinY && gkDisc.pos.y < goalMinY) ||
            (nearBotPost && targetY < goalMaxY && gkDisc.pos.y > goalMaxY)) {
            targetX = postX + inwardSign * (gkR + 26.0);
            pureVerticalDive = false;
        }
    }

    // 5. High-Speed Aggressive Movement (Full-Throttle when rushing/circling/saving; zero-overshoot only when settling!)
    double distToTarget = std::hypot(targetX - gkDisc.pos.x, targetY - gkDisc.pos.y);
    int iy = 0;
    int ix = 0;
    if (fullThrottle && distToTarget > 24.0) {
        double dy = targetY - gkDisc.pos.y;
        double dx = targetX - gkDisc.pos.x;
        iy = (dy > 3.0) ? 1 : ((dy < -3.0) ? -1 : 0);
        if (!pureVerticalDive) {
            ix = (dx > 3.0) ? 1 : ((dx < -3.0) ? -1 : 0);
        }
    } else {
        iy = decideAxis(gkDisc.pos.y, gkDisc.speed.y, targetY, urgentDive ? 1.2 : 2.2);
        if (!pureVerticalDive) {
            ix = decideAxis(gkDisc.pos.x, gkDisc.speed.x, targetX, sweepingBall ? 1.4 : 2.8);
        }
    }

    uint32_t mask = 0u;
    if (iy < 0) mask |= 1u;
    else if (iy > 0) mask |= 2u;
    if (ix < 0) mask |= 4u;
    else if (ix > 0) mask |= 8u;

    // 6. TEAMPLAY PASSING FIRST, SMART CLEARANCE & REAL SOCCER SLIDE/SPRINT!
    double curDist = std::hypot(ball.pos.x - gkDisc.pos.x, ball.pos.y - gkDisc.pos.y);
    double curGap = curDist - (gkR + bR);

    if (curGap < 3.95 && gkPl->kickCooldown <= 0 && gkPl->kickRateCounter >= 0 && !gkPl->isKicking) {
        Vec2 kn = safeNormalize(Vec2(ball.pos.x - gkDisc.pos.x, ball.pos.y - gkDisc.pos.y), Vec2(inwardSign, 0.0));

        // Verify post-kick trajectory NEVER enters own goal (35-tick exact simulation with curve decay & bounces)
        Vec2 simPos = ball.pos;
        Vec2 simVel(ball.speed.x + kn.x * kickStr * bInvM, ball.speed.y + kn.y * kickStr * bInvM);
        Vec2 simGrav = ball.gravity;
        bool risksOwnGoal = false;
        int tmpB = 0;
        double tmpPC = 1e9;
        for (int t = 1; t <= 35; ++t) {
            Vec2 prev = simPos;
            simPos.x += simVel.x;
            simPos.y += simVel.y;
            simVel.x = bDamp * (simVel.x + simGrav.x);
            simVel.y = bDamp * (simVel.y + simGrav.y);
            simGrav.x *= 0.95;
            simGrav.y *= 0.95;
            resolveBallStaticCollisions(authW, ball, simPos, simVel, tmpB, tmpPC);
            if (ownGoal->check(simPos, prev)) {
                risksOwnGoal = true;
                break;
            }
        }

        // Check if kicking straight along `kn` would slam directly into a close opponent's body
        bool hitsCloseBlocker = false;
        if (!shotOnTarget) {
            for (const auto& op : authW.players) {
                if (op.team == 0 || op.team == gkPl->team) continue;
                if (op.discIndex < 0 || op.discIndex >= (int)authW.discs.size()) continue;
                const Disc& oD = authW.discs[op.discIndex];
                double proj = (oD.pos.x - ball.pos.x) * kn.x + (oD.pos.y - ball.pos.y) * kn.y;
                if (proj > 5.0 && proj < 95.0) {
                    double perp = std::abs((oD.pos.x - ball.pos.x) * (-kn.y) + (oD.pos.y - ball.pos.y) * kn.x);
                    if (perp < gkR + bR + 7.0) {
                        hitsCloseBlocker = true;
                        break;
                    }
                }
            }
        }

        Vec2 desiredDir = safeNormalize(desiredKickNormal, Vec2(inwardSign, 0.0));
        double aimAlign = kn.x * desiredDir.x + kn.y * desiredDir.y;

        bool goodClearAngle = (kn.x * inwardSign > 0.14) ||
                              (kn.x * inwardSign > -0.10 && std::abs(kn.y) > 0.68 && std::abs(ball.pos.y - goalCenterY) > goalHalfW * 0.35);

        bool shouldKick = false;
        if (!risksOwnGoal) {
            if (isSoloKickoff && kn.x * inwardSign > 0.25) {
                // 0. Solo kickoff — start play cleanly forward!
                shouldKick = true;
            } else if (activeShotThreat && goodClearAngle) {
                // 1. Live opponent shot save — clear immediately!
                shouldKick = true;
            } else if (panicTackle && goodClearAngle) {
                // 2. Opponent literally tackling us right now (<5.5 ticks) -> pass if aligned, else instant clear!
                if (aimAlign >= 0.78 || !hitsCloseBlocker || (primaryOpp.disc && primaryOpp.gapToBall < 18.0)) {
                    shouldKick = true;
                }
            } else if (preferPassOverClear) {
                // 3. TEAMPLAY PASS: wait until tightly circled onto the exact teammate pass normal!
                // (No more randomly booting teammate back-passes out!)
                double reqAlign = highDanger ? 0.89 : 0.945;
                if (aimAlign >= reqAlign && !hitsCloseBlocker) {
                    shouldKick = true;
                }
            } else if ((activelyDistributing || isOwnGoalKick || highDanger || moderateDanger) && goodClearAngle) {
                // 4. No teammate open -> aim cleanly into our chosen open-lane clearance direction!
                double reqAlign = highDanger ? 0.82 : 0.91;
                if (aimAlign >= reqAlign && !hitsCloseBlocker) {
                    shouldKick = true;
                }
            }
        }
        if (shouldKick) {
            mask |= 16u;
        }
    } else if (rsRoomDetected && curGap > 18.0 && (mask & 15u) != 0) {
        // 7. STRICT EMERGENCY-ONLY SLIDE (👟) & SPRINT (⚡/💨) — ZERO RANDOM CHARGING!
        // Holding bit 16 reduces acceleration by 30% (kickingAcceleration=0.07 vs 0.10), so ONLY EVER charge in
        // two real emergencies: (1) physically unreachable long-range shot dive save, (2) empty-net counter recovery!
        const std::string myAv = gkPl->headlessAvatar.has_value() ? *gkPl->headlessAvatar : std::string();
        bool isPowerBlocked = (myAv == "🚫");
        bool isSlideReady   = (myAv == "👟");
        bool isSprintReady  = (myAv == "⚡" || myAv == "💨");

        if (!isPowerBlocked) {
            if (wantSlideSave) {
                // Release immediately once 👟/⚡ is ready; otherwise charge ONLY when flight time >=25t
                if (!isSlideReady && !isSprintReady) {
                    mask |= 16u;
                }
            } else if (wantEmergencySprint && curGap > 65.0) {
                // Emergency empty-net recovery sprint when caught far upfield on a breakaway
                if (!isSprintReady) {
                    mask |= 16u;
                }
            }
        }
    }

    return mask;
}

} // namespace haxball

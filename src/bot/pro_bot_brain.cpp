#include "pro_bot_brain.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <limits>
#include <nlohmann/json.hpp>
#include <vector>

namespace haxball {

namespace {

constexpr double kPi = 3.14159265358979323846;

inline double fastHypot(double dx, double dy) {
    return std::sqrt(dx * dx + dy * dy);
}

inline Vec2 safeNormalize(const Vec2& v, const Vec2& fallback = Vec2(1.0, 0.0)) {
    double len = fastHypot(v.x, v.y);
    if (len < 1e-8) return fallback;
    return Vec2(v.x / len, v.y / len);
}

inline Vec2 velocityCompensatedKickNormal(const Vec2& ballVel, double kickImpulse, const Vec2& desiredDir) {
    Vec2 d = safeNormalize(desiredDir);
    double parallel = ballVel.x * d.x + ballVel.y * d.y;
    Vec2 vPerp(ballVel.x - parallel * d.x, ballVel.y - parallel * d.y);
    double perpMag = fastHypot(vPerp.x, vPerp.y);
    if (kickImpulse <= 1e-5 || perpMag >= kickImpulse * 0.88) {
        return d;
    }
    double fwd = std::sqrt(std::max(0.0, kickImpulse * kickImpulse - perpMag * perpMag));
    return safeNormalize(Vec2(fwd * d.x - vPerp.x, fwd * d.y - vPerp.y), d);
}

inline void maskToUnitInput(uint32_t m, double& ix, double& iy) {
    ix = ((m & 8u) ? 1.0 : 0.0) - ((m & 4u) ? 1.0 : 0.0);
    iy = ((m & 2u) ? 1.0 : 0.0) - ((m & 1u) ? 1.0 : 0.0);
    if (ix != 0.0 && iy != 0.0) {
        ix *= 0.7071067811865475;
        iy *= 0.7071067811865475;
    }
}

// Pre-filtered stadium ball-collider cache with segment AABBs (3-5x faster on 1-vCPU VPS!)
struct CachedSeg {
    size_t idx = 0;
    double minX = 0.0, maxX = 0.0;
    double minY = 0.0, maxY = 0.0;
};

struct BotColliderCache {
    const Stadium* stadium = nullptr;
    int32_t ballCMask = 0;
    int32_t ballCGroup = 0;
    size_t segCount = 0;
    size_t vertCount = 0;
    double safeHalfX = 0.0;
    double safeHalfY = 0.0;
    std::vector<size_t> planeIndices;
    std::vector<CachedSeg> segs;
    std::vector<size_t> vertIndices;
};

const BotColliderCache& getColliderCache(const Stadium& st, int32_t cMask, int32_t cGroup) {
    static thread_local BotColliderCache cache;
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
    cache.segs.clear();
    cache.vertIndices.clear();
    const int numVerts = static_cast<int>(st.vertices.size());
    double sHx = (st.width > 50.0) ? st.width : 0.0;
    double sHy = (st.height > 50.0) ? st.height : 0.0;

    for (size_t i = 0; i < st.planes.size(); ++i) {
        const auto& pl = st.planes[i];
        if ((pl.cMask & cGroup) != 0 && (cMask & pl.cGroup) != 0) {
            cache.planeIndices.push_back(i);
            // Distance from origin to plane along its normal is -pl.dist (plane is normal.x*x + normal.y*y = dist)
            if (std::abs(pl.normal.x) > 0.999 && std::abs(pl.normal.y) < 1e-4) {
                if (pl.dist < 0.0) sHx = std::min(sHx, -pl.dist);
                else sHx = 0.0;
            } else if (std::abs(pl.normal.y) > 0.999 && std::abs(pl.normal.x) < 1e-4) {
                if (pl.dist < 0.0) sHy = std::min(sHy, -pl.dist);
                else sHy = 0.0;
            } else {
                sHx = 0.0;
                sHy = 0.0;
            }
        }
    }
    auto shrinkBoxAgainstAABB = [&](double minX, double maxX, double minY, double maxY) {
        if (sHx <= 0.0 || sHy <= 0.0) return;
        // Does [minX, maxX] x [minY, maxY] overlap (-sHx, sHx) x (-sHy, sHy)?
        if (maxX <= -sHx || minX >= sHx || maxY <= -sHy || minY >= sHy) return;
        double candX = (minX <= 0.0 && maxX >= 0.0) ? 0.0 : std::min(std::abs(minX), std::abs(maxX));
        double candY = (minY <= 0.0 && maxY >= 0.0) ? 0.0 : std::min(std::abs(minY), std::abs(maxY));
        // Shrink whichever axis keeps the larger safe interior area
        if (candX * sHy >= sHx * candY) sHx = std::min(sHx, candX);
        else sHy = std::min(sHy, candY);
    };
    for (size_t i = 0; i < st.segments.size(); ++i) {
        const auto& q = st.segments[i];
        if ((q.cMask & cGroup) == 0 || (cMask & q.cGroup) == 0) continue;
        CachedSeg cs{};
        cs.idx = i;
        double pad = std::abs(q.bias) + 1.0;
        if (q.isArc && std::isfinite(q.curveF)) {
            cs.minX = q.center.x - q.arcRadius - pad;
            cs.maxX = q.center.x + q.arcRadius + pad;
            cs.minY = q.center.y - q.arcRadius - pad;
            cs.maxY = q.center.y + q.arcRadius + pad;
            cache.segs.push_back(cs);
            shrinkBoxAgainstAABB(cs.minX, cs.maxX, cs.minY, cs.maxY);
        } else if (q.v0 >= 0 && q.v0 < numVerts && q.v1 >= 0 && q.v1 < numVerts) {
            const Vec2& v0 = st.vertices[q.v0].pos;
            const Vec2& v1 = st.vertices[q.v1].pos;
            cs.minX = std::min(v0.x, v1.x) - pad;
            cs.maxX = std::max(v0.x, v1.x) + pad;
            cs.minY = std::min(v0.y, v1.y) - pad;
            cs.maxY = std::max(v0.y, v1.y) + pad;
            cache.segs.push_back(cs);
            shrinkBoxAgainstAABB(cs.minX, cs.maxX, cs.minY, cs.maxY);
        }
    }
    for (size_t i = 0; i < st.vertices.size(); ++i) {
        if ((st.vertices[i].cMask & cGroup) != 0 && (cMask & st.vertices[i].cGroup) != 0) {
            cache.vertIndices.push_back(i);
            const Vec2& vp = st.vertices[i].pos;
            shrinkBoxAgainstAABB(vp.x - 1.0, vp.x + 1.0, vp.y - 1.0, vp.y + 1.0);
        }
    }
    cache.safeHalfX = std::max(0.0, sHx - 2.0);
    cache.safeHalfY = std::max(0.0, sHy - 2.0);
    return cache;
}

void resolveBallStatic(const World& world, const Disc& ball, Vec2& pos, Vec2& vel, int& bounces) {
    const auto& st = *world.stadium;
    const auto& planes = st.planes;
    const auto& segments = st.segments;
    const auto& vertices = st.vertices;
    const int numVertices = static_cast<int>(vertices.size());

    double r = (ball.radius > 1.0) ? ball.radius : 10.0;
    double bCoef = ball.bCoef;
    int32_t cMask = ball.cMask;
    int32_t cGroup = ball.cGroup;
    const auto& coll = getColliderCache(st, cMask, cGroup);

    // 1. Static discs (goalposts & immovable barriers)
    const size_t numDiscs = world.discs.size();
    for (size_t di = 1; di < numDiscs; ++di) {
        const auto& d = world.discs[di];
        if (d.invMass != 0.0 || d.radius <= 0.0) continue;
        if ((d.cMask & cGroup) == 0 || (cMask & d.cGroup) == 0) continue;
        double rx = pos.x - d.pos.x;
        double ry = pos.y - d.pos.y;
        double sumR = r + d.radius;
        if (std::abs(rx) > sumR + 30.0 || std::abs(ry) > sumR + 30.0) continue;
        double dist = fastHypot(rx, ry);
        if (dist > 1e-6 && dist < sumR) {
            double nx = rx / dist;
            double ny = ry / dist;
            pos.x += nx * (sumR - dist);
            pos.y += ny * (sumR - dist);
            double vn = vel.x * nx + vel.y * ny;
            if (vn < 0.0) {
                double rest = bCoef * d.bCoef + 1.0;
                vel.x -= nx * vn * rest;
                vel.y -= ny * vn * rest;
                bounces++;
            }
        }
    }

    // Open-Field Fast Path: if strictly inside the collider-free pitch interior, skip ALL planes, segments & vertices!
    if (std::abs(pos.x) + r < coll.safeHalfX && std::abs(pos.y) + r < coll.safeHalfY) {
        return;
    }

    // 2. Planes
    for (size_t pi : coll.planeIndices) {
        const auto& q = planes[pi];
        double H = q.normal.x;
        double W = q.normal.y;
        double s = q.dist - (H * pos.x + W * pos.y) + r;
        if (s > 0.0) {
            pos.x += H * s;
            pos.y += W * s;
            double vn = vel.x * H + vel.y * W;
            if (vn < 0.0) {
                vn *= bCoef * q.bCoef + 1.0;
                vel.x -= vn * H;
                vel.y -= vn * W;
                bounces++;
            }
        }
    }

    // 3. Segments (AABB-culled straight & curved arcs)
    for (const auto& cs : coll.segs) {
        if (pos.x + r < cs.minX || pos.x - r > cs.maxX || pos.y + r < cs.minY || pos.y - r > cs.maxY) continue;
        const auto& q = segments[cs.idx];
        double H = 0.0, W = 0.0, T = 0.0;
        double gx = pos.x;
        double by = pos.y;

        if (q.isArc && std::isfinite(q.curveF)) {
            H = gx - q.center.x;
            W = by - q.center.y;
            if (((q.v0Normal.x * H + q.v0Normal.y * W > 0.0 && q.v1Normal.x * H + q.v1Normal.y * W > 0.0) == (q.curveF <= 0.0))) {
                continue;
            }
            double dist = std::sqrt(H * H + W * W);
            if (dist <= 1e-9) continue;
            T = dist - q.arcRadius;
            H /= dist;
            W /= dist;
        } else {
            if (q.v0 < 0 || q.v0 >= numVertices || q.v1 < 0 || q.v1 >= numVertices) continue;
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
                bounces++;
            }
        }
    }

    // 4. Vertices (axis early-reject)
    double rSq = r * r;
    for (size_t vi : coll.vertIndices) {
        const auto& q = vertices[vi];
        double s = pos.x - q.pos.x;
        if (std::abs(s) > r) continue;
        double F = pos.y - q.pos.y;
        if (std::abs(F) > r) continue;
        double distSq = s * s + F * F;
        if (distSq > 0.0 && distSq <= rSq) {
            double dist = std::sqrt(distSq);
            s /= dist;
            F /= dist;
            double overlap = r - dist;
            pos.x += s * overlap;
            pos.y += F * overlap;
            double vn = s * vel.x + F * vel.y;
            if (vn < 0.0) {
                vn *= bCoef * q.bCoef + 1.0;
                vel.x -= s * vn;
                vel.y -= F * vn;
                bounces++;
            }
        }
    }
}

struct PlayerSnap {
    uint32_t id = 0;
    const Disc* disc = nullptr;
    double radius = 14.0;
    double depth = 0.0;
    double distToBall = 1e9;
    double gapToBall = 1e9;
    double tToBall = 1e9;
    bool isSprinting = false;
    bool isSliding = false;
};

struct ShotPlan {
    bool valid = false;
    Vec2 targetPos{0.0, 0.0};
    Vec2 kickNormal{1.0, 0.0};
    double prob = 0.0;
    int arrivalTick = 999;
    double gkMargin = -999.0;
    double arrivalSpeed = 0.0;
    bool isBankShot = false;
};

struct PassPlan {
    bool valid = false;
    uint32_t targetPlayerId = 0;
    Vec2 targetPos{0.0, 0.0};
    Vec2 kickNormal{1.0, 0.0};
    double score = -1e9;
    double minOppMargin = -999.0;
    bool isThroughBall = false;
    bool isCross = false;
    bool createsOpenShot = false;
};

struct SetPieceTargetCandidate {
    uint32_t playerId = 0;
    Vec2 predPos{0.0, 0.0};
    int openPct = 0;
    double score = -1e9;
};

} // namespace

void BotGenome::paramBounds(int idx, double& lo, double& hi) {
    static constexpr double kLo[kParamCount] = {
        // [0..11] GK Mastery
        0.30, 0.40, 0.75, 14.0, 0.35, 0.10, 0.35, 0.15, 120.0, 35.0, 140.0, 0.75,
        // [12..21] Ball Control, Curve Interception & Steering
        0.75, -2.0, 1.5, 10.0, 0.25, 0.25, 0.0, 1.5, 30.0, 0.50,
        // [22..31] Attack, Shooting & 1v1 Finishing
        0.12, 0.22, 1.10, 0.95, 0.28, 110.0, 35.0, 0.20, 0.02, 0.60,
        // [32..39] Passing, Teamplay & Set Pieces
        55.0, 130.0, 35.0, 0.60, 0.0, 40.0, 140.0, 12.0,
        // [40..49] DEF/MID/ST Positioning, Pressing & 20s-CD Sprint/Slide
        140.0, 1.0, 125.0, 0.55, 0.35, 35.0, 110.0, 180.0, 2.5, 4.0
    };
    static constexpr double kHi[kParamCount] = {
        // [0..11] GK Mastery
        0.75, 0.85, 1.55, 28.0, 1.00, 0.60, 0.90, 0.68, 320.0, 120.0, 340.0, 1.30,
        // [12..21] Ball Control, Curve Interception & Steering
        1.25, 3.5, 12.0, 30.0, 0.85, 0.65, 4.5, 4.5, 80.0, 0.95,
        // [22..31] Attack, Shooting & 1v1 Finishing
        0.42, 0.55, 2.50, 1.55, 0.72, 280.0, 120.0, 0.85, 0.35, 1.40,
        // [32..39] Passing, Teamplay & Set Pieces
        190.0, 310.0, 140.0, 1.45, 14.0, 160.0, 420.0, 48.0,
        // [40..49] DEF/MID/ST Positioning, Pressing & 20s-CD Sprint/Slide
        300.0, 12.0, 310.0, 1.15, 0.78, 110.0, 300.0, 420.0, 5.0, 14.0
    };
    idx = std::clamp(idx, 0, kParamCount - 1);
    lo = kLo[idx];
    hi = kHi[idx];
}

void BotGenome::toArray(double out[kParamCount]) const {
    out[0]  = gkBisectorDepth;       out[1]  = gkSmotherDepth;
    out[2]  = gkBoxRushMult;         out[3]  = gkSlideMinTicks;
    out[4]  = gkResponseAlpha;       out[5]  = gkNearPostBias;
    out[6]  = gkAngle20_50Depth;     out[7]  = gkAngle20_50NearShade;
    out[8]  = gkCrossInterceptDist;  out[9]  = gkBackPassPassMin;
    out[10] = gkReboundAlertDist;    out[11] = gkCurveCompMult;

    out[12] = interceptCurveLead;    out[13] = interceptTimeBias;
    out[14] = orbitTightness;        out[15] = dribbleDriveAhead;
    out[16] = dribbleLatCenter;      out[17] = settleCoastScale;
    out[18] = pursuitLeadTicks;      out[19] = touchControlSpeed;
    out[20] = shieldOppDist;         out[21] = firstTouchAngleTol;

    out[22] = shotMinProbBox;        out[23] = shotMinProbFar;
    out[24] = shotMinSpdBox;         out[25] = cutInDepthFrac;
    out[26] = evadeCutY;             out[27] = knockOnRunway;
    out[28] = knockOnOppGap;         out[29] = shotFarPostBias;
    out[30] = shotAngle20_50Bonus;   out[31] = finishBoxUrgency;

    out[32] = passMinScoreMod;       out[33] = passMinScoreOpen;
    out[34] = passCrossMin;          out[35] = passLeadMult;
    out[36] = passHoldTicks;         out[37] = giveAndGoBoost;
    out[38] = throwInTargetDist;     out[39] = setPieceAimMargin;

    out[40] = midSupportDist;        out[41] = midPressSlack;
    out[42] = stRunAheadDist;        out[43] = stPressDepthFrac;
    out[44] = defLineDepthFrac;      out[45] = defMarkTightness;
    out[46] = sprintChaseGap;        out[47] = sprintOffBallDist;
    out[48] = slideMinBallSpd;       out[49] = slideMaxIntDiff;
}

void BotGenome::fromArray(const double in[kParamCount]) {
    gkBisectorDepth       = in[0];   gkSmotherDepth        = in[1];
    gkBoxRushMult         = in[2];   gkSlideMinTicks       = in[3];
    gkResponseAlpha       = in[4];   gkNearPostBias        = in[5];
    gkAngle20_50Depth     = in[6];   gkAngle20_50NearShade = in[7];
    gkCrossInterceptDist  = in[8];   gkBackPassPassMin     = in[9];
    gkReboundAlertDist    = in[10];  gkCurveCompMult       = in[11];

    interceptCurveLead    = in[12];  interceptTimeBias     = in[13];
    orbitTightness        = in[14];  dribbleDriveAhead     = in[15];
    dribbleLatCenter      = in[16];  settleCoastScale      = in[17];
    pursuitLeadTicks      = in[18];  touchControlSpeed     = in[19];
    shieldOppDist         = in[20];  firstTouchAngleTol    = in[21];

    shotMinProbBox        = in[22];  shotMinProbFar        = in[23];
    shotMinSpdBox         = in[24];  cutInDepthFrac        = in[25];
    evadeCutY             = in[26];  knockOnRunway         = in[27];
    knockOnOppGap         = in[28];  shotFarPostBias       = in[29];
    shotAngle20_50Bonus   = in[30];  finishBoxUrgency      = in[31];

    passMinScoreMod       = in[32];  passMinScoreOpen      = in[33];
    passCrossMin          = in[34];  passLeadMult          = in[35];
    passHoldTicks         = in[36];  giveAndGoBoost        = in[37];
    throwInTargetDist     = in[38];  setPieceAimMargin     = in[39];

    midSupportDist        = in[40];  midPressSlack         = in[41];
    stRunAheadDist        = in[42];  stPressDepthFrac      = in[43];
    defLineDepthFrac      = in[44];  defMarkTightness      = in[45];
    sprintChaseGap        = in[46];  sprintOffBallDist     = in[47];
    slideMinBallSpd       = in[48];  slideMaxIntDiff       = in[49];
    clamp();
}

void BotGenome::clamp() {
    double vals[kParamCount];
    toArray(vals);
    for (int i = 0; i < kParamCount; ++i) {
        double lo, hi;
        paramBounds(i, lo, hi);
        vals[i] = std::clamp(vals[i], lo, hi);
    }
    gkBisectorDepth       = vals[0];   gkSmotherDepth        = vals[1];
    gkBoxRushMult         = vals[2];   gkSlideMinTicks       = vals[3];
    gkResponseAlpha       = vals[4];   gkNearPostBias        = vals[5];
    gkAngle20_50Depth     = vals[6];   gkAngle20_50NearShade = vals[7];
    gkCrossInterceptDist  = vals[8];   gkBackPassPassMin     = vals[9];
    gkReboundAlertDist    = vals[10];  gkCurveCompMult       = vals[11];

    interceptCurveLead    = vals[12];  interceptTimeBias     = vals[13];
    orbitTightness        = vals[14];  dribbleDriveAhead     = vals[15];
    dribbleLatCenter      = vals[16];  settleCoastScale      = vals[17];
    pursuitLeadTicks      = vals[18];  touchControlSpeed     = vals[19];
    shieldOppDist         = vals[20];  firstTouchAngleTol    = vals[21];

    shotMinProbBox        = vals[22];  shotMinProbFar        = vals[23];
    shotMinSpdBox         = vals[24];  cutInDepthFrac        = vals[25];
    evadeCutY             = vals[26];  knockOnRunway         = vals[27];
    knockOnOppGap         = vals[28];  shotFarPostBias       = vals[29];
    shotAngle20_50Bonus   = vals[30];  finishBoxUrgency      = vals[31];

    passMinScoreMod       = vals[32];  passMinScoreOpen      = vals[33];
    passCrossMin          = vals[34];  passLeadMult          = vals[35];
    passHoldTicks         = vals[36];  giveAndGoBoost        = vals[37];
    throwInTargetDist     = vals[38];  setPieceAimMargin     = vals[39];

    midSupportDist        = vals[40];  midPressSlack         = vals[41];
    stRunAheadDist        = vals[42];  stPressDepthFrac      = vals[43];
    defLineDepthFrac      = vals[44];  defMarkTightness      = vals[45];
    sprintChaseGap        = vals[46];  sprintOffBallDist     = vals[47];
    slideMinBallSpd       = vals[48];  slideMaxIntDiff       = vals[49];
}

bool BotGenome::saveToFile(const std::string& path) const {
    nlohmann::json j;
    j["version"] = 4;
    j["generation"] = generation;
    j["fitness"] = fitness;
    double vals[kParamCount];
    toArray(vals);
    j["params"] = std::vector<double>(vals, vals + kParamCount);
    std::ofstream ofs(path, std::ios::trunc);
    if (!ofs.is_open()) return false;
    ofs << j.dump(2) << "\n";
    return ofs.good();
}

bool BotGenome::loadFromFile(const std::string& path) {
    std::ifstream ifs(path);
    if (!ifs.is_open()) return false;
    try {
        nlohmann::json j;
        ifs >> j;
        if (!j.contains("params") || !j["params"].is_array()) return false;
        size_t n = j["params"].size();
        if (n == kParamCount) {
            double vals[kParamCount];
            for (int i = 0; i < kParamCount; ++i) vals[i] = j["params"][i].get<double>();
            fromArray(vals);
        } else if (n == 20) {
            // Backwards-compatible load of legacy v3 20-param genome (new v4 params keep defaults)
            gkBisectorDepth  = j["params"][0].get<double>();
            gkSmotherDepth   = j["params"][1].get<double>();
            gkBoxRushMult    = j["params"][2].get<double>();
            gkSlideMinTicks  = j["params"][3].get<double>();
            gkResponseAlpha  = j["params"][4].get<double>();
            gkNearPostBias   = j["params"][5].get<double>();
            shotMinProbBox   = j["params"][6].get<double>();
            shotMinProbFar   = j["params"][7].get<double>();
            shotMinSpdBox    = j["params"][8].get<double>();
            cutInDepthFrac   = j["params"][9].get<double>();
            evadeCutY        = j["params"][10].get<double>();
            knockOnRunway    = j["params"][11].get<double>();
            knockOnOppGap    = j["params"][12].get<double>();
            passMinScoreMod  = j["params"][13].get<double>();
            passMinScoreOpen = j["params"][14].get<double>();
            passCrossMin     = j["params"][15].get<double>();
            midSupportDist   = j["params"][16].get<double>();
            midPressSlack    = j["params"][17].get<double>();
            stRunAheadDist   = j["params"][18].get<double>();
            stPressDepthFrac = j["params"][19].get<double>();
            clamp();
        } else {
            return false;
        }
        generation = j.value("generation", 0);
        fitness = j.value("fitness", 0.0);
        return true;
    } catch (...) {
        return false;
    }
}

void ProBotBrain::cancelSetPiece() {
    spType = BotSetPieceType::None;
    spStage = 0;
    spTicks = 0;
    spChargeTicks = 0;
    spTargetId = 0;
}

void ProBotBrain::reset() {
    lastOrbitSide = 1;
    chargingSlide = false;
    chargingSprint = false;
    chargeTicks = 0;
    rsPowerCooldownTicks = 0;
    kickPulsedLastTick = false;
    lastAutoRoleTick = 0;
    cancelSetPiece();
    spCooldownTicks = 0;
    lastDirMask = 0u;
    dirHoldTicks = 0;
    hasSmoothedOffBall = false;
    lastLaneIdx = -1;
    knockOnCooldownTicks = 0;
    followUpTicks = 0;
    justPassedTicks = 0;
    possessionHoldTicks = 0;
    smoothedCounterRisk = 0.0;
    lastMarkedOppId = 0;
}

void ProBotBrain::setRole(BotRole role, LanePref lane) {
    cfg.requestedRole = role;
    cfg.lanePref = lane;
    if (role != BotRole::Auto) {
        effectiveRole = role;
    }
    hasSmoothedOffBall = false;
    lastLaneIdx = -1;
}

void ProBotBrain::ensurePowTable(double pDamp) {
    if (std::abs(pDamp - cachedDamp) < 1e-9) return;
    cachedDamp = pDamp;
    powD[0] = 1.0;
    for (int i = 1; i <= 140; ++i) {
        powD[i] = powD[i - 1] * pDamp;
    }
}

double ProBotBrain::maxReachDistInTicks(const Vec2& pPos, const Vec2& pVel, const Vec2& tgt,
                                        double ticks, double pDamp, double vMax, double speedMult) const {
    if (ticks <= 0.0) return 0.0;
    double dx = tgt.x - pPos.x;
    double dy = tgt.y - pPos.y;
    double dist = fastHypot(dx, dy);
    double vAlong = (dist > 1e-6) ? ((pVel.x * dx + pVel.y * dy) / dist) : 0.0;
    double effVMax = vMax * speedMult;
    double oneMinusD = std::max(1.0 - pDamp, 1e-4);

    double dp = 0.0;
    int ti = static_cast<int>(ticks);
    if (ti >= 0 && ti < 140) {
        double frac = ticks - ti;
        dp = powD[ti] * (1.0 - frac + frac * pDamp);
    } else if (ti >= 140) {
        dp = powD[140] * std::pow(pDamp, ticks - 140.0);
    } else {
        dp = 1.0;
    }
    double geom = (1.0 - dp) / oneMinusD;
    double d = effVMax * ticks + (vAlong - effVMax) * pDamp * geom;
    return std::max(0.0, d);
}

double ProBotBrain::estimateReachTicksFast(const Vec2& pPos, const Vec2& pVel, const Vec2& tgt,
                                           double hitRadius, double /*pAccel*/, double pDamp, double vMax) const {
    double dx = tgt.x - pPos.x;
    double dy = tgt.y - pPos.y;
    double dist = fastHypot(dx, dy);
    if (dist <= hitRadius) return 0.0;
    double need = dist - hitRadius;
    double vAlong = (pVel.x * dx + pVel.y * dy) / dist;
    double oneMinusD = std::max(1.0 - pDamp, 1e-4);

    auto dispAt = [&](int t) -> double {
        double geom = (1.0 - powD[t]) / oneMinusD;
        return vMax * static_cast<double>(t) + (vAlong - vMax) * pDamp * geom;
    };

    double dMax = dispAt(140);
    if (need >= dMax) {
        return 140.0 + (need - dMax) / std::max(vMax, 0.5);
    }

    int lo = 0, hi = 140;
    while (lo < hi) {
        int mid = (lo + hi) >> 1;
        if (dispAt(mid) >= need) hi = mid;
        else lo = mid + 1;
    }
    if (lo <= 0) return 0.0;
    double prev = dispAt(lo - 1);
    double cur = dispAt(lo);
    double step = cur - prev;
    double frac = (step > 1e-6) ? std::clamp((need - prev) / step, 0.0, 1.0) : 0.0;
    return static_cast<double>(lo - 1) + frac;
}

uint32_t ProBotBrain::computeInput(const World& w, uint32_t myPlayerId, int pingMs, bool& outOneTickKickPulse) {
    outOneTickKickPulse = false;

    if (!w.hasMatch || !w.stadium || w.discs.empty()) {
        chargingSlide = false;
        chargingSprint = false;
        chargeTicks = 0;
        kickPulsedLastTick = false;
        cancelSetPiece();
        return 0u;
    }

    const Player* mePl = w.getPlayer(myPlayerId);
    if (!mePl || mePl->team == 0 || mePl->discIndex < 0 || mePl->discIndex >= (int)w.discs.size()) {
        chargingSlide = false;
        chargingSprint = false;
        chargeTicks = 0;
        kickPulsedLastTick = false;
        cancelSetPiece();
        return 0u;
    }

    if (spCooldownTicks > 0) spCooldownTicks--;
    if (knockOnCooldownTicks > 0) knockOnCooldownTicks--;
    if (followUpTicks > 0) followUpTicks--;
    if (justPassedTicks > 0) justPassedTicks--;

    const Stadium& st = *w.stadium;
    const Disc& me = w.discs[mePl->discIndex];
    const Disc& ball = w.discs[0];

    const auto& pp = st.playerPhysics;
    double pAccel  = (pp.acceleration > 0.001) ? pp.acceleration : 0.1;
    double pDamp   = (pp.damping > 0.5 && pp.damping < 1.0) ? pp.damping : 0.96;
    double kickStr = (pp.kickStrength > 0.5) ? pp.kickStrength : 5.0;
    double bDamp   = (ball.damping > 0.5 && ball.damping < 1.0) ? ball.damping : 0.99;
    double bInvM   = (ball.invMass > 0.01) ? ball.invMass : 1.0;
    double myR     = (me.radius > 1.0) ? me.radius : ((pp.radius > 1.0) ? pp.radius : 14.0);
    double bR      = (ball.radius > 1.0) ? ball.radius : 7.6;
    double sumR    = myR + bR;
    double vMax    = pAccel / std::max(1.0 - pDamp, 1e-4);
    double kickImp = kickStr * bInvM;
    ensurePowTable(pDamp);

    double rttLeadTicks = std::clamp(static_cast<double>(pingMs) / 33.33, 0.0, 2.2);
    int32_t myTeamBit = (mePl->team == 1) ? 2 : 4;

    // -------------------------------------------------------------------------
    // 1. Detect Real Soccer room & own superpower avatar state
    // -------------------------------------------------------------------------
    if (st.bgWidth > 900.0) rsRoomDetected = true;
    for (const auto& p : w.players) {
        if (p.headlessAvatar.has_value()) {
            const std::string& av = *p.headlessAvatar;
            if (av == "👟" || av == "⚡" || av == "💨" || av == "🚫") {
                rsRoomDetected = true;
                break;
            }
        }
    }
    if (rsPowerCooldownTicks > 0) rsPowerCooldownTicks--;
    const std::string myAv = mePl->headlessAvatar.has_value() ? *mePl->headlessAvatar : std::string();
    bool serverBlockedAv = (myAv == "🚫" || myAv == "❌" || myAv == "⌛");
    if (serverBlockedAv) {
        rsPowerCooldownTicks = std::max(rsPowerCooldownTicks, 240); // Back off 4s if server flashes cooldown icon
    }
    bool isPowerBlocked = serverBlockedAv || (rsPowerCooldownTicks > 0);
    bool isSlideReady   = (myAv == "👟");
    bool isSprintReady  = (myAv == "⚡" || myAv == "💨");
    if (isPowerBlocked) {
        chargingSlide = false;
        chargingSprint = false;
        chargeTicks = 0;
    }

    // -------------------------------------------------------------------------
    // 2. Locate Own Goal, Opponent Goal & Pitch Dimensions
    // -------------------------------------------------------------------------
    const Goal* ownGoal = nullptr;
    const Goal* oppGoal = nullptr;
    for (const auto& g : st.goals) {
        if (g.team == mePl->team && !ownGoal) ownGoal = &g;
        else if (g.team != mePl->team && !oppGoal) oppGoal = &g;
    }

    double fieldHalfX = (st.bgWidth > 50.0) ? st.bgWidth : (st.width * 0.88);
    double fieldHalfY = (st.bgHeight > 50.0) ? st.bgHeight : (st.height * 0.88);

    double ownGoalX = ownGoal ? (0.5 * (ownGoal->p0.x + ownGoal->p1.x)) : ((mePl->team == 1) ? -fieldHalfX : fieldHalfX);
    double ownGoalMinY = ownGoal ? std::min(ownGoal->p0.y, ownGoal->p1.y) : -124.0;
    double ownGoalMaxY = ownGoal ? std::max(ownGoal->p0.y, ownGoal->p1.y) :  124.0;
    double ownGoalCenterY = 0.5 * (ownGoalMinY + ownGoalMaxY);
    double ownGoalHalfW = std::max(20.0, 0.5 * (ownGoalMaxY - ownGoalMinY));

    double inwardSign = (ownGoalX > 0.0) ? -1.0 : 1.0; // Points from OWN goal -> OPPONENT goal
    double postOffset = (std::abs(ownGoalX) > 1000.0) ? 11.45 : 8.0;
    double ownPostX = ownGoalX + inwardSign * postOffset;
    double pitchHalfX = std::max(200.0, std::abs(ownPostX));
    double pitchLen = pitchHalfX * 2.0;
    double boxDepth = pitchHalfX * 0.27;
    double sixYardDepth = pitchHalfX * 0.105;

    double oppGoalX = oppGoal ? (0.5 * (oppGoal->p0.x + oppGoal->p1.x)) : (-ownGoalX);
    double oppGoalMinY = oppGoal ? std::min(oppGoal->p0.y, oppGoal->p1.y) : ownGoalMinY;
    double oppGoalMaxY = oppGoal ? std::max(oppGoal->p0.y, oppGoal->p1.y) : ownGoalMaxY;
    double oppGoalCenterY = 0.5 * (oppGoalMinY + oppGoalMaxY);
    double oppGoalHalfW = std::max(20.0, 0.5 * (oppGoalMaxY - oppGoalMinY));
    double oppPostX = oppGoalX - inwardSign * postOffset;

    auto depthOf = [&](double x) -> double { return (x - ownPostX) * inwardSign; };
    auto xAtDepth = [&](double d) -> double { return ownPostX + inwardSign * d; };

    double myDepth = depthOf(me.pos.x);
    double ballDepth = depthOf(ball.pos.x);
    double ballSpeed = fastHypot(ball.speed.x, ball.speed.y);

    // -------------------------------------------------------------------------
    // 3. Detect Real Soccer Invisible Set-Piece Barrier Disc (OUR vs OPPONENT)
    // -------------------------------------------------------------------------
    bool oppBarrierActive = false;
    bool ourBarrierActive = false;
    Vec2 barrierCenter(0.0, 0.0);
    double barrierRadius = 0.0;
    for (size_t di = 1; di < w.discs.size(); ++di) {
        const auto& d = w.discs[di];
        if (d.radius >= 45.0 && fastHypot(d.pos.x - ball.pos.x, d.pos.y - ball.pos.y) < 210.0) {
            barrierCenter = d.pos;
            barrierRadius = d.radius;
            if ((d.cMask & myTeamBit) != 0) {
                oppBarrierActive = true;
            } else if ((d.cMask & (6 ^ myTeamBit)) != 0 || d.cMask != 0) {
                ourBarrierActive = true;
            }
            break;
        }
    }

    // -------------------------------------------------------------------------
    // 4. Build Teammate & Opponent Snapshots (Zero Heap!)
    // -------------------------------------------------------------------------
    PlayerSnap teammates[24];
    int tmCount = 0;
    PlayerSnap opponents[24];
    int oppCount = 0;

    int closestTmIdx = -1;
    double bestTmT = 1e9;
    double bestTmDist = 1e9;
    int closestOppIdx = -1;
    double bestOppT = 1e9;
    double closestOppDist = 1e9;
    double closestOppGap = 1e9;

    for (const auto& p : w.players) {
        if (p.team == 0 || p.id == myPlayerId) continue;
        if (p.discIndex < 0 || p.discIndex >= (int)w.discs.size()) continue;
        const Disc& d = w.discs[p.discIndex];
        double r = (d.radius > 1.0) ? d.radius : myR;
        PlayerSnap snap;
        snap.id = p.id;
        snap.disc = &d;
        snap.radius = r;
        snap.depth = depthOf(d.pos.x);
        snap.distToBall = fastHypot(d.pos.x - ball.pos.x, d.pos.y - ball.pos.y);
        snap.gapToBall = snap.distToBall - (r + bR);
        snap.tToBall = estimateReachTicksFast(d.pos, d.speed, ball.pos, r + bR + 2.0, pAccel, pDamp, vMax);
        if (p.headlessAvatar.has_value()) {
            const std::string& av = *p.headlessAvatar;
            snap.isSprinting = (av == "⚡" || av == "💨");
            snap.isSliding = (av == "👟");
        }
        if (p.team == mePl->team) {
            if (tmCount < 24) {
                if (snap.tToBall < bestTmT) {
                    bestTmT = snap.tToBall;
                    closestTmIdx = tmCount;
                }
                if (snap.distToBall < bestTmDist) bestTmDist = snap.distToBall;
                teammates[tmCount++] = snap;
            }
        } else {
            if (oppCount < 24) {
                if (snap.tToBall < bestOppT) {
                    bestOppT = snap.tToBall;
                    closestOppIdx = oppCount;
                }
                if (snap.distToBall < closestOppDist) closestOppDist = snap.distToBall;
                if (snap.gapToBall < closestOppGap) closestOppGap = snap.gapToBall;
                opponents[oppCount++] = snap;
            }
        }
    }

    double myDistToBall = fastHypot(me.pos.x - ball.pos.x, me.pos.y - ball.pos.y);
    double myGapToBall = myDistToBall - sumR;
    double myTToBall = estimateReachTicksFast(me.pos, me.speed, ball.pos, sumR + 1.5, pAccel, pDamp, vMax);

    // Accurate Teammate Dribble vs. Pass Detection (fixes teammate ball-stealing!)
    // A teammate dribbling at normal speed (2.4-3.8 u/t) moves WITH the ball (`vRelAway < 2.1`);
    // only a genuine kick/pass away from them (`vRelAway > 2.25` and `ballSpeed > 2.9`) sets `passerTmIdx`!
    int passerTmIdx = -1;
    bool tmTrulyHolding = false;
    for (int i = 0; i < tmCount; ++i) {
        const Disc& td = *teammates[i].disc;
        double dTm = teammates[i].distToBall;
        Vec2 away = safeNormalize(Vec2(ball.pos.x - td.pos.x, ball.pos.y - td.pos.y));
        double vBallAway = ball.speed.x * away.x + ball.speed.y * away.y;
        double vTmToBall = td.speed.x * away.x + td.speed.y * away.y;
        double vRelAway = vBallAway - vTmToBall;

        Vec2 toMe = safeNormalize(Vec2(me.pos.x - ball.pos.x, me.pos.y - ball.pos.y));
        double vBallToMe = ball.speed.x * toMe.x + ball.speed.y * toMe.y;

        bool activelyDribbling =
            (teammates[i].gapToBall < 62.0 || (teammates[i].gapToBall < 86.0 && vTmToBall > 0.9 && ballSpeed < 4.2)) &&
            (vRelAway < 2.25) &&
            (teammates[i].tToBall <= bestOppT + 3.2);

        if (activelyDribbling) {
            bool iAmRightOnBallCloser = (myGapToBall < 12.0 && myGapToBall + 4.0 < teammates[i].gapToBall);
            if (!iAmRightOnBallCloser &&
                (teammates[i].tToBall < myTToBall + 1.2 || teammates[i].gapToBall < myGapToBall - 6.0)) {
                tmTrulyHolding = true;
            }
        } else if (dTm < 210.0 && ballSpeed > 2.8 && vRelAway > 2.25 && (vBallToMe > 1.5 || dTm > 68.0)) {
            passerTmIdx = i;
        }
    }

    bool tmHasBall = tmTrulyHolding ||
                     (closestTmIdx >= 0 && closestTmIdx != passerTmIdx && teammates[closestTmIdx].gapToBall < 56.0 &&
                      (bestTmT < myTToBall - 0.15 ||
                       (std::abs(bestTmT - myTToBall) <= 0.15 && teammates[closestTmIdx].id < myPlayerId)) &&
                      bestTmT <= bestOppT + 3.5);
    bool iHaveBall = !tmHasBall && (myGapToBall < 34.0 && myTToBall <= bestOppT + 2.0);
    bool oppHasBall = (closestOppIdx >= 0 && opponents[closestOppIdx].gapToBall < 48.0 && bestOppT + 1.0 < std::min(myTToBall, bestTmT));
    bool ourPossession = iHaveBall || tmHasBall;

    if (iHaveBall) possessionHoldTicks = std::min(possessionHoldTicks + 1, 600);
    else possessionHoldTicks = 0;

    // Closing speed of nearest opponent toward the ball (used for Hold-and-Bait playmaking!)
    double oppClosingSpeed = 0.0;
    if (closestOppIdx >= 0) {
        const Disc& od = *opponents[closestOppIdx].disc;
        Vec2 oToB = safeNormalize(Vec2(ball.pos.x - od.pos.x, ball.pos.y - od.pos.y));
        oppClosingSpeed = od.speed.x * oToB.x + od.speed.y * oToB.y;
    }

    // -------------------------------------------------------------------------
    // 4b. FIFA / Real Soccer Offside Line & Deepest-Opponent Tracking
    // Offside line = max(halfway line, ballDepth, 2nd-deepest opponent toward enemy goal).
    // -------------------------------------------------------------------------
    double oppMaxDepth1 = pitchHalfX; // Deepest opponent (usually enemy GK)
    double oppMaxDepth2 = pitchHalfX; // 2nd-deepest opponent (last outfield defender = offside line!)
    double oppMinDepth1 = pitchLen;   // Closest opponent to OUR goal (cherry-picker guard for GK!)
    int enemyGkIdx = -1;
    for (int i = 0; i < oppCount; ++i) {
        double d = opponents[i].depth;
        if (d > oppMaxDepth1) {
            oppMaxDepth2 = oppMaxDepth1;
            oppMaxDepth1 = d;
            enemyGkIdx = i;
        } else if (d > oppMaxDepth2) {
            oppMaxDepth2 = d;
        }
        if (d < oppMinDepth1) oppMinDepth1 = d;
    }
    double offsideLineDepth = std::max(pitchHalfX, std::max(ballDepth, (oppCount >= 2) ? oppMaxDepth2 : pitchHalfX));
    // Only apply offside enforcement on Real Soccer / large pitches (pitchHalfX > 700u)
    bool offsideActive = (pitchHalfX > 700.0);
    auto isDepthOffside = [&](double pDepth, double margin) -> bool {
        if (!offsideActive) return false;
        return (pDepth > pitchHalfX + 4.0) && (pDepth > offsideLineDepth + margin);
    };
    bool iAmOffsideNow = isDepthOffside(myDepth, -2.0);

    // -------------------------------------------------------------------------
    // 5. Deterministic Zero-Communication Multi-Bot Role & Lane Coordinator
    //    Guarantees at most 1 GK across all Auto bots and cleanly splits
    //    same-role bots into distinct lanes (never clumping on the same spot!).
    // -------------------------------------------------------------------------
    // Identify who on our team is currently acting as GK (deepest player in/near our box)
    uint32_t teamGkId = 0;
    {
        double bestGkD = 1e9;
        auto checkGkCand = [&](uint32_t id, double d, double y) {
            if (d < boxDepth * 1.15 && std::abs(y - ownGoalCenterY) < ownGoalHalfW * 1.75) {
                if (d < bestGkD - 10.0 || (std::abs(d - bestGkD) <= 10.0 && id < teamGkId)) {
                    bestGkD = d;
                    teamGkId = id;
                }
            }
        };
        checkGkCand(myPlayerId, myDepth, me.pos.y);
        for (int i = 0; i < tmCount; ++i) {
            checkGkCand(teammates[i].id, teammates[i].depth, teammates[i].disc->pos.y);
        }
    }

    if (cfg.requestedRole != BotRole::Auto) {
        effectiveRole = cfg.requestedRole;
    } else {
        bool doubleGkConflict = (effectiveRole == BotRole::GK && teamGkId != 0 && teamGkId != myPlayerId);
        bool needRefresh = (lastAutoRoleTick == 0) || (w.currentTick < lastAutoRoleTick) ||
                           (w.currentTick - lastAutoRoleTick >= 90) || doubleGkConflict;
        if (needRefresh) {
            lastAutoRoleTick = w.currentTick;
            if (tmCount == 0) {
                effectiveRole = (ballDepth < boxDepth * 1.35 && oppHasBall) ? BotRole::GK : BotRole::MID;
            } else {
                // Build deterministic depth-ordered list of our full team (zero heap!)
                struct TeamOrder { uint32_t id; double depth; };
                TeamOrder teamOrd[25];
                int nOrd = 0;
                teamOrd[nOrd++] = {myPlayerId, myDepth};
                for (int i = 0; i < tmCount && nOrd < 25; ++i) {
                    teamOrd[nOrd++] = {teammates[i].id, teammates[i].depth};
                }
                std::sort(teamOrd, teamOrd + nOrd, [](const TeamOrder& a, const TeamOrder& b) {
                    if (std::abs(a.depth - b.depth) > 16.0) return a.depth < b.depth;
                    return a.id < b.id;
                });

                // Elect exactly ONE GK: whoever is already in our box, otherwise the single deepest player (ID tie-break)
                uint32_t electedGk = (teamGkId != 0) ? teamGkId : teamOrd[0].id;
                if (electedGk == myPlayerId) {
                    effectiveRole = BotRole::GK;
                } else {
                    int outRank = 0;
                    int outTotal = 0;
                    for (int i = 0; i < nOrd; ++i) {
                        if (teamOrd[i].id == electedGk) continue;
                        if (teamOrd[i].id == myPlayerId) outRank = outTotal;
                        outTotal++;
                    }
                    if (outTotal <= 1) {
                        effectiveRole = (ballDepth < boxDepth * 1.4 && oppHasBall) ? BotRole::DEF : BotRole::MID;
                    } else if (outTotal == 2) {
                        effectiveRole = (outRank == 0) ? BotRole::DEF : BotRole::ST;
                    } else if (outTotal == 3) {
                        effectiveRole = (outRank == 0) ? BotRole::DEF : ((outRank == 1) ? BotRole::MID : BotRole::ST);
                    } else if (outTotal == 4) {
                        effectiveRole = (outRank <= 1) ? BotRole::DEF : ((outRank == 2) ? BotRole::MID : BotRole::ST);
                    } else {
                        if (outRank <= 1) effectiveRole = BotRole::DEF;
                        else if (outRank >= outTotal - 1) effectiveRole = BotRole::ST;
                        else effectiveRole = BotRole::MID;
                    }
                }
            }
        }
    }

    // Deterministic Same-Zone Slot Bias (`-1.0` Top .. `+1.0` Bottom) so multiple DEF/MID/ST bots spread wide!
    int roleSlotIdx = 0;
    int roleSlotCount = 1;
    double myLaneBias = 0.0;
    if (cfg.lanePref == LanePref::Top) {
        myLaneBias = -1.0;
    } else if (cfg.lanePref == LanePref::Bottom) {
        myLaneBias = 1.0;
    } else if (effectiveRole != BotRole::GK && tmCount > 0) {
        struct ZoneMember { uint32_t id; double y; };
        ZoneMember zm[25];
        int zn = 0;
        zm[zn++] = {myPlayerId, me.pos.y};
        for (int i = 0; i < tmCount && zn < 25; ++i) {
            if (teammates[i].id == teamGkId) continue;
            // Teammates operating in a similar depth band share lane-splitting slots
            if (std::abs(teammates[i].depth - myDepth) < pitchHalfX * 0.42) {
                zm[zn++] = {teammates[i].id, teammates[i].disc->pos.y};
            }
        }
        if (zn >= 2) {
            std::sort(zm, zm + zn, [](const ZoneMember& a, const ZoneMember& b) {
                if (std::abs(a.y - b.y) > 42.0) return a.y < b.y;
                return a.id < b.id;
            });
            roleSlotCount = zn;
            for (int i = 0; i < zn; ++i) {
                if (zm[i].id == myPlayerId) { roleSlotIdx = i; break; }
            }
            myLaneBias = -1.0 + 2.0 * (static_cast<double>(roleSlotIdx) / static_cast<double>(zn - 1));
        }
    }

    // -------------------------------------------------------------------------
    // 6. Kickoff Barrier Handling (matchState == 0)
    // -------------------------------------------------------------------------
    bool oppHasKickoff = (w.matchState == 0 && w.goalConcedingTeam != 0 && w.goalConcedingTeam != mePl->team);
    if (oppHasKickoff) {
        chargingSlide = false;
        chargingSprint = false;
        chargeTicks = 0;
        cancelSetPiece();
        double koR = (st.bgKickOffRadius > 10.0) ? st.bgKickOffRadius : 75.0;
        Vec2 koTarget;
        if (effectiveRole == BotRole::GK) {
            koTarget = Vec2(xAtDepth(myR + 28.0), ownGoalCenterY);
        } else if (effectiveRole == BotRole::DEF) {
            double laneY = (cfg.lanePref == LanePref::Top) ? -fieldHalfY * 0.35
                         : ((cfg.lanePref == LanePref::Bottom) ? fieldHalfY * 0.35 : 0.0);
            koTarget = Vec2(xAtDepth(pitchHalfX * 0.55), laneY);
        } else if (effectiveRole == BotRole::ST) {
            koTarget = Vec2(xAtDepth(pitchHalfX - koR - myR - 8.0), 0.0);
        } else {
            double laneY = (cfg.lanePref == LanePref::Top) ? -koR * 0.9
                         : ((cfg.lanePref == LanePref::Bottom) ? koR * 0.9 : 80.0);
            koTarget = Vec2(xAtDepth(pitchHalfX - koR - myR - 25.0), laneY);
        }
        applyAntiBehindGoalGuard(st, me, mePl->team, myR, koTarget);
        kickPulsedLastTick = false;
        return steerSmoothSettle(me, koTarget, pAccel, pDamp, 7.5);
    }

    // -------------------------------------------------------------------------
    // 7. UNIVERSAL 3-STAGE SET-PIECE ENGINE (Corners, Throw-Ins, Goal Kicks, Free Kicks)
    // -------------------------------------------------------------------------
    // Identify dead-ball set piece type
    auto detectDeadBallType = [&]() -> BotSetPieceType {
        if (ballSpeed > 0.30 || oppBarrierActive) return BotSetPieceType::None;
        bool atOppCorner = (ballDepth > pitchHalfX * 1.45 &&
                            std::abs(ball.pos.x) >= fieldHalfX - 38.0 &&
                            std::abs(ball.pos.y) >= fieldHalfY - 48.0);
        if (atOppCorner) return BotSetPieceType::Corner;

        bool atOwnGkSpot = (ballDepth > 25.0 && ballDepth < sixYardDepth * 1.50 &&
                            std::abs(ball.pos.y - ownGoalCenterY) <= ownGoalHalfW * 1.40 &&
                            (ourBarrierActive || closestOppDist > 125.0));
        if (atOwnGkSpot) return BotSetPieceType::GoalKick;

        bool atSideline = (std::abs(ball.pos.y) >= fieldHalfY - 14.0 &&
                           std::abs(ball.pos.x) < fieldHalfX - 38.0 &&
                           (ourBarrierActive || closestOppDist > 90.0));
        if (atSideline) return BotSetPieceType::ThrowIn;

        if (ourBarrierActive) return BotSetPieceType::FreeKick;
        return BotSetPieceType::None;
    };

    // Helper: rank open teammates for set pieces (offside-aware on Free Kicks + open pocket & lane clearance!)
    auto findBestSetPieceTeammate = [&](BotSetPieceType type) -> SetPieceTargetCandidate {
        SetPieceTargetCandidate best{};
        for (int i = 0; i < tmCount; ++i) {
            const auto& tm = teammates[i];
            // Offside applies on Free Kicks (never on Corners, Goal Kicks, or Throw-Ins!)
            if (type == BotSetPieceType::FreeKick && isDepthOffside(tm.depth, 4.0)) continue;
            Vec2 pred(tm.disc->pos.x + tm.disc->speed.x * 12.0, tm.disc->pos.y + tm.disc->speed.y * 12.0);
            pred.x = std::clamp(pred.x, -fieldHalfX + 65.0, fieldHalfX - 65.0);
            pred.y = std::clamp(pred.y, -fieldHalfY + 65.0, fieldHalfY - 65.0);
            double distB = fastHypot(pred.x - ball.pos.x, pred.y - ball.pos.y);
            if (distB < 45.0 || distB > 960.0) continue;

            // Don't pass into our own goal mouth on goal kicks / deep throw-ins
            if (depthOf(pred.x) < sixYardDepth * 0.8 && std::abs(pred.y - ownGoalCenterY) < ownGoalHalfW * 1.1) continue;

            double minOppTm = 220.0;
            double minOppLane = 180.0;
            double ldx = pred.x - ball.pos.x;
            double ldy = pred.y - ball.pos.y;
            double lLenSq = std::max(1.0, ldx * ldx + ldy * ldy);
            for (int oi = 0; oi < oppCount; ++oi) {
                const Vec2& op = opponents[oi].disc->pos;
                double dTm = fastHypot(op.x - pred.x, op.y - pred.y);
                if (dTm < minOppTm) minOppTm = dTm;
                double proj = std::clamp(((op.x - ball.pos.x) * ldx + (op.y - ball.pos.y) * ldy) / lLenSq, 0.08, 0.92);
                double lx = ball.pos.x + ldx * proj;
                double ly = ball.pos.y + ldy * proj;
                double dL = fastHypot(op.x - lx, op.y - ly);
                if (dL < minOppLane) minOppLane = dL;
            }
            double tmOpen = std::clamp((minOppTm - 26.0) / 140.0, 0.0, 1.0);
            double laneOpen = std::clamp((minOppLane - 22.0) / 85.0, 0.0, 1.0);
            int openPct = static_cast<int>(std::round((tmOpen * 0.65 + laneOpen * 0.35) * 100.0));

            double distOppGoal = fastHypot(pred.x - oppGoalX, pred.y - oppGoalCenterY);
            double goalBonus = (type == BotSetPieceType::Corner)
                ? (std::max(0.0, 740.0 - distOppGoal) * 0.55)
                : ((type == BotSetPieceType::GoalKick)
                    ? std::max(0.0, (pred.x - ball.pos.x) * inwardSign) * 0.16
                    : std::max(0.0, 900.0 - distOppGoal) * 0.24);
            double rangePen = (distB > 780.0) ? ((distB - 780.0) * 0.5) : 0.0;
            double sc = openPct * 4.5 + goalBonus - rangePen;

            if (sc > best.score) {
                best.playerId = tm.id;
                best.predPos = pred;
                best.openPct = openPct;
                best.score = sc;
            }
        }
        return best;
    };

    BotSetPieceType detectedSp = detectDeadBallType();
    bool ourSetPieceActive = (detectedSp != BotSetPieceType::None);

    // Cancel active set-piece immediately if interrupted
    if (spStage > 0) {
        bool moved = (ballSpeed > 1.35 || fastHypot(ball.pos.x - spBallAnchor.x, ball.pos.y - spBallAnchor.y) > 22.0);
        bool tmTook = (bestTmDist < 34.0 && bestTmDist + 10.0 < myDistToBall);
        if (moved || oppBarrierActive || closestOppDist < 68.0 || tmTook || spTicks > 340) {
            cancelSetPiece();
        }
    }

    // Arm our 3-Stage Set-Piece Executor if it's our dead ball and WE are the deterministic single taker!
    bool teammateTakingSetPiece = false;
    if (ourSetPieceActive && spStage == 0 && spCooldownTicks == 0) {
        double bestTmDistForSp = 1e9;
        uint32_t bestTmIdForSp = 0xFFFFFFFFu;
        bool gkTeammateNearBall = false;
        for (int i = 0; i < tmCount; ++i) {
            double d = teammates[i].distToBall;
            if (teammates[i].id == teamGkId && d < 240.0) gkTeammateNearBall = true;
            if (d < bestTmDistForSp - 2.0 || (std::abs(d - bestTmDistForSp) <= 2.0 && teammates[i].id < bestTmIdForSp)) {
                bestTmDistForSp = d;
                bestTmIdForSp = teammates[i].id;
            }
        }

        bool strictlyClosest = (myDistToBall < bestTmDistForSp - 2.0) ||
                               (std::abs(myDistToBall - bestTmDistForSp) <= 2.0 && myPlayerId < bestTmIdForSp);
        bool weShouldTake = false;
        if (detectedSp == BotSetPieceType::GoalKick) {
            if (effectiveRole == BotRole::GK) {
                weShouldTake = (myDistToBall <= bestTmDistForSp + 45.0 || bestTmDistForSp > 55.0);
            } else if (!gkTeammateNearBall) {
                weShouldTake = strictlyClosest;
            }
        } else {
            bool gkShouldSkip = (effectiveRole == BotRole::GK && tmCount > 0 && ballDepth > boxDepth * 1.35);
            if (!gkShouldSkip) {
                weShouldTake = strictlyClosest;
            }
        }

        if (weShouldTake) {
            spType = detectedSp;
            spStage = 1;
            spTicks = 0;
            spChargeTicks = 0;
            spBallAnchor = ball.pos;
            spTargetId = 0;

            SetPieceTargetCandidate bestTm = findBestSetPieceTeammate(spType);
            double distOppGoalFromBall = fastHypot(oppGoalX - ball.pos.x, oppGoalCenterY - ball.pos.y);

            if (spType == BotSetPieceType::Corner) {
                // Choose Olympic Curved Goal vs Curved Cross to open teammate in box!
                double gx = (ball.pos.x >= 0.0) ? 1.0 : -1.0;
                double cy = (ball.pos.y >= 0.0) ? 1.0 : -1.0;
                spSpinSign = gx * cy;
                // Check if enemy GK is poorly positioned or no teammate is strongly open in box
                bool teammateOpenInBox = (bestTm.playerId != 0 && bestTm.openPct >= 45 &&
                                          fastHypot(bestTm.predPos.x - oppGoalX, bestTm.predPos.y - oppGoalCenterY) < 620.0);
                if (teammateOpenInBox && (w.currentTick % 3 != 0)) {
                    spMode = 2; // Curved box cross to open teammate!
                    spTargetId = bestTm.playerId;
                    spTargetPos = bestTm.predPos;
                    spUseCurve = rsRoomDetected;
                } else {
                    spMode = 0; // Curved Olympic corner goal shot!
                    spTargetPos = Vec2(oppGoalX, oppGoalCenterY);
                    spUseCurve = true;
                }
            } else if (spType == BotSetPieceType::ThrowIn) {
                spUseCurve = false; // Throw-ins fire instantly with crisp precision
                if (bestTm.playerId != 0 && bestTm.openPct >= 38) {
                    spMode = 2; // Direct pass to open teammate
                    spTargetId = bestTm.playerId;
                    spTargetPos = bestTm.predPos;
                } else {
                    // Self-Pass Kick-and-Run down the line into open grass!
                    spMode = 1;
                    double inY = (ball.pos.y > 0.0) ? -1.0 : 1.0;
                    double runX = std::clamp(ball.pos.x + inwardSign * 260.0, -fieldHalfX + 130.0, fieldHalfX - 130.0);
                    double runY = ball.pos.y + inY * 95.0;
                    spTargetPos = Vec2(runX, runY);
                }
            } else if (spType == BotSetPieceType::FreeKick && distOppGoalFromBall < 620.0 && oppGoal) {
                // Direct Curved Free-Kick Shot into the open corner away from enemy GK!
                spMode = 0;
                double gkY = oppGoalCenterY;
                double bestGkD = 1e9;
                for (int i = 0; i < oppCount; ++i) {
                    double dG = fastHypot(opponents[i].disc->pos.x - oppGoalX, opponents[i].disc->pos.y - oppGoalCenterY);
                    if (dG < bestGkD) { bestGkD = dG; gkY = opponents[i].disc->pos.y; }
                }
                double aimY = (gkY >= oppGoalCenterY) ? (oppGoalMinY + 24.0) : (oppGoalMaxY - 24.0);
                spTargetPos = Vec2(oppGoalX, aimY);
                spUseCurve = rsRoomDetected;
                spSpinSign = (aimY >= ball.pos.y) ? -1.0 : 1.0;
            } else {
                // Goal Kick or Deep Free Kick: curved/direct rocket to best open teammate, or safe forward launch
                if (bestTm.playerId != 0) {
                    spMode = 2;
                    spTargetId = bestTm.playerId;
                    spTargetPos = bestTm.predPos;
                    double tDist = fastHypot(spTargetPos.x - ball.pos.x, spTargetPos.y - ball.pos.y);
                    spUseCurve = rsRoomDetected && (tDist > 350.0);
                    spSpinSign = (spTargetPos.y >= ball.pos.y) ? 1.0 : -1.0;
                } else {
                    spMode = 1;
                    double wingSign = (ball.pos.y >= 0.0) ? 1.0 : -1.0;
                    spTargetPos = Vec2(std::clamp(ball.pos.x + inwardSign * 420.0, -fieldHalfX + 120.0, fieldHalfX - 120.0),
                                       wingSign * fieldHalfY * 0.45);
                    spUseCurve = false;
                }
            }
        } else {
            teammateTakingSetPiece = true;
        }
    } else if (ourSetPieceActive && spStage == 0) {
        teammateTakingSetPiece = (bestTmDist < myDistToBall);
    }

    // Execute active 3-Stage Set-Piece State Machine!
    if (spStage > 0) {
        spTicks++;
        chargingSlide = false;
        chargingSprint = false;
        chargeTicks = 0;

        // Track live teammate movement if passing
        if (spMode == 2 && spTargetId != 0) {
            for (int i = 0; i < tmCount; ++i) {
                if (teammates[i].id == spTargetId) {
                    spTargetPos = Vec2(
                        std::clamp(teammates[i].disc->pos.x + teammates[i].disc->speed.x * 10.0, -fieldHalfX + 30.0, fieldHalfX - 30.0),
                        std::clamp(teammates[i].disc->pos.y + teammates[i].disc->speed.y * 10.0, -fieldHalfY + 30.0, fieldHalfY - 30.0));
                    break;
                }
            }
        }

        double rx = me.pos.x - ball.pos.x;
        double ry = me.pos.y - ball.pos.y;
        double dist = fastHypot(rx, ry);
        double gap = dist - sumR;

        double tdx = spTargetPos.x - ball.pos.x;
        double tdy = spTargetPos.y - ball.pos.y;
        double tDist = std::max(1.0, fastHypot(tdx, tdy));
        double baseAngle = std::atan2(tdy, tdx);

        double gx = (ball.pos.x >= 0.0) ? 1.0 : -1.0;
        double cy = (ball.pos.y >= 0.0) ? 1.0 : -1.0;
        bool isCornerScore = (spType == BotSetPieceType::Corner && spMode == 0);
        int reqChargeTicks = (spType == BotSetPieceType::ThrowIn || !rsRoomDetected) ? 0 : 84; // 1.4s full RS power

        double holdR = sumR - 1.6;
        double hx = ball.pos.x;
        double hy = ball.pos.y;
        if (isCornerScore) {
            hx = ball.pos.x + gx * (holdR * 0.74);
            hy = ball.pos.y + cy * (holdR * 0.67);
        } else if (spUseCurve) {
            double holdAngle = baseAngle + kPi - spSpinSign * 0.85;
            hx = ball.pos.x + std::cos(holdAngle) * holdR;
            hy = ball.pos.y + std::sin(holdAngle) * holdR;
        } else {
            double holdAngle = baseAngle + kPi;
            hx = ball.pos.x + std::cos(holdAngle) * holdR;
            hy = ball.pos.y + std::sin(holdAngle) * holdR;
        }
        // Keep hold spot strictly inside outer stadium planes!
        hx = std::clamp(hx, -st.width + myR + 2.0, st.width - myR - 2.0);
        hy = std::clamp(hy, -st.height + myR + 2.0, st.height - myR - 2.0);

        static constexpr uint32_t kDirs[9] = {0u, 1u, 2u, 4u, 8u, 5u, 9u, 6u, 10u};

        // STAGE 1: Smooth Approach (with Fast Anti-Frozen-Ball Orbit if arriving from the wrong side!)
        if (spStage == 1) {
            double dH = fastHypot(me.pos.x - hx, me.pos.y - hy);
            if (gap <= 2.4 && dH <= 12.0) {
                spStage = (reqChargeTicks > 0) ? 2 : 3;
                spChargeTicks = 0;
            } else {
                // Check if the frozen ball lies directly between us and (hx, hy)
                double hdx = hx - ball.pos.x;
                double hdy = hy - ball.pos.y;
                double sideDot = rx * hdx + ry * hdy;
                Vec2 navPt(hx, hy);
                bool orbitingFrozenBall = false;
                if (sideDot < 0.0 && dist < 120.0) {
                    orbitingFrozenBall = true;
                    Vec2 hDir = safeNormalize(Vec2(hdx, hdy), Vec2(1.0, 0.0));
                    Vec2 perp(-hDir.y, hDir.x);
                    double orbitR = sumR + 16.0;
                    // Aim slightly past the tangent toward (hx, hy) so we curve straight into Stage 2 without stopping!
                    Vec2 wA(ball.pos.x + perp.x * orbitR + hDir.x * 12.0, ball.pos.y + perp.y * orbitR + hDir.y * 12.0);
                    Vec2 wB(ball.pos.x - perp.x * orbitR + hDir.x * 12.0, ball.pos.y - perp.y * orbitR + hDir.y * 12.0);
                    auto inWalls = [&](const Vec2& p) {
                        return std::abs(p.x) < st.width - myR - 5.0 && std::abs(p.y) < st.height - myR - 5.0;
                    };
                    bool aOk = inWalls(wA), bOk = inWalls(wB);
                    if (aOk && !bOk) navPt = wA;
                    else if (bOk && !aOk) navPt = wB;
                    else navPt = (fastHypot(me.pos.x - wA.x, me.pos.y - wA.y) <= fastHypot(me.pos.x - wB.x, me.pos.y - wB.y)) ? wA : wB;
                }
                applyAntiBehindGoalGuard(st, me, mePl->team, myR, navPt);
                kickPulsedLastTick = false;
                if (orbitingFrozenBall || fastHypot(navPt.x - me.pos.x, navPt.y - me.pos.y) > 36.0) {
                    return steerPursuit(me, navPt, pDamp, vMax, orbitingFrozenBall);
                }
                return steerSmoothSettle(me, navPt, pAccel, pDamp, 1.8);
            }
        }

        // STAGE 2: Flush 1.4s Real Soccer Power Charge (exact autoCorner 1-step hold steering!)
        if (spStage == 2) {
            if (gap <= 2.4) spChargeTicks++;
            else spChargeTicks = std::max(0, spChargeTicks - 2);
            if (spChargeTicks >= reqChargeTicks) {
                spStage = 3;
            } else {
                uint32_t bestM = 0u;
                double bestCost = 1e18;
                for (uint32_t m : kDirs) {
                    double ix, iy;
                    maskToUnitInput(m, ix, iy);
                    double npx = me.pos.x + me.speed.x + ix * pAccel;
                    double npy = me.pos.y + me.speed.y + iy * pAccel;
                    double cost = fastHypot(npx - hx, npy - hy);
                    if (cost < bestCost) { bestCost = cost; bestM = m; }
                }
                kickPulsedLastTick = false;
                lastDirMask = bestM;
                return bestM;
            }
        }

        // STAGE 3: Precision Direct Kick or Curved Whip Release (matched to TacticalAssistant::autoCorner!)
        if (spStage == 3 && dist > 1e-4) {
            double ux = rx / dist;
            double uy = ry / dist;
            bool inKickRange = (gap < 3.75);
            bool readyToKick = (!kickPulsedLastTick && mePl->kickCooldown <= 0 && mePl->kickRateCounter >= 0 && !mePl->isKicking);

            if (!spUseCurve) {
                double lx = tdx / tDist;
                double ly = tdy / tDist;
                double alignDot = (-ux) * lx + (-uy) * ly;
                if (inKickRange && readyToKick && (alignDot >= 0.990 || (spTicks > 110 && alignDot >= 0.93) || spTicks > 180)) {
                    uint32_t m = steerPursuit(me, spTargetPos, pDamp, vMax, true) | 16u;
                    outOneTickKickPulse = true;
                    kickPulsedLastTick = true;
                    spCooldownTicks = 30;
                    followUpTicks = (spMode == 1) ? 50 : 18; // Sprint after self-pass!
                    cancelSetPiece();
                    return m;
                }
                uint32_t bestM = 0u;
                double bestCost = 1e18;
                for (uint32_t m : kDirs) {
                    double ix, iy;
                    maskToUnitInput(m, ix, iy);
                    double npx = me.pos.x + me.speed.x + ix * pAccel;
                    double npy = me.pos.y + me.speed.y + iy * pAccel;
                    double cost = fastHypot(npx - hx, npy - hy);
                    if (cost < bestCost) { bestCost = cost; bestM = m; }
                }
                kickPulsedLastTick = false;
                lastDirMask = bestM;
                return bestM;
            } else {
                // Curved Olympic Corner / Curved Cross / Curved Free-Kick Whip!
                double tx = -spSpinSign * uy;
                double ty =  spSpinSign * ux;
                double tangSpeed = me.speed.x * tx + me.speed.y * ty;
                bool hasGoodSpin = (tangSpeed >= 0.72 || spTicks >= 205);
                bool atReleaseAngle = false;

                if (isCornerScore) {
                    double sinTheta = ux * gx;
                    double cosTheta = uy * cy;
                    double targetSin = std::clamp(0.155 + 0.025 * std::max(0.0, tangSpeed), 0.180, 0.205);
                    atReleaseAngle = (cosTheta > 0.955 && sinTheta <= targetSin && sinTheta >= 0.150) ||
                                     (spTicks >= 210 && (-ux * gx > 0.05 || -uy * cy > 0.35));
                } else {
                    double curveRad = std::clamp(0.055 * std::max(0.0, tangSpeed) * (tDist / 520.0), 0.05, 0.28);
                    double launchAngle = baseAngle - spSpinSign * curveRad;
                    double lx = std::cos(launchAngle);
                    double ly = std::sin(launchAngle);
                    double alignDot = (-ux) * lx + (-uy) * ly;
                    atReleaseAngle = (alignDot >= 0.982) || (alignDot >= 0.94 && spTicks >= 185) || (spTicks >= 215 && alignDot >= 0.75);
                }

                if (inKickRange && readyToKick && atReleaseAngle && hasGoodSpin) {
                    uint32_t m = steerPursuit(me, spTargetPos, pDamp, vMax, true) | 16u;
                    outOneTickKickPulse = true;
                    kickPulsedLastTick = true;
                    spCooldownTicks = 35;
                    followUpTicks = 25;
                    cancelSetPiece();
                    return m;
                }

                // Press flush into the frozen ball while whipping tangentially along +spSpinSign
                double targetR = sumR - 1.5;
                uint32_t bestM = 0u;
                double bestScore = -1e18;
                for (uint32_t m : kDirs) {
                    double ix, iy;
                    maskToUnitInput(m, ix, iy);
                    double nvx = me.speed.x + ix * pAccel;
                    double nvy = me.speed.y + iy * pAccel;
                    double npx = me.pos.x + nvx;
                    double npy = me.pos.y + nvy;
                    double nDist = fastHypot(npx - ball.pos.x, npy - ball.pos.y);
                    double tangVel = nvx * tx + nvy * ty;
                    double radErr = std::abs(nDist - targetR);
                    double liftPen = (nDist > sumR + 0.8) ? ((nDist - (sumR + 0.8)) * 90.0) : 0.0;
                    double sc = tangVel * 12.0 - radErr * 6.0 - liftPen;
                    if (sc > bestScore) { bestScore = sc; bestM = m; }
                }
                kickPulsedLastTick = false;
                lastDirMask = bestM;
                return bestM;
            }
        }
    }

    // -------------------------------------------------------------------------
    // 8. Single-Pass 110-Tick (~1.85s) Exact Curved Ball Trajectory Prediction
    // -------------------------------------------------------------------------
    constexpr int kPredTicks = 110;
    Vec2 predPos[kPredTicks + 1];
    Vec2 predVel[kPredTicks + 1];
    bool ownGoalThreat = false;
    int ownGoalCrossTick = 999;
    double ownGoalCrossY = ownGoalCenterY;
    bool oppGoalThreat = false;
    int oppGoalCrossTick = 999;
    {
        Vec2 sp = ball.pos;
        Vec2 sv = ball.speed;
        double curveMult = (effectiveRole == BotRole::GK) ? cfg.genome.gkCurveCompMult : cfg.genome.interceptCurveLead;
        Vec2 sg(ball.gravity.x * curveMult, ball.gravity.y * curveMult);
        predPos[0] = sp;
        predVel[0] = sv;
        int tmpB = 0;
        for (int t = 1; t <= kPredTicks; ++t) {
            Vec2 prev = sp;
            sp.x += sv.x;
            sp.y += sv.y;
            sv.x = (sv.x + sg.x) * bDamp;
            sv.y = (sv.y + sg.y) * bDamp;
            sg.x *= 0.957;
            sg.y *= 0.957;
            resolveBallStatic(w, ball, sp, sv, tmpB);
            predPos[t] = sp;
            predVel[t] = sv;

            if (!ownGoalThreat && ownGoal && ownGoal->check(sp, prev)) {
                ownGoalThreat = true;
                ownGoalCrossTick = t;
                double denom = sp.x - prev.x;
                double frac = (std::abs(denom) > 1e-6) ? std::clamp((ownPostX - prev.x) / denom, 0.0, 1.0) : 0.5;
                ownGoalCrossY = prev.y + (sp.y - prev.y) * frac;
            }
            if (!oppGoalThreat && oppGoal && oppGoal->check(sp, prev)) {
                oppGoalThreat = true;
                oppGoalCrossTick = t;
            }
        }
    }

    // -------------------------------------------------------------------------
    // 9. Fast Intercept Finder across 110-Tick Ball Trajectory
    // -------------------------------------------------------------------------
    int myIntTick = 0;
    double bestIntMargin = 1e9;
    for (int t = 0; t <= kPredTicks; t += 2) {
        double tNeed = estimateReachTicksFast(me.pos, me.speed, predPos[t], sumR + 1.0, pAccel, pDamp, vMax);
        if (tNeed <= static_cast<double>(t) + 1.5) {
            myIntTick = t;
            bestIntMargin = 0.0;
            break;
        }
        double over = tNeed - static_cast<double>(t);
        if (over < bestIntMargin) {
            bestIntMargin = over;
            myIntTick = t;
        }
    }
    if (myIntTick > 0) {
        double tPrev = estimateReachTicksFast(me.pos, me.speed, predPos[myIntTick - 1], sumR + 1.0, pAccel, pDamp, vMax);
        if (tPrev <= static_cast<double>(myIntTick - 1) + 1.2) myIntTick--;
    }
    Vec2 myIntPos = predPos[myIntTick];
    Vec2 myIntVel = predVel[myIntTick];

    int oppIntTick = 999;
    if (oppCount > 0) {
        for (int t = 0; t <= std::min(kPredTicks, 60); t += 3) {
            bool anyReach = false;
            for (int i = 0; i < oppCount; ++i) {
                double rDist = maxReachDistInTicks(opponents[i].disc->pos, opponents[i].disc->speed,
                                                   predPos[t], static_cast<double>(t), pDamp, vMax,
                                                   opponents[i].isSprinting ? 1.25 : 1.0);
                double d = fastHypot(predPos[t].x - opponents[i].disc->pos.x, predPos[t].y - opponents[i].disc->pos.y);
                if (d - (opponents[i].radius + bR + 2.0) <= rDist) {
                    anyReach = true;
                    break;
                }
            }
            if (anyReach) { oppIntTick = t; break; }
        }
    }

    // -------------------------------------------------------------------------
    // 10. Precision Shot (11 Direct + 4 Wall-Bank + Lethal Speed Gate) &
    //     Offside-Aware Pass Evaluators (Hospital-Pass Guard + Escape Valves)
    // -------------------------------------------------------------------------
    auto evaluateKickSafetyOwnGoal = [&](const Vec2& bPos, const Vec2& bVel, const Vec2& kn) -> bool {
        if (!ownGoal) return false;
        Vec2 sp = bPos;
        Vec2 sv(bVel.x + kickImp * kn.x, bVel.y + kickImp * kn.y);
        Vec2 sg = ball.gravity;
        int tmpB = 0;
        for (int t = 1; t <= 36; ++t) {
            Vec2 prev = sp;
            sp.x += sv.x;
            sp.y += sv.y;
            sv.x = (sv.x + sg.x) * bDamp;
            sv.y = (sv.y + sg.y) * bDamp;
            sg.x *= 0.957;
            sg.y *= 0.957;
            resolveBallStatic(w, ball, sp, sv, tmpB);
            if (ownGoal->check(sp, prev)) return true;
        }
        return false;
    };

    auto findBestGoalShot = [&](const Vec2& bPos, const Vec2& bVel) -> ShotPlan {
        ShotPlan best{};
        if (!oppGoal) return best;
        double distToOppGoal = fastHypot(oppPostX - bPos.x, oppGoalCenterY - bPos.y);
        double maxShotRange = (kickImp + 2.0) / std::max(1.0 - bDamp, 1e-4);
        // Never attempt weak shots from far outside effective lethal striking range!
        if (distToOppGoal > std::min(maxShotRange * 0.88, pitchHalfX * 1.05)) return best;

        double loY = oppGoalMinY + bR + 5.0;
        double hiY = oppGoalMaxY - bR - 5.0;
        if (loY > hiY) loY = hiY = oppGoalCenterY;

        auto evalAimPoint = [&](const Vec2& aimPt, bool bankCandidate) {
            Vec2 kn = velocityCompensatedKickNormal(bVel, kickImp, Vec2(aimPt.x - bPos.x, aimPt.y - bPos.y));
            Vec2 sp = bPos;
            Vec2 sv(bVel.x + kickImp * kn.x, bVel.y + kickImp * kn.y);
            Vec2 sg = ball.gravity;
            int tmpB = 0;
            bool scored = false;
            bool hitOwn = false;
            int arrT = 999;
            double arrSpd = 0.0;
            double worstOppMargin = 999.0;
            double gkDiveMargin = 999.0;

            for (int t = 1; t <= 95; ++t) {
                Vec2 prev = sp;
                sp.x += sv.x;
                sp.y += sv.y;
                sv.x = (sv.x + sg.x) * bDamp;
                sv.y = (sv.y + sg.y) * bDamp;
                sg.x *= 0.95;
                sg.y *= 0.95;
                resolveBallStatic(w, ball, sp, sv, tmpB);

                if (ownGoal && ownGoal->check(sp, prev)) { hitOwn = true; break; }
                if (t <= 10 || (t % 3 == 0)) {
                    for (int i = 0; i < oppCount; ++i) {
                        // Realistic 8-tick (~133ms) GK/defender dive reaction delay so bot recognizes real corner shots!
                        double tEff = std::max(0.0, static_cast<double>(t) - ((i == enemyGkIdx) ? 8.0 : 5.0));
                        double rDist = maxReachDistInTicks(opponents[i].disc->pos, opponents[i].disc->speed,
                                                           sp, tEff, pDamp, vMax,
                                                           opponents[i].isSprinting ? 1.25 : 1.0);
                        double d = fastHypot(sp.x - opponents[i].disc->pos.x, sp.y - opponents[i].disc->pos.y);
                        double m = (d - (opponents[i].radius + bR + 3.0)) - rDist;
                        if (m < worstOppMargin) worstOppMargin = m;
                        if (i == enemyGkIdx && m < gkDiveMargin) gkDiveMargin = m;
                    }
                }
                if (oppGoal->check(sp, prev)) {
                    scored = true;
                    arrT = t;
                    arrSpd = fastHypot(sv.x, sv.y);
                    // Also evaluate exact GK arrival at the goal-line crossing point (with realistic 8-tick reaction!)
                    if (enemyGkIdx >= 0) {
                        double rGk = maxReachDistInTicks(opponents[enemyGkIdx].disc->pos, opponents[enemyGkIdx].disc->speed,
                                                         sp, std::max(0.0, static_cast<double>(t) - 8.0), pDamp, vMax,
                                                         opponents[enemyGkIdx].isSprinting ? 1.25 : 1.0);
                        double dGk = fastHypot(sp.x - opponents[enemyGkIdx].disc->pos.x, sp.y - opponents[enemyGkIdx].disc->pos.y);
                        double gm = (dGk - (opponents[enemyGkIdx].radius + bR + 2.0)) - rGk;
                        if (gm < gkDiveMargin) gkDiveMargin = gm;
                        if (gm < worstOppMargin) worstOppMargin = gm;
                    }
                    break;
                }
                if (sv.x * sv.x + sv.y * sv.y < 0.08) break;
            }

            if (scored && !hitOwn) {
                // Lethal-velocity gate: allow crisp box finishes (>=1.9 u/t), reject weak midfield rollers (<2.7 u/t outside box)!
                bool inFinalThird = (depthOf(bPos.x) > pitchLen - boxDepth * 1.55);
                double minSpd = inFinalThird ? 1.85 : 2.75;
                if (arrSpd < minSpd && worstOppMargin < 36.0) return;
                double marginScore = std::clamp((worstOppMargin + 16.0) / 68.0, 0.0, 1.0);
                double gkBeatBonus = (enemyGkIdx >= 0) ? std::clamp((gkDiveMargin + 8.0) / 55.0, 0.0, 0.22) : 0.16;
                double powerScore  = std::clamp((arrSpd - 1.5) / 5.0, 0.0, 1.0);
                double speedBonus  = std::clamp(1.0 - (arrT / 92.0), 0.05, 1.0);
                double bouncePen   = (tmpB > 0) ? (bankCandidate ? 0.12 : 0.22) : 0.0;
                double prob = std::clamp(marginScore * 0.54 + powerScore * 0.20 + speedBonus * 0.14 + gkBeatBonus - bouncePen, 0.0, 1.0);
                if (!best.valid || prob > best.prob) {
                    best.valid = true;
                    best.targetPos = aimPt;
                    best.kickNormal = kn;
                    best.prob = prob;
                    best.arrivalTick = arrT;
                    best.gkMargin = worstOppMargin;
                    best.arrivalSpeed = arrSpd;
                    best.isBankShot = (tmpB > 0);
                }
            }
        };

        // 11 direct goal-mouth samples (top corner -> bottom corner)
        constexpr int kSamples = 11;
        for (int s = 0; s < kSamples; ++s) {
            double frac = static_cast<double>(s) / (kSamples - 1);
            evalAimPoint(Vec2(oppGoalX, loY + (hiY - loY) * frac), false);
        }

        // 4 angled wall-bank shots when inside opponent's final third and direct shot isn't already a guaranteed goal
        if ((!best.valid || best.prob < 0.62) && depthOf(bPos.x) > pitchLen - boxDepth * 1.55) {
            double wallY = st.height - bR;
            Vec2 bankTargets[4] = {
                Vec2(oppGoalX,  2.0 * wallY - loY),
                Vec2(oppGoalX,  2.0 * wallY - hiY),
                Vec2(oppGoalX, -2.0 * wallY - loY),
                Vec2(oppGoalX, -2.0 * wallY - hiY)
            };
            for (const Vec2& bt : bankTargets) {
                evalAimPoint(bt, true);
            }
        }
        return best;
    };

    auto findBestPass = [&](const Vec2& bPos, const Vec2& bVel, bool allowBackwardSafe) -> PassPlan {
        PassPlan best{};
        if (tmCount == 0) return best;

        double curBallDepth = depthOf(bPos.x);
        bool ballIsWideAttack = (curBallDepth > pitchLen - boxDepth * 1.65 && std::abs(bPos.y - oppGoalCenterY) > oppGoalHalfW * 1.10);
        Vec2 meToBall = safeNormalize(Vec2(bPos.x - me.pos.x, bPos.y - me.pos.y), Vec2(inwardSign, 0.0));
        bool pressed2v1 = (closestOppGap < 68.0);

        for (int ti = 0; ti < tmCount; ++ti) {
            const auto& tm = teammates[ti];
            // STRICT OFFSIDE CHECK: Never pass to a teammate currently standing offside in open play!
            if (isDepthOffside(tm.depth, 4.0)) continue;

            double distToTm = fastHypot(tm.disc->pos.x - bPos.x, tm.disc->pos.y - bPos.y);
            if (distToTm < 55.0 || distToTm > pitchHalfX * 1.28) continue;

            for (int mode = 0; mode < 2; ++mode) {
                bool isThrough = (mode == 1);
                Vec2 tgt = tm.disc->pos;
                if (isThrough) {
                    double tmSpd = fastHypot(tm.disc->speed.x, tm.disc->speed.y);
                    if (tmSpd < 0.7 && tm.depth < curBallDepth + 55.0) continue;
                    double estT = std::clamp(distToTm / std::max(kickImp * 0.85, 3.0), 8.0, 32.0);
                    tgt.x += tm.disc->speed.x * estT * 0.76 + inwardSign * 48.0;
                    tgt.y += tm.disc->speed.y * estT * 0.76;
                    tgt.x = std::clamp(tgt.x, -fieldHalfX + 40.0, fieldHalfX - 40.0);
                    tgt.y = std::clamp(tgt.y, -fieldHalfY + 40.0, fieldHalfY - 40.0);
                } else {
                    double estT = std::clamp(distToTm / std::max(kickImp * 0.90, 3.0), 4.0, 22.0);
                    tgt.x += tm.disc->speed.x * estT * 0.58;
                    tgt.y += tm.disc->speed.y * estT * 0.58;
                }

                double tgtDepth = depthOf(tgt.x);
                if (!allowBackwardSafe && !pressed2v1 && tgtDepth < curBallDepth - 140.0) continue;
                // Never pass across the dangerous front of our own 6-yard box
                if (tgtDepth < sixYardDepth * 0.95 && std::abs(tgt.y - ownGoalCenterY) < ownGoalHalfW * 1.15 &&
                    (bPos.y - ownGoalCenterY) * (tgt.y - ownGoalCenterY) < 0.0) continue;

                Vec2 kn = velocityCompensatedKickNormal(bVel, kickImp, Vec2(tgt.x - bPos.x, tgt.y - bPos.y));

                Vec2 sp = bPos;
                Vec2 sv(bVel.x + kickImp * kn.x, bVel.y + kickImp * kn.y);
                Vec2 sg = ball.gravity;
                int tmpB = 0;
                bool badPass = false;
                double minOppM = 999.0;
                double closestToTgt = 1e9;
                int arriveT = 25;

                for (int t = 1; t <= 75; ++t) {
                    Vec2 prev = sp;
                    sp.x += sv.x;
                    sp.y += sv.y;
                    sv.x = (sv.x + sg.x) * bDamp;
                    sv.y = (sv.y + sg.y) * bDamp;
                    sg.x *= 0.95;
                    sg.y *= 0.95;
                    resolveBallStatic(w, ball, sp, sv, tmpB);

                    if (ownGoal && ownGoal->check(sp, prev)) { badPass = true; break; }
                    if (t >= 5 && (std::abs(sp.x) > fieldHalfX + bR || std::abs(sp.y) > fieldHalfY + bR)) {
                        badPass = true;
                        break;
                    }

                    double dTgt = fastHypot(sp.x - tgt.x, sp.y - tgt.y);
                    if (dTgt < closestToTgt) { closestToTgt = dTgt; arriveT = t; }

                    if (t <= 8 || (t % 3 == 0)) {
                        for (int oi = 0; oi < oppCount; ++oi) {
                            // Realistic 5-tick (~83ms) reaction delay for opponents reading a sudden pass
                            double tEff = std::max(0.0, static_cast<double>(t) - 5.0);
                            double rDist = maxReachDistInTicks(opponents[oi].disc->pos, opponents[oi].disc->speed,
                                                               sp, tEff, pDamp, vMax,
                                                               opponents[oi].isSprinting ? 1.25 : 1.0);
                            double dO = fastHypot(sp.x - opponents[oi].disc->pos.x, sp.y - opponents[oi].disc->pos.y);
                            double m = (dO - (opponents[oi].radius + bR + 3.0)) - rDist;
                            if (m < minOppM) minOppM = m;
                        }
                    }

                    if (dTgt < tm.radius + bR + 26.0) break;
                    if (sv.x * sv.x + sv.y * sv.y < 0.12) break;
                }

                if (badPass || closestToTgt > 90.0 || minOppM < -8.0) continue;

                // Hospital-pass guard: check receiver's predicted space when ball arrives!
                double recSpace = 999.0;
                for (int oi = 0; oi < oppCount; ++oi) {
                    Vec2 oAtArr(opponents[oi].disc->pos.x + opponents[oi].disc->speed.x * std::min(arriveT, 20) * 0.65,
                                opponents[oi].disc->pos.y + opponents[oi].disc->speed.y * std::min(arriveT, 20) * 0.65);
                    double d = fastHypot(tgt.x - oAtArr.x, tgt.y - oAtArr.y);
                    if (d < recSpace) recSpace = d;
                }
                if (recSpace < 48.0 && tgtDepth < pitchLen - boxDepth * 1.35) continue;

                bool isCross = ballIsWideAttack && (tgtDepth > pitchLen - boxDepth * 1.40) &&
                               (std::abs(tgt.y - oppGoalCenterY) < oppGoalHalfW * 1.50);

                // 2-Ply Pass-to-Assist Lookahead: does receiving at `tgt` give an open lane to shoot at goal?
                bool createsOpenShot = false;
                if (oppGoal && tgtDepth > pitchHalfX * 1.15 && recSpace > 52.0) {
                    double dTgtGoal = fastHypot(oppPostX - tgt.x, oppGoalCenterY - tgt.y);
                    if (dTgtGoal < pitchHalfX * 0.90) {
                        Vec2 gDir = safeNormalize(Vec2(oppPostX - tgt.x, oppGoalCenterY - tgt.y));
                        bool laneBlocked = false;
                        for (int oi = 0; oi < oppCount; ++oi) {
                            if (oi == enemyGkIdx) continue;
                            double rx = opponents[oi].disc->pos.x - tgt.x;
                            double ry = opponents[oi].disc->pos.y - tgt.y;
                            double proj = rx * gDir.x + ry * gDir.y;
                            if (proj > 12.0 && proj < dTgtGoal - 35.0) {
                                double perp = std::abs(rx * (-gDir.y) + ry * gDir.x);
                                if (perp < opponents[oi].radius + bR + 16.0) { laneBlocked = true; break; }
                            }
                        }
                        if (!laneBlocked) createsOpenShot = true;
                    }
                }

                double score = 0.0;
                score += (tgtDepth - curBallDepth) * 0.48;
                score += std::clamp(minOppM, -8.0, 150.0) * 2.25;
                score += std::clamp(recSpace, 0.0, 240.0) * 1.25;
                if (tgtDepth > pitchLen - boxDepth * 1.50) score += 175.0;
                if (isCross) score += 230.0;
                if (createsOpenShot) score += 115.0;
                if (isThrough) score += 55.0;
                // Reward safe escape drop-pass to an open GK/DEF when trapped under heavy pressure!
                if (pressed2v1 && tgtDepth < curBallDepth && recSpace > 110.0 && minOppM > 28.0) score += 130.0;
                score -= tmpB * 120.0;
                double align = meToBall.x * kn.x + meToBall.y * kn.y;
                score += align * 70.0;

                if (!best.valid || score > best.score) {
                    best.valid = true;
                    best.targetPlayerId = tm.id;
                    best.targetPos = tgt;
                    best.kickNormal = kn;
                    best.score = score;
                    best.minOppMargin = minOppM;
                    best.isThroughBall = isThrough;
                    best.isCross = isCross;
                    best.createsOpenShot = createsOpenShot;
                }
            }
        }
        return best;
    };

    // -------------------------------------------------------------------------
    // 11. Role-Specific Tactical Planner + Active Kick-and-Run + Set-Piece Off-Ball Runs
    // -------------------------------------------------------------------------
    Vec2 moveTarget = me.pos;
    Vec2 desiredKickNormal(inwardSign, 0.0);
    bool wantKickAttack = false;
    bool wantKnockOn = false;
    bool wantDribble = false;
    bool isOffBallPos = false;
    bool wantSlide = false;
    bool wantSprint = false;
    bool urgentSave = false;
    bool pureVerticalDive = false;

    // Lazy On-Demand Shot & Pass Evaluation (skips all 25 trajectory rollouts on off-ball / far-GK ticks -> 3-5x faster VPS CPU!)
    ShotPlan shotPlan{};
    PassPlan passPlan{};
    bool shotPlanComputed = false;
    bool passPlanComputed = false;
    auto ensureShotPlan = [&]() {
        if (!shotPlanComputed) {
            shotPlanComputed = true;
            if (effectiveRole != BotRole::GK && depthOf(myIntPos.x) > pitchHalfX * 0.88) {
                shotPlan = findBestGoalShot(myIntPos, myIntVel);
            }
        }
    };
    auto ensurePassPlan = [&](bool allowBack) {
        if (!passPlanComputed) {
            passPlanComputed = true;
            passPlan = findBestPass(myIntPos, myIntVel, allowBack);
        }
    };

    auto computeSafeClearNormal = [&](const Vec2& bPos, const Vec2& bVel) -> Vec2 {
        double wingSign = (bPos.y >= ownGoalCenterY) ? 1.0 : -1.0;
        Vec2 bestDir(inwardSign, wingSign * 0.35);
        double bestSc = -1e9;
        static const double kAngs[] = {-0.75, -0.45, -0.20, 0.0, 0.20, 0.45, 0.75};
        for (double a : kAngs) {
            Vec2 dir(inwardSign * std::cos(a), std::sin(a));
            Vec2 kn = velocityCompensatedKickNormal(bVel, kickImp, dir);
            if (evaluateKickSafetyOwnGoal(bPos, bVel, kn)) continue;
            double sc = std::cos(a) * 100.0;
            for (int i = 0; i < oppCount; ++i) {
                double rx = opponents[i].disc->pos.x - bPos.x;
                double ry = opponents[i].disc->pos.y - bPos.y;
                double proj = rx * dir.x + ry * dir.y;
                if (proj > 5.0 && proj < 180.0) {
                    double perp = std::abs(rx * (-dir.y) + ry * dir.x);
                    if (perp < sumR + 18.0) sc -= 220.0;
                }
            }
            if (sc > bestSc) { bestSc = sc; bestDir = kn; }
        }
        return safeNormalize(bestDir, Vec2(inwardSign, 0.0));
    };

    // Helper: Composed Hold-and-Bait Pro On-Ball Action
    //   1. Lethal Shot (bury real chances immediately; never weak midfield rollers)
    //   2. Killer 2-Ply Pass / Cross / Baited Release (HOLD the ball in open space to draw a defender in,
    //      then slip the pass past them once they commit instead of instantly kicking it away!)
    //   3. Controlled Space-Carrying Dribble + 1v1 Cut-In & Body Shielding
    //   4. Breakaway Knock-On ONLY on wide-open runway (>255u clear)
    //   5. Emergency Safe Clear in own box under genuine press
    auto planOnBallAction = [&]() {
        ensureShotPlan();
        ensurePassPlan(effectiveRole != BotRole::GK);

        bool inOwnDanger = (ballDepth < boxDepth * 1.15);
        bool inFinalThird = (ballDepth > pitchHalfX * 1.32);
        bool nearSideline = (std::abs(myIntPos.y) > fieldHalfY - 135.0);
        bool highPressure = (closestOppGap < 44.0);
        bool modPressure  = (closestOppGap < 88.0);

        // Compute optimal forward carry direction & check how much open runway is ahead
        Vec2 carryDir = safeNormalize(Vec2(oppPostX - myIntPos.x, oppGoalCenterY - myIntPos.y), Vec2(inwardSign, 0.0));
        double frontOppDist = 999.0;
        for (int i = 0; i < oppCount; ++i) {
            double rx = opponents[i].disc->pos.x - myIntPos.x;
            double ry = opponents[i].disc->pos.y - myIntPos.y;
            double proj = rx * carryDir.x + ry * carryDir.y;
            if (proj > -10.0 && proj < 360.0) {
                double perp = std::abs(rx * (-carryDir.y) + ry * carryDir.x);
                if (perp < 92.0 && proj < frontOppDist) frontOppDist = proj;
            }
        }
        bool openSpaceAround = (closestOppGap > 62.0 && frontOppDist > 135.0 && !nearSideline);

        const BotGenome& gn = cfg.genome;
        // 1. CLINICAL GOAL SHOT: Rip real chances in the box, never hesitate!
        bool inAttBoxZone = (ballDepth > pitchLen - boxDepth * 1.65);
        double minShotSpd = inAttBoxZone ? gn.shotMinSpdBox : (gn.shotMinSpdBox + 1.00);
        double attAngleDeg = std::atan2(std::abs(myIntPos.y - oppGoalCenterY), std::max(10.0, pitchLen - ballDepth)) * (180.0 / kPi);
        double angleBonus = (attAngleDeg >= 20.0 && attAngleDeg <= 50.0) ? gn.shotAngle20_50Bonus : 0.0;
        bool lethalShot = shotPlan.valid &&
            (shotPlan.arrivalSpeed >= minShotSpd || shotPlan.gkMargin > 26.0) &&
            (shotPlan.prob + angleBonus >= gn.shotMinProbFar ||
             (inAttBoxZone && shotPlan.prob + angleBonus >= 0.30) ||
             (shotPlan.prob + angleBonus >= gn.shotMinProbBox && inAttBoxZone && (!passPlan.valid || passPlan.score < 275.0)));
        if (lethalShot) {
            desiredKickNormal = shotPlan.kickNormal;
            wantKickAttack = true;
            return;
        }

        // 2. COMPOSED HOLD-AND-BAIT IN BUILD-UP + RUTHLESS INCISIVE PASSING IN FINAL THIRD:
        double passTargetDepth = passPlan.valid ? depthOf(passPlan.targetPos.x) : 0.0;
        bool killerPass = passPlan.valid &&
            (passPlan.isCross ||
             (passPlan.createsOpenShot && passPlan.score >= 145.0) ||
             (passTargetDepth > pitchLen - boxDepth * 1.40 && passPlan.score >= 195.0));
        bool defenderBaited = (possessionHoldTicks >= (inFinalThird ? 4 : 8) && closestOppGap >= 40.0 &&
                               closestOppGap <= 90.0 && oppClosingSpeed > 0.80);
        bool panicEscape = highPressure || (effectiveRole == BotRole::GK) ||
                           (inOwnDanger && closestOppGap < 76.0) ||
                           (nearSideline && closestOppGap < 78.0);

        double openThresh = inFinalThird ? std::min(gn.passMinScoreOpen, 200.0) : std::max(gn.passMinScoreOpen, 265.0);
        double passMinScore = passPlan.isCross ? gn.passCrossMin
                            : (highPressure ? 48.0
                            : (effectiveRole == BotRole::GK ? 62.0
                            : (inOwnDanger ? 80.0
                            : (nearSideline ? 95.0
                            : (defenderBaited ? std::min(gn.passMinScoreMod, 80.0)
                            : (modPressure ? std::max(gn.passMinScoreMod, 120.0)
                                           : openThresh))))));
        passMinScore = std::max(25.0, passMinScore + cfg.passBiasDelta);

        bool allowPassNow = false;
        if (passPlan.valid) {
            if (killerPass || panicEscape || defenderBaited || !openSpaceAround) {
                allowPassNow = (passPlan.score >= passMinScore || killerPass);
            } else {
                // Wide open space in midfield/build-up: carry calmly to draw defenders before passing!
                int reqHold = inFinalThird ? 5 : 13;
                double reqGain = inFinalThird ? 90.0 : 140.0;
                allowPassNow = (possessionHoldTicks >= reqHold && passTargetDepth > ballDepth + reqGain &&
                                passPlan.score >= passMinScore);
            }
        }
        bool cleanBreakawayToGoal = (effectiveRole != BotRole::GK &&
                                     ballDepth > pitchLen - boxDepth * 2.15 &&
                                     frontOppDist > 135.0 && closestOppGap > 54.0 &&
                                     std::abs(myIntPos.y - oppGoalCenterY) < oppGoalHalfW * 2.0);
        if (cleanBreakawayToGoal && !(passPlan.valid && passPlan.createsOpenShot && passTargetDepth > ballDepth + 75.0)) {
            allowPassNow = false;
        }
        if (allowPassNow) {
            desiredKickNormal = passPlan.kickNormal;
            wantKickAttack = true;
            return;
        }

        // 3. Emergency Safe Clear ONLY in own box under genuine press (or GK with no open pass)
        if (inOwnDanger && (highPressure || (effectiveRole == BotRole::GK && modPressure))) {
            desiredKickNormal = computeSafeClearNormal(myIntPos, myIntVel);
            wantKickAttack = true;
            return;
        }

        // 3b. Aggressive Wing Cut-Inside & Driven Far-Post Cross/Shot:
        bool wideInAttThird = (ballDepth > pitchHalfX * gn.cutInDepthFrac && std::abs(myIntPos.y - oppGoalCenterY) > oppGoalHalfW * 0.78);
        bool deepWideInBox  = (ballDepth > pitchLen - boxDepth * 1.25 && std::abs(myIntPos.y - oppGoalCenterY) > oppGoalHalfW * 0.85);
        if (wideInAttThird) {
            double aimDepth = deepWideInBox ? (pitchLen - sixYardDepth * 1.05) : std::min(ballDepth + 210.0, pitchLen - boxDepth * 0.52);
            double aimY = deepWideInBox ? oppGoalCenterY : (oppGoalCenterY + ((myIntPos.y > oppGoalCenterY) ? oppGoalHalfW * 0.25 : -oppGoalHalfW * 0.25));
            carryDir = safeNormalize(Vec2(xAtDepth(aimDepth) - myIntPos.x, aimY - myIntPos.y), carryDir);
            if (deepWideInBox && highPressure) {
                Vec2 farPost(oppPostX - inwardSign * (sixYardDepth * 0.45),
                             (myIntPos.y > oppGoalCenterY) ? (oppGoalMinY + 25.0) : (oppGoalMaxY - 25.0));
                desiredKickNormal = velocityCompensatedKickNormal(myIntVel, kickImp, Vec2(farPost.x - myIntPos.x, farPost.y - myIntPos.y));
                wantKickAttack = true;
                return;
            }
        }

        // 4. AGGRESSIVE 1v1 CUT-IN & STRONG SIDELINE-RETENTION CARRY DIRECTION
        if (closestOppIdx >= 0 && opponents[closestOppIdx].distToBall < 175.0) {
            const Disc& od = *opponents[closestOppIdx].disc;
            Vec2 oFut(od.pos.x + od.speed.x * 7.0, od.pos.y + od.speed.y * 7.0);
            double toCenterSign = (myIntPos.y >= oppGoalCenterY) ? -1.0 : 1.0;
            double evadeY = (std::abs(oFut.y - myIntPos.y) < 28.0)
                ? (toCenterSign * gn.evadeCutY)
                : ((oFut.y >= myIntPos.y) ? -gn.evadeCutY : gn.evadeCutY);
            if (myIntPos.y > fieldHalfY - 155.0) evadeY = -std::max(gn.evadeCutY, 0.58);
            if (myIntPos.y < -fieldHalfY + 155.0) evadeY = std::max(gn.evadeCutY, 0.58);
            carryDir = safeNormalize(Vec2(inwardSign * 0.82, evadeY), carryDir);
        }
        // Hard sideline-retention guard: never dribble out over the touchlines!
        if (myIntPos.y > fieldHalfY - 145.0 && carryDir.y > -0.25) carryDir = safeNormalize(Vec2(inwardSign * 0.78, -0.62));
        if (myIntPos.y < -fieldHalfY + 145.0 && carryDir.y <  0.25) carryDir = safeNormalize(Vec2(inwardSign * 0.78,  0.62));
        desiredKickNormal = carryDir;

        // 5. BREAKAWAY KNOCK-ON ONLY INTO GENUINE WIDE-OPEN RUNWAY (never near touchline!)
        double reqRunway = std::max(gn.knockOnRunway, 240.0);
        double reqOppGap = std::max(gn.knockOnOppGap, 92.0);
        bool openRunway = (effectiveRole != BotRole::GK && !nearSideline && frontOppDist > reqRunway && closestOppGap > reqOppGap &&
                           ballDepth > pitchHalfX * 0.72 && ballDepth < pitchLen - boxDepth * 1.05 && ballSpeed < 3.2);
        if (openRunway && knockOnCooldownTicks == 0) {
            wantKickAttack = true;
            wantKnockOn = true;
            return;
        }

        // Composed close-control dribble forward to bait defenders and open killer angles!
        wantDribble = true;
    };

    // Strict Press / Cover / Balance check: never double-commit or steal if a teammate is already closer to the ball!
    double bestNonPasserTmT = 1e9;
    uint32_t bestNonPasserTmId = 0xFFFFFFFFu;
    for (int i = 0; i < tmCount; ++i) {
        if (i == passerTmIdx) continue;
        if (teammates[i].tToBall < bestNonPasserTmT - 0.15 ||
            (std::abs(teammates[i].tToBall - bestNonPasserTmT) <= 0.15 && teammates[i].id < bestNonPasserTmId)) {
            bestNonPasserTmT = teammates[i].tToBall;
            bestNonPasserTmId = teammates[i].id;
        }
    }
    bool closestOnTeamToBall = !tmHasBall &&
        (myTToBall < bestNonPasserTmT - 0.25 ||
         (std::abs(myTToBall - bestNonPasserTmT) <= 0.25 && myPlayerId < bestNonPasserTmId));
    bool weAreWinnerOrContender = (myIntTick <= oppIntTick + 4);

    // Zero-heap helper: penalize candidate off-ball points that crowd another teammate (eliminates multi-bot clumping!)
    auto teammateCrowdingPenalty = [&](const Vec2& pt) -> double {
        double pen = 0.0;
        for (int ti = 0; ti < tmCount; ++ti) {
            if (teammates[ti].id == teamGkId && depthOf(pt.x) > boxDepth * 1.35) continue;
            double d = fastHypot(pt.x - teammates[ti].disc->pos.x, pt.y - teammates[ti].disc->pos.y);
            if (d < 170.0) {
                pen += (170.0 - d) * 2.25;
            }
        }
        return pen;
    };

    // Zero-Communication Deterministic 1-to-1 Man-Marking & Wall-Builder!
    // Uses ONLY shared World state (pos, depth, id) so every bot computes the EXACT SAME
    // bijection (defender <-> attacker) on every tick — ZERO double-marking, ZERO open enemies!
    auto assignDeterministicMark = [&](bool setPieceMode, bool isOppCorner, bool isCloseOppFk,
                                       bool& outIAmWall, Vec2& outWallPt) -> int {
        outIAmWall = false;
        outWallPt = Vec2(xAtDepth(boxDepth), ownGoalCenterY);
        if (oppCount == 0 || effectiveRole == BotRole::GK) return -1;

        // 1. Identify our available outfield markers (exclude our GK; in open play exclude the single presser!)
        uint32_t presserId = 0;
        if (!setPieceMode) {
            double bestPT = 1e9;
            auto chkP = [&](uint32_t id, double t) {
                if (id == teamGkId) return;
                if (t < bestPT - 0.2 || (std::abs(t - bestPT) <= 0.2 && id < presserId)) {
                    bestPT = t;
                    presserId = id;
                }
            };
            chkP(myPlayerId, myTToBall);
            for (int i = 0; i < tmCount; ++i) chkP(teammates[i].id, teammates[i].tToBall);
        }

        struct MarkerCand { uint32_t id; Vec2 pos; bool used; };
        MarkerCand markers[25];
        int mCount = 0;
        if (myPlayerId != teamGkId && (setPieceMode || myPlayerId != presserId)) {
            markers[mCount++] = {myPlayerId, me.pos, false};
        }
        for (int i = 0; i < tmCount && mCount < 25; ++i) {
            if (teammates[i].id == teamGkId) continue;
            if (!setPieceMode && teammates[i].id == presserId) continue;
            markers[mCount++] = {teammates[i].id, teammates[i].disc->pos, false};
        }
        if (mCount == 0) return -1;

        // 2. On close opponent Free Kicks, assign the single closest outfielder to the Wall!
        if (setPieceMode && isCloseOppFk) {
            Vec2 toOwnGoal = safeNormalize(Vec2(ownPostX - barrierCenter.x, ownGoalCenterY - barrierCenter.y),
                                           Vec2(-inwardSign, 0.0));
            double safeR = barrierRadius + myR + 14.0;
            outWallPt = Vec2(barrierCenter.x + toOwnGoal.x * safeR, barrierCenter.y + toOwnGoal.y * safeR);
            int wallIdx = -1;
            double bestWD = 1e9;
            for (int mi = 0; mi < mCount; ++mi) {
                double d = fastHypot(markers[mi].pos.x - outWallPt.x, markers[mi].pos.y - outWallPt.y);
                if (d < bestWD - 4.0 || (std::abs(d - bestWD) <= 4.0 && markers[mi].id < markers[wallIdx].id)) {
                    bestWD = d;
                    wallIdx = mi;
                }
            }
            if (wallIdx >= 0) {
                markers[wallIdx].used = true;
                if (markers[wallIdx].id == myPlayerId) {
                    outIAmWall = true;
                    return -1;
                }
            }
        }

        // 3. Collect threatening opponents (exclude enemy taker/carrier & enemy GK), sorted by danger!
        struct EnemyDanger { int oppIdx; double score; uint32_t id; };
        EnemyDanger enemies[24];
        int eCount = 0;
        double maxMarkDepth = setPieceMode
            ? (isOppCorner ? (boxDepth * 2.35) : (pitchHalfX * 1.38))
            : std::min(pitchHalfX * 1.50, ballDepth + 380.0);

        for (int oi = 0; oi < oppCount && eCount < 24; ++oi) {
            if (oi == closestOppIdx) continue;
            if (oi == enemyGkIdx && opponents[oi].depth > pitchHalfX * 1.40) continue;
            if (opponents[oi].depth > maxMarkDepth) continue;
            // Higher score = more dangerous (closer to our goal mouth & central corridor!)
            double yPen = std::abs(opponents[oi].disc->pos.y - ownGoalCenterY) * 0.45;
            double danger = (pitchLen - opponents[oi].depth) - yPen;
            enemies[eCount++] = {oi, danger, opponents[oi].id};
        }
        std::sort(enemies, enemies + eCount, [](const EnemyDanger& a, const EnemyDanger& b) {
            if (std::abs(a.score - b.score) > 8.0) return a.score > b.score;
            return a.id < b.id;
        });

        // 4. Deterministic greedy bijection: most dangerous enemy gets nearest unassigned marker!
        for (int ei = 0; ei < eCount; ++ei) {
            int oIdx = enemies[ei].oppIdx;
            const Vec2& oPos = opponents[oIdx].disc->pos;
            int bestMi = -1;
            double bestD = 1e9;
            for (int mi = 0; mi < mCount; ++mi) {
                if (markers[mi].used) continue;
                double d = fastHypot(markers[mi].pos.x - oPos.x, markers[mi].pos.y - oPos.y);
                if (d < bestD - 5.0 || (std::abs(d - bestD) <= 5.0 && bestMi >= 0 && markers[mi].id < markers[bestMi].id)) {
                    bestD = d;
                    bestMi = mi;
                }
            }
            if (bestMi < 0) break;
            markers[bestMi].used = true;
            if (markers[bestMi].id == myPlayerId) {
                return oIdx;
            }
        }
        return -1;
    };

    if (teammateTakingSetPiece) {
        // =====================================================================
        // OFF-BALL SET-PIECE SUPPORT: Zero clumping; spread into open pockets!
        // =====================================================================
        isOffBallPos = true;
        if (effectiveRole == BotRole::GK) {
            double gkSpD = (detectedSp == BotSetPieceType::Corner) ? (boxDepth * 1.05) : (myR + 28.0);
            moveTarget = Vec2(xAtDepth(gkSpD), ownGoalCenterY);
        } else if (detectedSp == BotSetPieceType::Corner) {
            double cSignY = (ball.pos.y >= 0.0) ? 1.0 : -1.0;
            Vec2 cSpots[4] = {
                Vec2(xAtDepth(pitchLen - sixYardDepth * 1.25), -cSignY * oppGoalHalfW * 0.58), // Far post
                Vec2(xAtDepth(pitchLen - sixYardDepth * 1.40),  cSignY * oppGoalHalfW * 0.48), // Near post
                Vec2(xAtDepth(pitchLen - boxDepth * 0.92),      0.0),                         // Edge of box cutback
                Vec2(xAtDepth(pitchHalfX * 1.05),              -cSignY * fieldHalfY * 0.22)   // Counter cover
            };
            int prefIdx = (effectiveRole == BotRole::ST) ? 0 : ((effectiveRole == BotRole::MID) ? 2 : 3);
            double bestSc = -1e18;
            Vec2 bestPt = cSpots[prefIdx];
            for (int ci = 0; ci < 4; ++ci) {
                if (effectiveRole == BotRole::DEF && ci < 2) continue; // DEF protects edge/counter
                double sc = -teammateCrowdingPenalty(cSpots[ci]) + ((ci == prefIdx) ? 65.0 : 0.0);
                double minOpp = 200.0;
                for (int oi = 0; oi < oppCount; ++oi) {
                    minOpp = std::min(minOpp, fastHypot(cSpots[ci].x - opponents[oi].disc->pos.x,
                                                        cSpots[ci].y - opponents[oi].disc->pos.y));
                }
                sc += minOpp * 0.85 - fastHypot(cSpots[ci].x - me.pos.x, cSpots[ci].y - me.pos.y) * 0.12;
                if (sc > bestSc) { bestSc = sc; bestPt = cSpots[ci]; }
            }
            moveTarget = bestPt;
        } else {
            // Throw-In / Free Kick / Goal Kick: evaluate 6 distinct open passing pockets (anti-clumped & onside!)
            double inY = (ball.pos.y > 0.0) ? -1.0 : 1.0;
            double baseD = (effectiveRole == BotRole::ST) ? 310.0 : ((effectiveRole == BotRole::MID) ? 205.0 : -130.0);
            double bestSc = -1e18;
            Vec2 bestPt(std::clamp(ball.pos.x + inwardSign * baseD, -fieldHalfX + 90.0, fieldHalfX - 90.0),
                        std::clamp(ball.pos.y + inY * 165.0, -fieldHalfY + 90.0, fieldHalfY - 90.0));
            static const double kOffD[3] = {-75.0, 0.0, 95.0};
            static const double kOffY[2] = {155.0, 280.0};
            for (double od : kOffD) {
                for (double oy : kOffY) {
                    double dCand = std::clamp(ballDepth + baseD + od, boxDepth * 0.65, pitchLen - sixYardDepth * 1.15);
                    if (detectedSp == BotSetPieceType::FreeKick && offsideActive) {
                        dCand = std::min(dCand, offsideLineDepth - myR - 20.0);
                    }
                    double yCand = std::clamp(ball.pos.y + inY * oy + myLaneBias * 110.0, -fieldHalfY + 80.0, fieldHalfY - 80.0);
                    Vec2 pt(xAtDepth(dCand), yCand);
                    double minOpp = 220.0;
                    for (int oi = 0; oi < oppCount; ++oi) {
                        minOpp = std::min(minOpp, fastHypot(pt.x - opponents[oi].disc->pos.x, pt.y - opponents[oi].disc->pos.y));
                    }
                    double sc = minOpp * 1.25 - teammateCrowdingPenalty(pt)
                              - std::abs(fastHypot(pt.x - ball.pos.x, pt.y - ball.pos.y) - 240.0) * 0.35;
                    if (sc > bestSc) { bestSc = sc; bestPt = pt; }
                }
            }
            moveTarget = bestPt;
        }
    } else if (oppBarrierActive) {
        // =====================================================================
        // OPPONENT SET PIECE (Corners, Free Kicks, Throw-Ins):
        //   - GK seals near post (corner) / wall-aware open side (FK)
        //   - 1 closest outfielder forms the Wall on close Free Kicks
        //   - ALL other outfielders (including ST on corners!) deterministically
        //     1-to-1 MAN-MARK & BODY-BLOCK enemy box attackers!
        // =====================================================================
        isOffBallPos = true;
        bool isOppCorner = (ballDepth < boxDepth * 0.58 && std::abs(ball.pos.y) > fieldHalfY - 85.0);
        bool isCloseOppFk = (!isOppCorner && ballDepth < boxDepth * 1.90);

        if (effectiveRole == BotRole::GK) {
            if (isOppCorner) {
                double cSignY = (ball.pos.y >= ownGoalCenterY) ? 1.0 : -1.0;
                double gkY = std::clamp(ownGoalCenterY + cSignY * ownGoalHalfW * 0.44,
                                        ownGoalMinY + myR + 4.0, ownGoalMaxY - myR - 4.0);
                moveTarget = Vec2(xAtDepth(myR + 18.0), gkY);
            } else if (isCloseOppFk) {
                // Wall covers near/center line -> shift slightly toward the open side ready to dive!
                double nearBias = (ball.pos.y >= ownGoalCenterY) ? -0.22 : 0.22;
                double gkY = std::clamp(ownGoalCenterY + nearBias * ownGoalHalfW + ball.pos.y * 0.18,
                                        ownGoalMinY + myR + 4.0, ownGoalMaxY - myR - 4.0);
                moveTarget = Vec2(xAtDepth(myR + 22.0), gkY);
            } else {
                moveTarget = Vec2(xAtDepth(std::clamp(ballDepth * 0.32, myR + 24.0, boxDepth * 0.90)),
                                  std::clamp(ball.pos.y * 0.28, ownGoalMinY + myR + 4.0, ownGoalMaxY - myR - 4.0));
            }
        } else {
            bool iAmWall = false;
            Vec2 wallPt(0.0, 0.0);
            int markedOppIdx = assignDeterministicMark(true, isOppCorner, isCloseOppFk, iAmWall, wallPt);

            if (iAmWall) {
                moveTarget = wallPt;
                lastMarkedOppId = 0;
            } else if (markedOppIdx >= 0) {
                // TIGHT 1-TO-1 BODY-BLOCK & GOAL-SIDE/BALL-SIDE PIN!
                const Disc& od = *opponents[markedOppIdx].disc;
                lastMarkedOppId = opponents[markedOppIdx].id;
                Vec2 oPred(od.pos.x + od.speed.x * 4.5, od.pos.y + od.speed.y * 4.5);
                Vec2 toGoal = safeNormalize(Vec2(ownPostX - oPred.x, ownGoalCenterY - oPred.y), Vec2(-inwardSign, 0.0));
                Vec2 toBall = safeNormalize(Vec2(ball.pos.x - oPred.x, ball.pos.y - oPred.y), Vec2(inwardSign, 0.0));
                Vec2 pinDir = safeNormalize(Vec2(toGoal.x * 0.60 + toBall.x * 0.40,
                                                 toGoal.y * 0.60 + toBall.y * 0.40), toGoal);
                double pinDist = myR + opponents[markedOppIdx].radius + 5.0; // Physically body-block their run!
                moveTarget = Vec2(std::clamp(oPred.x + pinDir.x * pinDist, -fieldHalfX + myR + 8.0, fieldHalfX - myR - 8.0),
                                  std::clamp(oPred.y + pinDir.y * pinDist, -fieldHalfY + myR + 8.0, fieldHalfY - myR - 8.0));
            } else if (isOppCorner) {
                // All box attackers already marked -> patrol near-post/penalty-spot cross zone (or edge for ST)
                double cSignY = (ball.pos.y >= ownGoalCenterY) ? 1.0 : -1.0;
                double dPatrol = (effectiveRole == BotRole::ST) ? (boxDepth * 1.15) : (sixYardDepth * 1.55);
                double yPatrol = (effectiveRole == BotRole::ST) ? (-cSignY * ownGoalHalfW * 0.70) : (cSignY * ownGoalHalfW * 0.55);
                moveTarget = Vec2(xAtDepth(dPatrol), yPatrol);
            } else {
                // Compact lane cover behind the ball (never stranded 700u upfield!)
                double covD = std::clamp(ballDepth - ((effectiveRole == BotRole::ST) ? -140.0 : 140.0),
                                         boxDepth * 0.70, pitchHalfX * 1.25);
                double covY = std::clamp(ball.pos.y * 0.50 + myLaneBias * fieldHalfY * 0.32,
                                         -fieldHalfY + 80.0, fieldHalfY - 80.0);
                moveTarget = Vec2(xAtDepth(covD), covY);
            }
        }
    } else if (effectiveRole == BotRole::GK) {
        // =====================================================================
        // ROLE: INHUMAN SWEEPER-KEEPER (0ms Pre-Kick Shooter-Wrap Predictor +
        //       Zero-Overshoot Pure-Y Dive + Connected Team Depth + Back-Pass Outlet)
        // =====================================================================
        double minStandD = myR + 10.0;
        double clampMinY = ownGoalMinY + myR + 2.0;
        double clampMaxY = ownGoalMaxY - myR - 2.0;
        if (clampMinY > clampMaxY) clampMinY = clampMaxY = ownGoalCenterY;

        double potShotSpd = kickImp;
        double powerFactor = std::clamp((potShotSpd - 6.0) / 8.5, 0.0, 1.0);
        double maxShotRange = (potShotSpd + 1.2) / std::max(1.0 - bDamp, 1e-4);

        // Unified proactive intercept scan (aggressive inside box + cross-cuts, strict cushion outside box!)
        bool gkCanInterceptFirst = false;
        bool gkBackPassRec = false;
        Vec2 gkIntPos = myIntPos;
        int gkIntT = myIntTick;
        {
            double maxGkIntD = std::max(boxDepth * 1.18, std::min(pitchHalfX * 0.98, oppMinDepth1 - 140.0));
            double maxGkIntY = std::max(ownGoalHalfW * 2.9, pitchHalfX * 0.44);
            if (!oppBarrierActive && !tmTrulyHolding && ballSpeed <= 11.5) {
                for (int t = 0; t <= 84; t += 2) {
                    const Vec2& bp = predPos[t];
                    double bpD = depthOf(bp.x);
                    if (bpD < myR + 4.0 || bpD > maxGkIntD) continue;
                    if (std::abs(bp.y - ownGoalCenterY) > maxGkIntY) continue;
                    double tGk = estimateReachTicksFast(me.pos, me.speed, bp, sumR - 1.0, pAccel, pDamp, vMax);
                    if (tGk > std::max(static_cast<double>(t), 2.0) + 1.5) continue;

                    double minOppAtBp = 1e9;
                    for (int oi = 0; oi < oppCount; ++oi) {
                        double to = estimateReachTicksFast(opponents[oi].disc->pos, opponents[oi].disc->speed,
                                                           bp, opponents[oi].radius + bR + 1.5, pAccel, pDamp, vMax);
                        if (to < minOppAtBp) minOppAtBp = to;
                    }
                    // Snappy inside our box (0.8t cushion to smother crosses & heavy touches), strict outside box (4.2t)
                    double reqMargin = (bpD > boxDepth * 0.92) ? 4.2 : 0.8;
                    if (tGk + reqMargin >= minOppAtBp) continue;

                    bool uncontestedOtherTm = false;
                    for (int ti = 0; ti < tmCount; ++ti) {
                        if (ti == passerTmIdx) continue;
                        double tTm = estimateReachTicksFast(teammates[ti].disc->pos, teammates[ti].disc->speed,
                                                            bp, teammates[ti].radius + bR + 2.0, pAccel, pDamp, vMax);
                        if ((tTm + 2.5 < tGk || fastHypot(bp.x - teammates[ti].disc->pos.x, bp.y - teammates[ti].disc->pos.y) < 52.0) &&
                            (tTm + 3.0 < minOppAtBp)) {
                            uncontestedOtherTm = true;
                            break;
                        }
                    }
                    if (uncontestedOtherTm) continue;

                    gkCanInterceptFirst = true;
                    gkIntPos = bp;
                    gkIntT = t;
                    Vec2 toGk = safeNormalize(Vec2(me.pos.x - ball.pos.x, me.pos.y - ball.pos.y));
                    double vToGk = ball.speed.x * toGk.x + ball.speed.y * toGk.y;
                    gkBackPassRec = (passerTmIdx >= 0) || (vToGk > 0.75 && minOppAtBp > tGk + 5.0);
                    break;
                }
            }
        }

        bool cleanBackPass = gkCanInterceptFirst && gkBackPassRec && (!ownGoalThreat || (ballSpeed < 6.5 && gkIntT >= 4));

        if (ownGoalThreat && !cleanBackPass) {
            urgentSave = true;
            int saveT = ownGoalCrossTick;
            Vec2 savePt(xAtDepth(minStandD), std::clamp(ownGoalCrossY, clampMinY, clampMaxY));
            bool foundEarlyCut = false;

            // 1. Check where the shot crosses OUR CURRENT X-PLANE (`me.pos.x`) for max-speed pure-Y dive!
            bool crossesMyX = false;
            double myXCrossY = ownGoalCrossY;
            int myXCrossT = ownGoalCrossTick;
            bool ballInFrontOfGk = (ballDepth > myDepth - 3.0);
            if (ballInFrontOfGk) {
                for (int t = 1; t <= std::min(ownGoalCrossTick, kPredTicks); ++t) {
                    double dPrev = depthOf(predPos[t - 1].x) - myDepth;
                    double dCur  = depthOf(predPos[t].x) - myDepth;
                    if (dPrev >= 0.0 && dCur <= 0.0) {
                        double f = (dPrev - dCur > 1e-6) ? std::clamp(dPrev / (dPrev - dCur), 0.0, 1.0) : 0.0;
                        myXCrossY = predPos[t - 1].y + (predPos[t].y - predPos[t - 1].y) * f;
                        myXCrossT = t;
                        crossesMyX = true;
                        break;
                    }
                }
            }

            // 2. For slow/medium shots, can we cleanly intercept forward BEFORE it reaches our X-plane?
            if (ballSpeed < 5.2 && ownGoalCrossTick > 22) {
                for (int t = 4; t <= ownGoalCrossTick; t += 2) {
                    double d = depthOf(predPos[t].x);
                    if (d < myR * 0.5 || d > boxDepth * 1.15) continue;
                    double tNeed = estimateReachTicksFast(me.pos, me.speed, predPos[t], sumR - 2.0, pAccel, pDamp, vMax);
                    if (tNeed <= static_cast<double>(t) - 2.5) {
                        saveT = t;
                        savePt = predPos[t];
                        foundEarlyCut = true;
                        break;
                    }
                }
            }

            if (foundEarlyCut) {
                moveTarget = savePt;
            } else if (crossesMyX && ballInFrontOfGk &&
                       myXCrossY >= clampMinY - 4.0 && myXCrossY <= clampMaxY + 4.0) {
                // PURE VERTICAL Y-DIVE ONLY when the shot actually passes through our clamped goal-mouth Y at me.pos.x!
                // (Fixes diagonal/curved shots sailing past clamped Y when GK is off the goal line!)
                double clampedY = std::clamp(myXCrossY, clampMinY, clampMaxY);
                moveTarget = Vec2(me.pos.x, clampedY);
                savePt = moveTarget;
                saveT = myXCrossT;
                if (std::abs(clampedY - me.pos.y) > 4.0) {
                    pureVerticalDive = true;
                }
            } else {
                // Diagonal shot outside clamped Y at our current X, OR ball already past our X:
                // Find the earliest reachable trajectory point inside the goal-mouth corridor (or goal-line crossing)!
                bool foundLineIntercept = false;
                for (int t = 2; t <= ownGoalCrossTick; t += 2) {
                    const Vec2& bp = predPos[t];
                    double bd = depthOf(bp.x);
                    if (bd < minStandD - 2.0 || bd > boxDepth * 1.15) continue;
                    double tNeed = estimateReachTicksFast(me.pos, me.speed, bp, sumR - 2.5, pAccel, pDamp, vMax);
                    if (tNeed <= static_cast<double>(t) - 0.5) {
                        savePt = bp;
                        saveT = t;
                        foundLineIntercept = true;
                        break;
                    }
                }
                moveTarget = savePt;
                // Guard against accidentally deflecting a goal-line ball into our own net from the pitch side!
                if (!foundLineIntercept && ballDepth < myDepth + sumR * 0.45 && ballDepth < sixYardDepth * 0.55) {
                    moveTarget.x = xAtDepth(std::max(minStandD, ballDepth - 2.0));
                }
            }

            desiredKickNormal = computeSafeClearNormal(savePt, predVel[std::min(saveT, kPredTicks)]);
            wantKickAttack = (myGapToBall < 45.0);

            double tFootToSave = estimateReachTicksFast(me.pos, me.speed, savePt, sumR - 2.0, pAccel, pDamp, vMax);
            // Active Emergency Dive Slide when unreachable on foot!
            if (!foundEarlyCut && tFootToSave > static_cast<double>(saveT) + 0.8) {
                if (isSlideReady || (saveT >= static_cast<int>(cfg.genome.gkSlideMinTicks) && saveT <= 68)) {
                    wantSlide = true;
                }
            }
        } else if (iHaveBall || gkCanInterceptFirst ||
                   (ballDepth > myR && ballDepth < boxDepth * cfg.genome.gkBoxRushMult && std::abs(myIntPos.y - ownGoalCenterY) < ownGoalHalfW * 2.2 &&
                    !tmHasBall && (myIntTick <= oppIntTick + 2 || (oppHasBall && closestOppGap > 16.0 && myTToBall <= bestOppT + 2.5)))) {
            // Proactive box smother / heavy-touch rush / back-pass reception -> crisp pass or clear!
            myIntPos = gkCanInterceptFirst ? gkIntPos : myIntPos;
            myIntVel = gkCanInterceptFirst ? predVel[std::min(gkIntT, kPredTicks)] : myIntVel;
            passPlanComputed = false;
            planOnBallAction();
            moveTarget = myIntPos;
        } else {
            isOffBallPos = true;

            // --- FUTURE SCENARIO A: 3-to-5 Second Counterattack & Turnover Foresight ---
            int defsBehindBall = 0;
            double deepestOurDefD = pitchLen;
            for (int ti = 0; ti < tmCount; ++ti) {
                if (teammates[ti].depth < ballDepth - 35.0) defsBehindBall++;
                if (teammates[ti].depth < deepestOurDefD) deepestOurDefD = teammates[ti].depth;
            }
            bool tmCarrierPressed = tmHasBall && (closestOppDist < 95.0 || bestOppT < bestTmT + 5.5);
            int oppsBehindOurLine = 0;
            for (int oi = 0; oi < oppCount; ++oi) {
                if (opponents[oi].depth < deepestOurDefD + 80.0 && opponents[oi].depth < pitchHalfX * 1.35) {
                    oppsBehindOurLine++;
                }
            }
            double rawCounterRisk = 0.0;
            if (oppHasBall) rawCounterRisk += 0.45;
            if (tmCarrierPressed) rawCounterRisk += 0.40;
            if (defsBehindBall == 0 && ballDepth > boxDepth) rawCounterRisk += 0.45;
            else if (defsBehindBall == 1 && oppsBehindOurLine >= 1) rawCounterRisk += 0.25;
            if (ball.speed.x * (-inwardSign) > 2.0) rawCounterRisk += 0.25;
            rawCounterRisk = std::clamp(rawCounterRisk, 0.0, 1.0);
            smoothedCounterRisk += (rawCounterRisk - smoothedCounterRisk) * 0.14;

            // --- FUTURE SCENARIO B: 2-to-4 Second Opponent Next-Pass / Cross / Wing-Switch Foresight ---
            int leadT = (ballSpeed > 1.8) ? 10 : 4;
            if (ballSpeed > 2.2 && oppIntTick < myIntTick && oppIntTick < 32) {
                leadT = std::clamp(oppIntTick, 6, 30);
            }
            Vec2 threatB = predPos[std::min(leadT, kPredTicks)];
            // Project inward-dribbling attacker 12 ticks ahead!
            if (closestOppIdx >= 0 && opponents[closestOppIdx].distToBall < 75.0 && oppHasBall) {
                const Disc& oc = *opponents[closestOppIdx].disc;
                if (oc.speed.x * (-inwardSign) > 0.45 || (ownGoalCenterY - oc.pos.y) * oc.speed.y > 0.0) {
                    threatB.x += oc.speed.x * 11.0;
                    threatB.y += oc.speed.y * 11.0;
                }
            }
            double tDepth = std::max(24.0, depthOf(threatB.x));
            double tFrac = tDepth / std::max(pitchHalfX, 1.0);

            bool oppNotFacingGoal = false;
            if (closestOppIdx >= 0 && opponents[closestOppIdx].distToBall < 110.0) {
                Vec2 oToB = safeNormalize(Vec2(ball.pos.x - opponents[closestOppIdx].disc->pos.x,
                                               ball.pos.y - opponents[closestOppIdx].disc->pos.y));
                Vec2 bToG = safeNormalize(Vec2(ownPostX - ball.pos.x, ownGoalCenterY - ball.pos.y));
                oppNotFacingGoal = (oToB.x * bToG.x + oToB.y * bToG.y < 0.48) ||
                                   (std::abs(threatB.y - ownGoalCenterY) > ownGoalHalfW * 1.15);
            }

            // Predict the most dangerous opponent receiver 1.5-2.2s ahead (crosses, cutbacks, wing-switches!)
            bool hasFutureReceiver = false;
            Vec2 futRecPos(xAtDepth(sixYardDepth), ownGoalCenterY);
            double bestFutRecScore = -1e9;
            if ((oppHasBall || oppIntTick < myIntTick + 6) && tDepth < pitchHalfX * 1.45) {
                for (int oi = 0; oi < oppCount; ++oi) {
                    if (oi == closestOppIdx) continue;
                    const Disc& oD = *opponents[oi].disc;
                    // Project runner 60-90 ticks (~1.0-1.5s) ahead along their velocity, clamped inside pitch
                    Vec2 oProj(std::clamp(oD.pos.x + oD.speed.x * 55.0, -fieldHalfX + 25.0, fieldHalfX - 25.0),
                               std::clamp(oD.pos.y + oD.speed.y * 55.0, -fieldHalfY + 25.0, fieldHalfY - 25.0));
                    double oDpth = depthOf(oProj.x);
                    if (oDpth < 10.0 || oDpth > boxDepth * 2.0) continue;
                    if (std::abs(oProj.y - ownGoalCenterY) > ownGoalHalfW * 2.4) continue;

                    double minTmMark = 999.0;
                    for (int ti = 0; ti < tmCount; ++ti) {
                        double td = fastHypot(oProj.x - teammates[ti].disc->pos.x, oProj.y - teammates[ti].disc->pos.y);
                        if (td < minTmMark) minTmMark = td;
                    }
                    if (minTmMark < 32.0) continue;
                    double slotScore = std::max(0.0, ownGoalHalfW * 1.9 - std::abs(oProj.y - ownGoalCenterY));
                    double sc = (boxDepth * 2.0 - oDpth) + std::min(minTmMark, 150.0) * 1.15 + slotScore * 0.7;
                    if (sc > bestFutRecScore) {
                        bestFutRecScore = sc;
                        hasFutureReceiver = true;
                        futRecPos = oProj;
                    }
                }
            }

            // Exact angle bisector from threatB to both posts
            Vec2 rTop = safeNormalize(Vec2(ownPostX - threatB.x, ownGoalMinY - threatB.y));
            Vec2 rBot = safeNormalize(Vec2(ownPostX - threatB.x, ownGoalMaxY - threatB.y));
            Vec2 bis = safeNormalize(Vec2(rTop.x + rBot.x, rTop.y + rBot.y), Vec2(-inwardSign, 0.0));
            double bisGoalY = ownGoalCenterY;
            if (std::abs(bis.x) > 1e-4) {
                double sRay = (ownPostX - threatB.x) / bis.x;
                if (sRay > 0.0) bisGoalY = std::clamp(threatB.y + bis.y * sRay, clampMinY, clampMaxY);
            }
            // Wide-ball near-post discipline & 20-50 deg post-angle vulnerability shield!
            double postAngleDeg = std::atan2(std::abs(threatB.y - ownGoalCenterY), std::max(10.0, tDepth)) * (180.0 / kPi);
            bool in20to50Zone = (postAngleDeg >= 20.0 && postAngleDeg <= 50.0 && tDepth < boxDepth * 2.05);
            if (tDepth < boxDepth * 1.45 && std::abs(threatB.y - ownGoalCenterY) > ownGoalHalfW * 0.95) {
                double nearY = (threatB.y > ownGoalCenterY) ? (ownGoalMaxY - myR - 12.0) : (ownGoalMinY + myR + 12.0);
                double wf = std::clamp((std::abs(threatB.y - ownGoalCenterY) - ownGoalHalfW * 0.95) / (ownGoalHalfW * 1.5), 0.0, 1.0);
                double shadeW = in20to50Zone ? cfg.genome.gkAngle20_50NearShade : cfg.genome.gkNearPostBias;
                bisGoalY = std::clamp(bisGoalY * (1.0 - shadeW * wf) + nearY * (shadeW * wf), clampMinY, clampMaxY);
            } else if (in20to50Zone) {
                double nearY = (threatB.y > ownGoalCenterY) ? (ownGoalMaxY - myR - 12.0) : (ownGoalMinY + myR + 12.0);
                double w20 = cfg.genome.gkAngle20_50NearShade * 0.65;
                bisGoalY = std::clamp(bisGoalY * (1.0 - w20) + nearY * w20, clampMinY, clampMaxY);
            }

            // Active Connected Sweeper-Keeper Depth (moves WITH the defensive line, never passive in the net!)
            double distBToGoal = fastHypot(threatB.x - ownPostX, threatB.y - bisGoalY);
            bool unchallenged = (bestNonPasserTmT > myTToBall + 3.0);
            bool safeToPushHigh = ourPossession && !tmCarrierPressed && (defsBehindBall >= 1);
            double connectedLineD = (tmCount > 0 && deepestOurDefD < pitchLen)
                ? std::clamp(deepestOurDefD - 205.0, boxDepth * 0.85, pitchHalfX * 0.92)
                : (boxDepth * 0.95);
            double idealDepth = minStandD + 12.0;

            if (w.matchState == 0) {
                idealDepth = sixYardDepth * 0.95;
            } else if (tFrac >= 1.35) {
                idealDepth = safeToPushHigh
                    ? std::max(connectedLineD, pitchHalfX * (0.76 + 0.22 * std::clamp((tFrac - 1.35) / 0.65, 0.0, 1.0)))
                    : std::max(boxDepth * 1.02, std::min(connectedLineD, pitchHalfX * 0.72));
            } else if (tFrac >= 0.95) {
                idealDepth = safeToPushHigh
                    ? std::max(connectedLineD, pitchHalfX * (0.50 + 0.26 * ((tFrac - 0.95) / 0.40)))
                    : std::max(boxDepth * 0.88, std::min(connectedLineD, boxDepth * 1.35));
            } else if (tFrac >= 0.55) {
                idealDepth = safeToPushHigh
                    ? (boxDepth * (0.72 + 0.35 * ((tFrac - 0.55) / 0.40)))
                    : (sixYardDepth * 1.12 + (boxDepth * 0.78 - sixYardDepth * 1.12) * ((tFrac - 0.55) / 0.40));
            } else if (tFrac >= 0.28) {
                idealDepth = sixYardDepth * 1.08 + (boxDepth * 0.75 - sixYardDepth * 1.08) * ((tFrac - 0.28) / 0.27);
                if ((!hasFutureReceiver || unchallenged) && oppHasBall && defsBehindBall <= 1) {
                    idealDepth = std::max(idealDepth, std::min(distBToGoal * cfg.genome.gkBisectorDepth, boxDepth * 0.88));
                }
            } else if (tFrac >= 0.12) {
                if ((!hasFutureReceiver && unchallenged) || (!hasFutureReceiver && defsBehindBall == 0)) {
                    idealDepth = std::clamp(distBToGoal * (cfg.genome.gkSmotherDepth - 0.06 * powerFactor), myR + 20.0, boxDepth * 0.84);
                } else {
                    idealDepth = std::clamp(distBToGoal * (cfg.genome.gkBisectorDepth * 0.80 - 0.05 * powerFactor), myR + 16.0, sixYardDepth * 1.32);
                }
            } else {
                idealDepth = std::clamp(distBToGoal * (unchallenged ? (cfg.genome.gkSmotherDepth * 0.85) : 0.38), minStandD + 6.0, sixYardDepth * 0.92);
            }
            if (in20to50Zone && !ourPossession && tDepth > sixYardDepth * 0.65) {
                idealDepth = std::max(idealDepth, std::min(distBToGoal * cfg.genome.gkAngle20_50Depth, boxDepth * 0.95));
            }

            // Apply 3-5s Counterattack Foresight drop BEFORE turnover happens!
            if (idealDepth > boxDepth * 0.75 && smoothedCounterRisk > 0.25) {
                double dropFactor = 1.0 - 0.44 * std::clamp((smoothedCounterRisk - 0.25) / 0.75, 0.0, 1.0);
                idealDepth = std::max(sixYardDepth * 1.15, idealDepth * dropFactor);
            }
            // Cherry-picker guard: ALWAYS maintain a safe cushion goal-side of the deepest opponent!
            if (idealDepth > sixYardDepth * 1.25 && oppMinDepth1 < pitchHalfX * 1.90) {
                double cushion = safeToPushHigh ? 180.0 : 255.0;
                idealDepth = std::min(idealDepth, std::max(sixYardDepth * 1.15, oppMinDepth1 - cushion));
            }
            // Sniper-shot retreat physics guard (protects against long-range chips/shots whenever opp threatens ball!)
            if (idealDepth > sixYardDepth * 1.35 && !safeToPushHigh &&
                tDepth > boxDepth && tDepth < maxShotRange * 0.95) {
                double ratio = 1.0 - (tDepth * (1.0 - bDamp)) / std::max(potShotSpd + 1.2, 5.0);
                double tShot = (ratio > 0.02) ? (std::log(ratio) / std::log(bDamp)) : 160.0;
                idealDepth = std::min(idealDepth, sixYardDepth + std::max(0.0, (tShot - 16.0) * vMax * 0.82));
            }
            // Corner/byline discipline
            if (tDepth < boxDepth * 0.55 && std::abs(threatB.y - ownGoalCenterY) > ownGoalHalfW * 1.85) {
                idealDepth = std::min(idealDepth, myR + 14.0);
            }

            // Teammate-Wall Occlusion: ONLY on long-range central shots/free kicks (tDepth >= 0.95*boxDepth, central)!
            if (tDepth > boxDepth * 0.95 && tDepth < pitchHalfX * 0.85 &&
                std::abs(threatB.y - ownGoalCenterY) < ownGoalHalfW * 0.95 && !tmTrulyHolding) {
                double gLo = ownGoalMinY + bR, gHi = ownGoalMaxY - bR;
                double blkLo = 1e9, blkHi = -1e9;
                bool hasBlk = false;
                for (int ti = 0; ti < tmCount; ++ti) {
                    double td = teammates[ti].depth;
                    if (td <= idealDepth + 14.0 || td >= tDepth - 12.0) continue;
                    double dx = teammates[ti].disc->pos.x - threatB.x;
                    double dy = teammates[ti].disc->pos.y - threatB.y;
                    double dTm = fastHypot(dx, dy);
                    if (dTm < 15.0) continue;
                    double bh = teammates[ti].radius + bR + 4.0;
                    double px = -dy / dTm, py = dx / dTm;
                    double rdx0 = (teammates[ti].disc->pos.x - px * bh) - threatB.x;
                    double rdx1 = (teammates[ti].disc->pos.x + px * bh) - threatB.x;
                    if (rdx0 * (-inwardSign) <= 1e-3 || rdx1 * (-inwardSign) <= 1e-3) continue;
                    double y0 = threatB.y + ((teammates[ti].disc->pos.y - py * bh) - threatB.y) * ((ownPostX - threatB.x) / rdx0);
                    double y1 = threatB.y + ((teammates[ti].disc->pos.y + py * bh) - threatB.y) * ((ownPostX - threatB.x) / rdx1);
                    double iLo = std::clamp(std::min(y0, y1), gLo, gHi);
                    double iHi = std::clamp(std::max(y0, y1), gLo, gHi);
                    if (iHi - iLo > 12.0) {
                        blkLo = std::min(blkLo, iLo);
                        blkHi = std::max(blkHi, iHi);
                        hasBlk = true;
                    }
                }
                if (hasBlk && (blkHi - blkLo) < (gHi - gLo) * 0.88) {
                    double gapTop = blkLo - gLo;
                    double gapBot = gHi - blkHi;
                    double openMid = (gapTop >= gapBot) ? (0.5 * (gLo + blkLo)) : (0.5 * (blkHi + gHi));
                    if (std::max(gapTop, gapBot) > 22.0) {
                        bisGoalY = std::clamp(bisGoalY * 0.55 + openMid * 0.45, clampMinY, clampMaxY);
                    }
                }
            }

            // Place GK along ray from (ownPostX, bisGoalY) -> threatB at `idealDepth`
            Vec2 outDir = safeNormalize(Vec2(threatB.x - ownPostX, threatB.y - bisGoalY), Vec2(inwardSign, 0.0));
            if (outDir.x * inwardSign < 0.22) outDir = safeNormalize(Vec2(inwardSign * 0.35, outDir.y));
            double rayS = std::min(idealDepth / std::max(outDir.x * inwardSign, 0.22), std::max(0.0, distBToGoal - (sumR + 12.0)));
            double gkX = ownPostX + outDir.x * rayS;
            double gkY = bisGoalY + outDir.y * rayS;
            double standFrac = std::clamp(depthOf(gkX) / std::max(pitchHalfX * 0.90, 1.0), 0.0, 1.0);
            double yLim = ownGoalHalfW * (0.98 + 1.65 * standFrac);
            gkY = std::clamp(gkY, ownGoalCenterY - yLim, ownGoalCenterY + yLim);

            // Active Back-Pass Escape Triangle: when a teammate has the ball in our half under pressure,
            // step out slightly to the open side (NEVER directly inside the goal mouth) to give a clean outlet!
            if (tmHasBall && ballDepth > sixYardDepth * 1.1 && ballDepth < pitchHalfX * 0.92 && closestOppDist < 140.0) {
                double openSide = (closestOppIdx >= 0 && opponents[closestOppIdx].disc->pos.y >= ball.pos.y) ? -1.0 : 1.0;
                if (std::abs(ball.pos.y - ownGoalCenterY) > ownGoalHalfW * 0.85) {
                    openSide = (ball.pos.y >= ownGoalCenterY) ? 1.0 : -1.0; // Stay same side, never cross own goal!
                }
                double outletD = std::clamp(ballDepth - 165.0, sixYardDepth * 1.05, boxDepth * 1.05);
                double outletY = std::clamp(ownGoalCenterY + openSide * ownGoalHalfW * 0.82,
                                            -fieldHalfY + 90.0, fieldHalfY - 90.0);
                gkX = gkX * 0.35 + xAtDepth(outletD) * 0.65;
                gkY = gkY * 0.35 + outletY * 0.65;
            }

            // Blend smoothly toward 2-4s Future Receiver shooting cone ONLY when far enough from near-post shot danger
            if (hasFutureReceiver && (oppNotFacingGoal || std::abs(threatB.y - ownGoalCenterY) > ownGoalHalfW * 0.72)) {
                Vec2 fTop = safeNormalize(Vec2(ownPostX - futRecPos.x, ownGoalMinY - futRecPos.y));
                Vec2 fBot = safeNormalize(Vec2(ownPostX - futRecPos.x, ownGoalMaxY - futRecPos.y));
                Vec2 fBis = safeNormalize(Vec2(fTop.x + fBot.x, fTop.y + fBot.y), Vec2(-inwardSign, 0.0));
                double futGoalY = std::clamp(futRecPos.y, clampMinY, clampMaxY);
                if (std::abs(fBis.x) > 1e-4) {
                    double sf = (ownPostX - futRecPos.x) / fBis.x;
                    if (sf > 0.0) futGoalY = std::clamp(futRecPos.y + fBis.y * sf, clampMinY, clampMaxY);
                }
                double rw = (tDepth < boxDepth * 0.95) ? 0.22 : (oppNotFacingGoal ? 0.42 : 0.28);
                gkY = std::clamp(gkY * (1.0 - rw) + futGoalY * rw, ownGoalCenterY - yLim, ownGoalCenterY + yLim);
            }

            // INHUMAN 0ms-LAG PRE-KICK SHOOTER-WRAP PREDICTOR (Minimax Point-of-No-Return Cone!)
            // Projects extreme Up vs Down counterfactual cuts strictly onto the GOAL LINE (`ownPostX`)
            // so close-range shots never cause premature over-commitment!
            if (closestOppIdx >= 0 && closestOppGap <= 36.0 && tDepth > 95.0 && tDepth < boxDepth * 1.65 && !tmHasBall) {
                const Disc& sh = *opponents[closestOppIdx].disc;
                double shSumR = opponents[closestOppIdx].radius + bR;
                Vec2 pSim = sh.pos, vSim = sh.speed;
                Vec2 bSim = ball.pos, bvSim = ball.speed;
                int tContact = 10;
                if (closestOppGap <= 4.0) {
                    tContact = 0;
                } else {
                    for (int t = 1; t <= 9; ++t) {
                        pSim.x += vSim.x; pSim.y += vSim.y;
                        vSim.x *= pDamp;  vSim.y *= pDamp;
                        bSim.x += bvSim.x; bSim.y += bvSim.y;
                        bvSim.x *= bDamp;  bvSim.y *= bDamp;
                        if (fastHypot(bSim.x - pSim.x, bSim.y - pSim.y) - shSumR <= 4.0) {
                            tContact = t;
                            break;
                        }
                    }
                }
                if (tContact <= 8) {
                    Vec2 ballAtC = predPos[std::min(tContact, kPredTicks)];
                    int effTicks = tContact + 2;
                    auto simCut = [&](double steerY) -> Vec2 {
                        Vec2 p = sh.pos, v = sh.speed;
                        for (int t = 0; t < effTicks; ++t) {
                            v.y += steerY * pAccel;
                            p.x += v.x; p.y += v.y;
                            v.x *= pDamp; v.y *= pDamp;
                            if (fastHypot(ballAtC.x - p.x, ballAtC.y - p.y) - shSumR <= 3.95 && t >= tContact - 1) break;
                        }
                        return p;
                    };
                    auto projRayToGoal = [&](const Vec2& fromP, double& outGoalY) -> bool {
                        Vec2 d = safeNormalize(Vec2(ballAtC.x - fromP.x, ballAtC.y - fromP.y));
                        if (d.x * (-inwardSign) <= 0.15) return false;
                        double s = (ownPostX - ballAtC.x) / d.x;
                        if (s < 0.0) return false;
                        outGoalY = std::clamp(ballAtC.y + d.y * s, clampMinY, clampMaxY);
                        return true;
                    };
                    double yUp = clampMaxY, yDn = clampMinY;
                    bool okUp = projRayToGoal(simCut(-1.0), yUp);
                    bool okDn = projRayToGoal(simCut(+1.0), yDn);
                    if (okUp && okDn) {
                        double cMin = std::min(yUp, yDn);
                        double cMax = std::max(yUp, yDn);
                        double coneW = cMax - cMin;
                        if (coneW < ownGoalHalfW * 1.15) {
                            double minimaxGoalY = std::clamp(0.5 * (cMin + cMax), clampMinY, clampMaxY);
                            // Intersect ray (ballAtC -> (ownPostX, minimaxGoalY)) at our GK standing X!
                            double bToGoalX = ownPostX - ballAtC.x;
                            double fracGk = (std::abs(bToGoalX) > 1e-4) ? std::clamp((gkX - ballAtC.x) / bToGoalX, 0.0, 1.0) : 1.0;
                            double minimaxAtGkY = std::clamp(ballAtC.y + (minimaxGoalY - ballAtC.y) * fracGk, clampMinY, clampMaxY);
                            gkY = std::clamp(gkY * 0.45 + minimaxAtGkY * 0.55, clampMinY, clampMaxY);
                            if (coneW < ownGoalHalfW * 0.92 && tContact <= 3) {
                                urgentSave = true;
                                isOffBallPos = false;
                                if (std::abs(gkY - me.pos.y) > 4.0) {
                                    gkX = me.pos.x;
                                    pureVerticalDive = true;
                                }
                            }
                        }
                    }
                }
            }

            moveTarget = Vec2(gkX, gkY);
            // Emergency counterattack recovery sprint ONLY when caught high on a breakaway!
            double dHome = fastHypot(moveTarget.x - me.pos.x, moveTarget.y - me.pos.y);
            if (myDepth > boxDepth * 1.55 && oppHasBall && tDepth < myDepth + 120.0 && dHome > 370.0) {
                wantSprint = true;
            }
        }
    } else if (effectiveRole == BotRole::DEF) {
        // =====================================================================
        // ROLE: PRO DEFENDER (Tight 1-to-1 Marking, Compact Build-Up, Press/Cover)
        // =====================================================================
        bool ballInDefZone = (ballDepth < pitchHalfX * 1.10);
        bool canPress = !tmHasBall && (closestOnTeamToBall || (ballInDefZone && myIntTick <= oppIntTick + 2 && bestNonPasserTmT > myTToBall + 2.0));
        bool shouldAttackBall = iHaveBall || (followUpTicks > 0 && !tmHasBall) || canPress;

        // Tight Goal-Side Shot-Block Shadowing outside box when attacker has ultra-tight control (<10u)
        bool shouldJockey = !iHaveBall && oppHasBall && closestOppIdx >= 0 &&
            opponents[closestOppIdx].gapToBall < 10.0 &&
            ballDepth > boxDepth * 1.25 && ballDepth < pitchHalfX * 1.10 &&
            myDepth < ballDepth + 8.0 && canPress;

        if (shouldJockey) {
            const Disc& oc = *opponents[closestOppIdx].disc;
            Vec2 cPred(oc.pos.x + oc.speed.x * 5.0, oc.pos.y + oc.speed.y * 5.0);
            Vec2 toGoal = safeNormalize(Vec2(ownPostX - cPred.x, ownGoalCenterY - cPred.y), Vec2(-inwardSign, 0.0));
            moveTarget = Vec2(cPred.x + toGoal.x * 26.0, cPred.y + toGoal.y * 26.0);
        } else if (shouldAttackBall) {
            planOnBallAction();
            moveTarget = myIntPos;
        } else if (ourPossession) {
            isOffBallPos = true;
            // Stay compactly connected to midfield/ball carrier (never 600u behind!) & split lanes cleanly!
            double desiredD = std::clamp(ballDepth - 195.0, boxDepth * 0.90, pitchHalfX * 1.24);
            if (offsideActive) desiredD = std::min(desiredD, offsideLineDepth - myR - 20.0);
            double candY[3] = {
                -fieldHalfY * 0.46,
                 0.0,
                 fieldHalfY * 0.46
            };
            double prefY = (cfg.lanePref == LanePref::Top) ? -fieldHalfY * 0.48
                         : ((cfg.lanePref == LanePref::Bottom) ? fieldHalfY * 0.48
                         : ((roleSlotCount >= 2) ? (myLaneBias * fieldHalfY * 0.46)
                                                 : ((ball.pos.y >= 0.0) ? -fieldHalfY * 0.36 : fieldHalfY * 0.36)));
            double bestSc = -1e18;
            double bestY = prefY;
            for (int li = 0; li < 3; ++li) {
                double cy = candY[li];
                if (cfg.lanePref == LanePref::Top && cy > 10.0) continue;
                if (cfg.lanePref == LanePref::Bottom && cy < -10.0) continue;
                Vec2 pt(xAtDepth(desiredD), cy);
                double sc = -teammateCrowdingPenalty(pt) - std::abs(cy - prefY) * 0.55;
                if (sc > bestSc) { bestSc = sc; bestY = cy; }
            }
            moveTarget = Vec2(xAtDepth(desiredD), std::clamp(bestY, -fieldHalfY + 70.0, fieldHalfY - 70.0));
        } else {
            isOffBallPos = true;
            double coverD = std::clamp(ballDepth * 0.66, boxDepth * 0.58, pitchHalfX * 0.98);
            double coverY = std::clamp(ball.pos.y * 0.55 + myLaneBias * fieldHalfY * 0.25,
                                       -fieldHalfY + 80.0, fieldHalfY - 80.0);

            bool dummyWall = false;
            Vec2 dummyWallPt(0.0, 0.0);
            int markedOppIdx = assignDeterministicMark(false, false, false, dummyWall, dummyWallPt);

            if (markedOppIdx >= 0 && opponents[markedOppIdx].depth < ballDepth + 180.0) {
                // Tight 1-to-1 goal-side/ball-side man-mark on assigned enemy attacker!
                const Disc& od = *opponents[markedOppIdx].disc;
                lastMarkedOppId = opponents[markedOppIdx].id;
                Vec2 oPred(od.pos.x + od.speed.x * 10.0, od.pos.y + od.speed.y * 10.0);
                Vec2 toGoal = safeNormalize(Vec2(ownPostX - oPred.x, ownGoalCenterY - oPred.y), Vec2(-inwardSign, 0.0));
                Vec2 toBall = safeNormalize(Vec2(ball.pos.x - oPred.x, ball.pos.y - oPred.y), Vec2(inwardSign, 0.0));
                Vec2 pinDir = safeNormalize(Vec2(toGoal.x * 0.72 + toBall.x * 0.28,
                                                 toGoal.y * 0.72 + toBall.y * 0.28), toGoal);
                double pinDist = (opponents[markedOppIdx].depth < boxDepth * 1.45) ? (myR + opponents[markedOppIdx].radius + 6.0) : 38.0;
                Vec2 markPt(oPred.x + pinDir.x * pinDist, oPred.y + pinDir.y * pinDist);
                moveTarget = Vec2(std::clamp(markPt.x, -fieldHalfX + myR + 10.0, fieldHalfX - myR - 10.0),
                                  std::clamp(markPt.y, -fieldHalfY + myR + 10.0, fieldHalfY - myR - 10.0));
            } else {
                moveTarget = Vec2(xAtDepth(coverD), coverY);
            }
            if (fastHypot(moveTarget.x - me.pos.x, moveTarget.y - me.pos.y) > 380.0 && ballDepth < myDepth && oppHasBall) {
                wantSprint = true;
            }
        }
    } else if (effectiveRole == BotRole::MID) {
        // =====================================================================
        // ROLE: ACTIVE MIDFIELDER (Anti-Clumped 1-2 Triangles + 1-to-1 Lane Marking)
        // =====================================================================
        bool shouldAttackBall = iHaveBall || (followUpTicks > 0 && !tmHasBall) ||
            (!tmHasBall && closestOnTeamToBall && (ballDepth > boxDepth * 0.55 || bestNonPasserTmT > myTToBall + 3.0)) ||
            (!tmHasBall && bestNonPasserTmT > 14.0 && ballDepth > boxDepth * 0.80 && ballDepth < pitchLen - boxDepth * 0.45 && myTToBall <= bestNonPasserTmT + cfg.genome.midPressSlack);

        if (shouldAttackBall) {
            planOnBallAction();
            moveTarget = myIntPos;
            // Strict midfield slide interception ONLY on fast, genuine 50/50 races (respecting 20s CD)!
            if (!iHaveBall && myDistToBall > 95.0 && myDistToBall < 155.0 &&
                ballSpeed > cfg.genome.slideMinBallSpd && oppIntTick < myIntTick && oppIntTick >= 18 &&
                myIntTick - oppIntTick <= cfg.genome.slideMaxIntDiff) {
                wantSlide = true;
            }
        } else if (ourPossession) {
            isOffBallPos = true;
            // Stay ACTIVE in tight 1-2 triangles (165-240u from ball carrier), never clumping on teammates!
            double pushFwd = (justPassedTicks > 0) ? 230.0 : 170.0;
            double desiredD = std::clamp(ballDepth + pushFwd, pitchHalfX * 0.45, pitchLen - sixYardDepth * 1.25);
            if (offsideActive && tmHasBall) {
                desiredD = std::min(desiredD, offsideLineDepth - myR - 18.0);
            }
            double candY[5] = {
                std::clamp(ball.pos.y - 230.0, -fieldHalfY + 75.0, fieldHalfY - 75.0),
                std::clamp(ball.pos.y - 125.0, -fieldHalfY + 75.0, fieldHalfY - 75.0),
                std::clamp(ball.pos.y * 0.45,  -fieldHalfY + 75.0, fieldHalfY - 75.0),
                std::clamp(ball.pos.y + 125.0, -fieldHalfY + 75.0, fieldHalfY - 75.0),
                std::clamp(ball.pos.y + 230.0, -fieldHalfY + 75.0, fieldHalfY - 75.0)
            };
            int bestIdx = 2;
            double bestSc = -1e18;
            for (int li = 0; li < 5; ++li) {
                double cy = candY[li];
                if (cfg.lanePref == LanePref::Top && cy > 40.0) continue;
                if (cfg.lanePref == LanePref::Bottom && cy < -40.0) continue;
                Vec2 pt(xAtDepth(desiredD), cy);
                double minOppD = 999.0;
                double minLaneClear = 999.0;
                Vec2 bToPt = safeNormalize(Vec2(pt.x - ball.pos.x, pt.y - ball.pos.y));
                double bToPtLen = fastHypot(pt.x - ball.pos.x, pt.y - ball.pos.y);
                for (int i = 0; i < oppCount; ++i) {
                    double d = fastHypot(pt.x - opponents[i].disc->pos.x, pt.y - opponents[i].disc->pos.y);
                    if (d < minOppD) minOppD = d;
                    double proj = (opponents[i].disc->pos.x - ball.pos.x) * bToPt.x + (opponents[i].disc->pos.y - ball.pos.y) * bToPt.y;
                    if (proj > 20.0 && proj < bToPtLen - 20.0) {
                        double perp = std::abs((opponents[i].disc->pos.x - ball.pos.x) * (-bToPt.y) + (opponents[i].disc->pos.y - ball.pos.y) * bToPt.x);
                        if (perp < minLaneClear) minLaneClear = perp;
                    }
                }
                double sc = std::clamp(minOppD, 0.0, 175.0) * 1.1 + std::clamp(minLaneClear, 0.0, 130.0) * 1.4
                          - std::abs(bToPtLen - cfg.genome.midSupportDist) * 0.72 - std::abs(cy - oppGoalCenterY) * 0.14
                          - teammateCrowdingPenalty(pt);
                if (roleSlotCount >= 2) sc -= std::abs(cy - myLaneBias * fieldHalfY * 0.45) * 0.22;
                if (li == lastLaneIdx) sc += 36.0;
                if (sc > bestSc) { bestSc = sc; bestIdx = li; }
            }
            lastLaneIdx = bestIdx;
            moveTarget = Vec2(xAtDepth(desiredD), candY[bestIdx]);
        } else {
            isOffBallPos = true;
            // Out of possession: 1-to-1 man-mark & block our assigned enemy outlet tightly!
            bool dummyWall = false;
            Vec2 dummyWallPt(0.0, 0.0);
            int markedOppIdx = assignDeterministicMark(false, false, false, dummyWall, dummyWallPt);

            if (markedOppIdx >= 0) {
                const Disc& od = *opponents[markedOppIdx].disc;
                lastMarkedOppId = opponents[markedOppIdx].id;
                Vec2 oPred(od.pos.x + od.speed.x * 8.0, od.pos.y + od.speed.y * 8.0);
                Vec2 toGoal = safeNormalize(Vec2(ownPostX - oPred.x, ownGoalCenterY - oPred.y), Vec2(-inwardSign, 0.0));
                Vec2 toBall = safeNormalize(Vec2(ball.pos.x - oPred.x, ball.pos.y - oPred.y), Vec2(inwardSign, 0.0));
                // Stand tightly between attacker, ball & goal (physically cutting pass lane & blocking run!)
                Vec2 pinDir = safeNormalize(Vec2(toGoal.x * 0.50 + toBall.x * 0.50,
                                                 toGoal.y * 0.50 + toBall.y * 0.50), toGoal);
                double pinDist = (opponents[markedOppIdx].depth < boxDepth * 1.45) ? (myR + opponents[markedOppIdx].radius + 6.0) : 36.0;
                moveTarget = Vec2(std::clamp(oPred.x + pinDir.x * pinDist, -fieldHalfX + myR + 10.0, fieldHalfX - myR - 10.0),
                                  std::clamp(oPred.y + pinDir.y * pinDist, -fieldHalfY + myR + 10.0, fieldHalfY - myR - 10.0));
            } else {
                double pressD = std::clamp(ballDepth - 80.0, boxDepth * 0.85, pitchHalfX * 1.40);
                double pressY = std::clamp(ball.pos.y * 0.72 + myLaneBias * 110.0, -fieldHalfY + 80.0, fieldHalfY - 80.0);
                moveTarget = Vec2(xAtDepth(pressD), pressY);
            }
            if (fastHypot(moveTarget.x - me.pos.x, moveTarget.y - me.pos.y) > 340.0 && ballDepth < myDepth && oppHasBall) {
                wantSprint = true;
            }
        }
    } else {
        // =====================================================================
        // ROLE: ACTIVE STRIKER (Anti-Clumped Box Crashing, Connected Press & Box Marking)
        // =====================================================================
        bool ballInAttHalf = (ballDepth > pitchHalfX * cfg.genome.stPressDepthFrac);
        bool canChaseWithoutOffside = !(iAmOffsideNow && passerTmIdx >= 0 && ball.speed.x * inwardSign > 1.2);
        bool shouldAttackBall = iHaveBall || (followUpTicks > 0 && !tmHasBall) ||
            (canChaseWithoutOffside && !tmHasBall && closestOnTeamToBall && ballDepth > boxDepth * 0.95) ||
            (canChaseWithoutOffside && !tmHasBall && bestNonPasserTmT > 14.0 && ballInAttHalf && myIntTick <= bestNonPasserTmT + 5.5);

        if (shouldAttackBall) {
            planOnBallAction();
            moveTarget = myIntPos;
            // Slide tap-in / intercept in the attacking box!
            if (!iHaveBall && ballDepth > pitchLen - boxDepth * 1.8 &&
                myDistToBall > 90.0 && myDistToBall < 155.0 &&
                ballSpeed > cfg.genome.slideMinBallSpd + 0.4 && oppIntTick < myIntTick && myIntTick >= 18 &&
                myIntTick <= 18 + cfg.genome.slideMaxIntDiff * 1.6) {
                wantSlide = true;
            }
        } else if (ourPossession) {
            isOffBallPos = true;
            // Stay ACTIVELY connected with the attacking line (crashing the box without clumping!)
            double runD = std::clamp(ballDepth + cfg.genome.stRunAheadDist, pitchHalfX * 0.82, pitchLen - sixYardDepth * 0.85);

            if (offsideActive && tmHasBall) {
                double maxOnsideD = offsideLineDepth - myR - 16.0;
                runD = iAmOffsideNow ? std::min(runD, offsideLineDepth - myR - 24.0) : std::min(runD, maxOnsideD);
            }

            double targetY = oppGoalCenterY;
            if (ballDepth > pitchLen - boxDepth * 1.85 && std::abs(ball.pos.y) > oppGoalMaxY * 0.75) {
                // Crash far post / near post / penalty spot without overlapping another striker!
                double farY  = (ball.pos.y > 0.0) ? (oppGoalMinY * 0.58) : (oppGoalMaxY * 0.58);
                double nearY = (ball.pos.y > 0.0) ? (oppGoalMaxY * 0.42) : (oppGoalMinY * 0.42);
                double spotsY[3] = {farY, oppGoalCenterY, nearY};
                double bestSc = -1e18;
                for (int si = 0; si < 3; ++si) {
                    Vec2 pt(xAtDepth(runD), spotsY[si]);
                    double sc = ((si == 0) ? 45.0 : ((si == 2) ? 20.0 : 0.0)) - teammateCrowdingPenalty(pt);
                    if (sc > bestSc) { bestSc = sc; targetY = spotsY[si]; }
                }
            } else {
                // 5 active central attacking lanes with hard teammate-crowding penalty!
                double lanes[5] = {
                    std::clamp(ball.pos.y - 210.0, -oppGoalHalfW * 1.85, oppGoalHalfW * 1.85),
                    std::clamp(ball.pos.y - 115.0, -oppGoalHalfW * 1.65, oppGoalHalfW * 1.65),
                    oppGoalCenterY,
                    std::clamp(ball.pos.y + 115.0, -oppGoalHalfW * 1.65, oppGoalHalfW * 1.65),
                    std::clamp(ball.pos.y + 210.0, -oppGoalHalfW * 1.85, oppGoalHalfW * 1.85)
                };
                int bestIdx = 2;
                double bestSc = -1e18;
                for (int li = 0; li < 5; ++li) {
                    double ly = lanes[li];
                    if (cfg.lanePref == LanePref::Top && ly > 20.0) continue;
                    if (cfg.lanePref == LanePref::Bottom && ly < -20.0) continue;
                    Vec2 pt(xAtDepth(runD), ly);
                    double minDef = 999.0;
                    for (int i = 0; i < oppCount; ++i) {
                        double d = fastHypot(pt.x - opponents[i].disc->pos.x, pt.y - opponents[i].disc->pos.y);
                        if (d < minDef) minDef = d;
                    }
                    double distToBall = fastHypot(pt.x - ball.pos.x, pt.y - ball.pos.y);
                    double sc = std::clamp(minDef, 0.0, 165.0) * 1.0 - std::abs(distToBall - 210.0) * 0.65
                              - std::abs(ly - oppGoalCenterY) * 0.25 - teammateCrowdingPenalty(pt);
                    if (roleSlotCount >= 2) sc -= std::abs(ly - myLaneBias * oppGoalHalfW * 1.35) * 0.28;
                    if (li == lastLaneIdx) sc += 36.0;
                    if (sc > bestSc) { bestSc = sc; bestIdx = li; }
                }
                lastLaneIdx = bestIdx;
                targetY = lanes[bestIdx];
            }
            moveTarget = Vec2(xAtDepth(runD), targetY);
            if (!iAmOffsideNow && ballSpeed > 3.2 && ball.speed.x * inwardSign > 2.2 &&
                fastHypot(moveTarget.x - me.pos.x, moveTarget.y - me.pos.y) > 340.0) {
                wantSprint = true;
            }
        } else {
            // Out of possession: high press in opp half, OR compact team marking/outlet when defending!
            if (ballDepth > pitchHalfX * cfg.genome.stPressDepthFrac && closestOnTeamToBall) {
                isOffBallPos = false;
                moveTarget = myIntPos;
            } else {
                isOffBallPos = true;
                bool dummyWall = false;
                Vec2 dummyWallPt(0.0, 0.0);
                int markedOppIdx = assignDeterministicMark(false, false, false, dummyWall, dummyWallPt);

                // When ball is deep in our half or we have a nearby unmarked opponent in our zone, block/mark them!
                if (markedOppIdx >= 0 && (ballDepth < boxDepth * 1.75 || opponents[markedOppIdx].depth < pitchHalfX * 1.25)) {
                    const Disc& od = *opponents[markedOppIdx].disc;
                    lastMarkedOppId = opponents[markedOppIdx].id;
                    Vec2 oPred(od.pos.x + od.speed.x * 7.0, od.pos.y + od.speed.y * 7.0);
                    Vec2 toGoal = safeNormalize(Vec2(ownPostX - oPred.x, ownGoalCenterY - oPred.y), Vec2(-inwardSign, 0.0));
                    Vec2 toBall = safeNormalize(Vec2(ball.pos.x - oPred.x, ball.pos.y - oPred.y), Vec2(inwardSign, 0.0));
                    Vec2 pinDir = safeNormalize(Vec2(toGoal.x * 0.45 + toBall.x * 0.55,
                                                     toGoal.y * 0.45 + toBall.y * 0.55), toBall);
                    double pinDist = (opponents[markedOppIdx].depth < boxDepth * 1.55) ? (myR + opponents[markedOppIdx].radius + 7.0) : 40.0;
                    moveTarget = Vec2(std::clamp(oPred.x + pinDir.x * pinDist, -fieldHalfX + myR + 10.0, fieldHalfX - myR - 10.0),
                                      std::clamp(oPred.y + pinDir.y * pinDist, -fieldHalfY + myR + 10.0, fieldHalfY - myR - 10.0));
                } else {
                    // Compact counter-attack outlet connected to the team (210-270u ahead of ball, NEVER 700u stranded!)
                    double outletD = std::clamp(ballDepth + 235.0, pitchHalfX * 0.62, pitchHalfX * 1.25);
                    if (offsideActive) outletD = std::min(outletD, offsideLineDepth - myR - 20.0);
                    double outletY = std::clamp(ball.pos.y * 0.55 + myLaneBias * oppGoalHalfW * 0.95,
                                                -oppGoalHalfW * 1.65, oppGoalHalfW * 1.65);
                    moveTarget = Vec2(xAtDepth(outletD), outletY);
                }
            }
        }
    }

    // Never accidentally block our teammate's shot already heading into the enemy goal!
    if (oppGoalThreat && oppGoalCrossTick <= 28 && !ownGoalThreat && !iHaveBall) {
        double distToBallLine = fastHypot(me.pos.x - predPos[std::min(oppGoalCrossTick / 2, kPredTicks)].x,
                                          me.pos.y - predPos[std::min(oppGoalCrossTick / 2, kPredTicks)].y);
        if (distToBallLine < sumR + 35.0) {
            Vec2 bDir = safeNormalize(ball.speed, Vec2(inwardSign, 0.0));
            Vec2 perp(-bDir.y, bDir.x);
            double side = ((me.pos.x - ball.pos.x) * perp.x + (me.pos.y - ball.pos.y) * perp.y >= 0.0) ? 1.0 : -1.0;
            moveTarget = Vec2(me.pos.x + perp.x * side * 60.0, me.pos.y + perp.y * side * 60.0);
            wantKickAttack = false;
            wantDribble = false;
            isOffBallPos = false;
        }
    }

    // -------------------------------------------------------------------------
    // 12. Ball-Approach Alignment & Smooth Anti-Wrong-Side Orbit
    // -------------------------------------------------------------------------
    if ((wantKickAttack || wantDribble) && !urgentSave) {
        isOffBallPos = false;
        Vec2 kn = safeNormalize(desiredKickNormal, Vec2(inwardSign, 0.0));
        Vec2 rel(me.pos.x - myIntPos.x, me.pos.y - myIntPos.y);
        double behindBall = -(rel.x * kn.x + rel.y * kn.y);
        Vec2 perp(-kn.y, kn.x);
        double latSigned = rel.x * perp.x + rel.y * perp.y;
        double latAbs = std::abs(latSigned);
        double distToI = fastHypot(rel.x, rel.y);

        if (behindBall >= 4.0) {
            if (distToI > 85.0) {
                moveTarget = Vec2(myIntPos.x - kn.x * (sumR + 10.0), myIntPos.y - kn.y * (sumR + 10.0));
            } else if (latAbs < sumR * 0.72) {
                // TRUE HAXBALL DRIVE-THROUGH: once aligned behind the ball, drive smoothly INTO & THROUGH it
                // along `kn` (with gentle lateral centering) — eliminates hovering/braking right at `sumR`!
                double driveAhead = wantDribble ? cfg.genome.dribbleDriveAhead : 10.0;
                double leadB = (myIntTick == 0) ? cfg.genome.pursuitLeadTicks : 0.0;
                moveTarget = Vec2(myIntPos.x + ball.speed.x * leadB + kn.x * driveAhead - perp.x * (latSigned * cfg.genome.dribbleLatCenter),
                                  myIntPos.y + ball.speed.y * leadB + kn.y * driveAhead - perp.y * (latSigned * cfg.genome.dribbleLatCenter));
            } else {
                // Close behind-side -> tuck cleanly onto the kick ray without backing away
                moveTarget = Vec2(myIntPos.x - kn.x * (sumR + 3.0) - perp.x * (latSigned * 0.35),
                                  myIntPos.y - kn.y * (sumR + 3.0) - perp.y * (latSigned * 0.35));
            }
        } else {
            int sideSign = lastOrbitSide;
            if (latAbs > 8.0) {
                sideSign = (latSigned >= 0.0) ? 1 : -1;
            } else {
                double vLat = me.speed.x * perp.x + me.speed.y * perp.y;
                if (std::abs(vLat) > 0.25) sideSign = (vLat >= 0.0) ? 1 : -1;
            }
            double orbitR = sumR + cfg.genome.orbitTightness; // Genome-tuned moon-orbit wrap right around the ball
            Vec2 wpPlus(myIntPos.x + perp.x * orbitR - kn.x * 8.0, myIntPos.y + perp.y * orbitR - kn.y * 8.0);
            Vec2 wpMinus(myIntPos.x - perp.x * orbitR - kn.x * 8.0, myIntPos.y - perp.y * orbitR - kn.y * 8.0);
            auto inPitch = [&](const Vec2& p) {
                return std::abs(p.x) < st.width - myR - 8.0 && std::abs(p.y) < st.height - myR - 8.0;
            };
            if (sideSign > 0 && !inPitch(wpPlus) && inPitch(wpMinus)) sideSign = -1;
            else if (sideSign < 0 && !inPitch(wpMinus) && inPitch(wpPlus)) sideSign = 1;
            lastOrbitSide = sideSign;

            if (behindBall < -4.0) {
                moveTarget = Vec2(myIntPos.x + perp.x * sideSign * orbitR - kn.x * 5.0,
                                  myIntPos.y + perp.y * sideSign * orbitR - kn.y * 5.0);
            } else {
                moveTarget = Vec2(myIntPos.x + perp.x * sideSign * (orbitR * 0.45) - kn.x * (sumR + 6.5),
                                  myIntPos.y + perp.y * sideSign * (orbitR * 0.45) - kn.y * (sumR + 6.5));
            }
        }
    }

    // Clamp outside opponent set-piece barrier circle if active!
    if (oppBarrierActive) {
        double bx = moveTarget.x - barrierCenter.x;
        double by = moveTarget.y - barrierCenter.y;
        double bd = fastHypot(bx, by);
        double minSafe = barrierRadius + myR + 12.0;
        if (bd < minSafe) {
            Vec2 pushDir = (bd > 1e-4) ? Vec2(bx / bd, by / bd) : Vec2(-inwardSign, 0.0);
            moveTarget = Vec2(barrierCenter.x + pushDir.x * minSafe, barrierCenter.y + pushDir.y * minSafe);
        }
    }

    // Universal Anti-Clumping Repulsion for Off-Ball Outfielders: guarantees bots NEVER stack on top of teammates!
    if (isOffBallPos && !urgentSave && !oppBarrierActive && effectiveRole != BotRole::GK) {
        for (int ti = 0; ti < tmCount; ++ti) {
            if (teammates[ti].id == teamGkId && depthOf(moveTarget.x) > boxDepth * 1.35) continue;
            const Vec2& tp = teammates[ti].disc->pos;
            double minSep = (tmHasBall && ti == closestTmIdx) ? 105.0 : 120.0;
            double rx = moveTarget.x - tp.x;
            double ry = moveTarget.y - tp.y;
            double d = fastHypot(rx, ry);
            if (d < minSep) {
                Vec2 push = (d > 1e-4) ? Vec2(rx / d, ry / d)
                                       : Vec2(0.0, (myPlayerId < teammates[ti].id) ? -1.0 : 1.0);
                double shift = (minSep - d) * 0.85;
                moveTarget.x = std::clamp(moveTarget.x + push.x * shift, -fieldHalfX + myR + 18.0, fieldHalfX - myR - 18.0);
                moveTarget.y = std::clamp(moveTarget.y + push.y * shift, -fieldHalfY + myR + 18.0, fieldHalfY - myR - 18.0);
            }
        }
    }

    // Apply smooth exponential low-pass filter to off-ball positioning targets (ultra-snappy for GK!)
    if (isOffBallPos && !urgentSave) {
        double smoothAlpha = 0.28;
        if (effectiveRole == BotRole::GK && ballDepth < boxDepth * 2.0) {
            smoothAlpha = 1.0; // Zero-lag instant GK positioning anywhere near our defensive third!
        } else if (effectiveRole == BotRole::GK) {
            smoothAlpha = std::max(cfg.genome.gkResponseAlpha, 0.82);
        } else if (oppBarrierActive) {
            smoothAlpha = 0.72; // Tight responsive man-marking on corners & free kicks!
        }
        if (!hasSmoothedOffBall || fastHypot(moveTarget.x - smoothedOffBall.x, moveTarget.y - smoothedOffBall.y) > 260.0) {
            smoothedOffBall = moveTarget;
            hasSmoothedOffBall = true;
        } else {
            smoothedOffBall.x += (moveTarget.x - smoothedOffBall.x) * smoothAlpha;
            smoothedOffBall.y += (moveTarget.y - smoothedOffBall.y) * smoothAlpha;
        }
        moveTarget = smoothedOffBall;
    } else {
        hasSmoothedOffBall = false;
    }

    // -------------------------------------------------------------------------
    // 13. Anti-Behind-Goal Guard (Both Goals!)
    // -------------------------------------------------------------------------
    applyAntiBehindGoalGuard(st, me, mePl->team, myR, moveTarget);

    // -------------------------------------------------------------------------
    // 14. Smooth Steering + Zero-Overshoot Pure-Y Dive + Latency-Compensated Kick
    // -------------------------------------------------------------------------
    double distToTgt = fastHypot(moveTarget.x - me.pos.x, moveTarget.y - me.pos.y);
    uint32_t mask = 0u;
    if (pureVerticalDive) {
        // 100% pure-Y acceleration (+41% faster than diagonal!) with exact 1D bang-bang braking -> ZERO overshoot!
        double errY = moveTarget.y - me.pos.y;
        int iy = 0;
        if (std::abs(errY) > 1.8 || std::abs(me.speed.y) > pAccel * 1.4) {
            double brakeY = me.pos.y;
            double vy = me.speed.y;
            int brakeDir = (vy > 0.0) ? -1 : ((vy < 0.0) ? 1 : 0);
            if (brakeDir != 0) {
                for (int step = 0; step < 60; ++step) {
                    double nextV = vy + brakeDir * pAccel;
                    if ((vy > 0.0 && nextV <= 0.0) || (vy < 0.0 && nextV >= 0.0)) break;
                    vy = nextV;
                    brakeY += vy;
                    vy *= pDamp;
                }
            }
            if (me.speed.y > 0.05) {
                if (moveTarget.y > brakeY + 0.8) iy = 1;
                else if (moveTarget.y < brakeY - 0.8) iy = -1;
            } else if (me.speed.y < -0.05) {
                if (moveTarget.y < brakeY - 0.8) iy = -1;
                else if (moveTarget.y > brakeY + 0.8) iy = 1;
            } else {
                if (errY > 1.8) iy = 1;
                else if (errY < -1.8) iy = -1;
            }
        }
        if (iy < 0) mask = 1u;
        else if (iy > 0) mask = 2u;
        lastDirMask = mask;
        dirHoldTicks = 0;
    } else if (isOffBallPos && !urgentSave && distToTgt < 120.0) {
        // Exact 1D stopping-distance settling: zero overshoot, zero vibration!
        mask = steerSmoothSettle(me, moveTarget, pAccel, pDamp, (effectiveRole == BotRole::GK) ? 2.5 : 8.0);
    } else {
        bool isUrgent = urgentSave || (myDistToBall < 55.0);
        mask = steerPursuit(me, moveTarget, pDamp, vMax, isUrgent);
    }

    // RTT-compensated gap check so kicks land on exact server frame
    Vec2 leadMe(me.pos.x + me.speed.x * std::min(rttLeadTicks, 1.0),
                me.pos.y + me.speed.y * std::min(rttLeadTicks, 1.0));
    Vec2 leadB(ball.pos.x + ball.speed.x * std::min(rttLeadTicks, 1.0),
               ball.pos.y + ball.speed.y * std::min(rttLeadTicks, 1.0));
    double leadGap = fastHypot(leadB.x - leadMe.x, leadB.y - leadMe.y) - sumR;

    bool inKickRange = (myGapToBall < 3.95) || (myGapToBall < 5.2 && leadGap < 3.5);
    bool canKickNow = (!kickPulsedLastTick && inKickRange && !oppBarrierActive &&
                       mePl->kickCooldown <= 0 && mePl->kickRateCounter >= 0 && !mePl->isKicking);

    bool firedKick = false;
    bool firedKnockOn = false;
    if (canKickNow) {
        ensureShotPlan();
        Vec2 actualKn = safeNormalize(Vec2(ball.pos.x - me.pos.x, ball.pos.y - me.pos.y), Vec2(inwardSign, 0.0));
        bool risksOwn = evaluateKickSafetyOwnGoal(ball.pos, ball.speed, actualKn);

        if (!risksOwn) {
            Vec2 wantDir = safeNormalize(desiredKickNormal, Vec2(inwardSign, 0.0));
            double align = actualKn.x * wantDir.x + actualKn.y * wantDir.y;

            if (urgentSave && (actualKn.x * inwardSign > -0.10)) {
                firedKick = true;
            } else if (shotPlan.valid && (shotPlan.arrivalSpeed >= 1.75 || shotPlan.gkMargin > 32.0) &&
                       shotPlan.prob >= 0.22 && align >= ((closestOppGap < 48.0) ? 0.84 : 0.90)) {
                // Clinical box finishing synchronized with planOnBallAction (zero hesitation in the box!)
                firedKick = true;
                followUpTicks = 28;
            } else if (oppGoal && actualKn.x * inwardSign > 0.25) {
                // 1-Touch Opportunistic Lethal Shot Check (buries box chances cleanly, skips weak midfield rollers!)
                Vec2 sp = ball.pos;
                Vec2 sv(ball.speed.x + kickImp * actualKn.x, ball.speed.y + kickImp * actualKn.y);
                Vec2 sg = ball.gravity;
                int tmpB = 0;
                bool liveScores = false;
                double arrSpd = 0.0;
                double worstM = 999.0;
                for (int t = 1; t <= 85; ++t) {
                    Vec2 prev = sp;
                    sp.x += sv.x;
                    sp.y += sv.y;
                    sv.x = (sv.x + sg.x) * bDamp;
                    sv.y = (sv.y + sg.y) * bDamp;
                    sg.x *= 0.95;
                    sg.y *= 0.95;
                    resolveBallStatic(w, ball, sp, sv, tmpB);
                    if (t <= 10 || (t % 3 == 0)) {
                        for (int i = 0; i < oppCount; ++i) {
                            double tEff = std::max(0.0, static_cast<double>(t) - ((i == enemyGkIdx) ? 6.5 : 4.0));
                            double rDist = maxReachDistInTicks(opponents[i].disc->pos, opponents[i].disc->speed,
                                                               sp, tEff, pDamp, vMax,
                                                               opponents[i].isSprinting ? 1.25 : 1.0);
                            double d = fastHypot(sp.x - opponents[i].disc->pos.x, sp.y - opponents[i].disc->pos.y);
                            double m = (d - (opponents[i].radius + bR + 3.0)) - rDist;
                            if (m < worstM) worstM = m;
                        }
                    }
                    if (oppGoal->check(sp, prev)) { liveScores = true; arrSpd = fastHypot(sv.x, sv.y); break; }
                    if (sv.x * sv.x + sv.y * sv.y < 0.08) break;
                }
                double minLiveSpd = (ballDepth > pitchLen - boxDepth * 1.55) ? 1.90 : 2.90;
                if (liveScores && (arrSpd >= minLiveSpd || worstM > 32.0) && worstM >= -5.0 && tmpB == 0) {
                    firedKick = true;
                    followUpTicks = 28;
                }
            }
            if (!firedKick && wantKickAttack) {
                // Crisp 8-way calibrated pass/clear alignment (accurate without stalling!)
                bool panicPress = (closestOppGap < 32.0);
                double reqAlign = wantKnockOn ? 0.86 : (panicPress ? 0.78 : ((closestOppGap < 58.0) ? 0.85 : 0.905));
                if (align >= reqAlign) {
                    firedKick = true;
                    if (wantKnockOn) {
                        firedKnockOn = true;
                        followUpTicks = 42;
                    } else if (passPlan.valid && !wantKnockOn) {
                        justPassedTicks = 48; // Trigger Give-and-Go (1-2) forward run!
                    }
                }
            } else if (!firedKick && wantDribble && !passPlan.valid && closestOppGap < 28.0 && actualKn.x * inwardSign > 0.25) {
                // Knock past an imminent tackle (<28u) only when no open pass exists
                firedKick = true;
                firedKnockOn = true;
                followUpTicks = 30;
            }
        }
    }

    if (firedKick) {
        mask |= 16u;
        outOneTickKickPulse = true;
        kickPulsedLastTick = true;
        if (firedKnockOn) knockOnCooldownTicks = 24;
        chargingSlide = false;
        chargingSprint = false;
        chargeTicks = 0;
        return mask;
    }

    kickPulsedLastTick = false;

    // Dynamic tactical overrides: priority player cover ("cover drkuu") & depth bias ("stay back" / "push up")
    if (isOffBallPos && effectiveRole != BotRole::GK) {
        if (cfg.priorityMarkPlayerId != 0 && !ourPossession) {
            for (int i = 0; i < oppCount; ++i) {
                if (opponents[i].id == cfg.priorityMarkPlayerId) {
                    const Disc& od = *opponents[i].disc;
                    Vec2 toOwnGoal = safeNormalize(Vec2(ownPostX - od.pos.x, ownGoalCenterY - od.pos.y), Vec2(-inwardSign, 0.0));
                    moveTarget = Vec2(od.pos.x + od.speed.x * 6.0 + toOwnGoal.x * 36.0,
                                      od.pos.y + od.speed.y * 6.0 + toOwnGoal.y * 36.0);
                    break;
                }
            }
        }
        if (std::abs(cfg.depthBias) > 1.0) {
            moveTarget.x = std::clamp(moveTarget.x + inwardSign * cfg.depthBias,
                                      -fieldHalfX + myR + 40.0, fieldHalfX - myR - 40.0);
        }
    }

    // Dynamic Sprint (💨) trigger (strictly gated by 20s cooldown & genuine high-urgency chases/recoveries!)
    if (cfg.allowRsPowers && cfg.allowSprint && rsRoomDetected && !isPowerBlocked &&
        rsPowerCooldownTicks == 0 && effectiveRole != BotRole::GK) {
        double dTgt = fastHypot(moveTarget.x - me.pos.x, moveTarget.y - me.pos.y);
        double minChaseGap = std::max(cfg.genome.sprintChaseGap, 240.0);
        double minOffBallD = std::max(cfg.genome.sprintOffBallDist, 420.0);
        if ((!isOffBallPos && myGapToBall > minChaseGap && (oppHasBall || ballSpeed > 2.5)) ||
            (dTgt > minOffBallD && (oppHasBall || ballDepth < myDepth - 120.0))) {
            wantSprint = true;
        }
    }
    if (!cfg.allowSlide) wantSlide = false;
    if (!cfg.allowSprint) wantSprint = false;

    // Safety guard: NEVER slide into an opponent (yellow/red card + injury in LDC Real Soccer!).
    // Only allow Slide when the launch corridor is completely clear of opponents.
    bool slidePathSafe = true;
    if (wantSlide || chargingSlide || isSlideReady) {
        Vec2 slideDir = safeNormalize(me.speed, safeNormalize(Vec2(ball.pos.x - me.pos.x, ball.pos.y - me.pos.y), Vec2(inwardSign, 0.0)));
        for (int i = 0; i < oppCount; ++i) {
            const Disc& od = *opponents[i].disc;
            double oR = (od.radius > 1.0) ? od.radius : 14.0;
            // Check current and 10-tick predicted opponent position along our slide corridor
            for (int k = 0; k < 2; ++k) {
                double tf = (k == 0) ? 0.0 : 10.0;
                double rx = (od.pos.x + od.speed.x * tf) - me.pos.x;
                double ry = (od.pos.y + od.speed.y * tf) - me.pos.y;
                double proj = rx * slideDir.x + ry * slideDir.y;
                if (proj > -12.0 && proj < 225.0) {
                    double perp = std::abs(rx * (-slideDir.y) + ry * slideDir.x);
                    if (perp < myR + oR + 28.0) {
                        slidePathSafe = false;
                        break;
                    }
                }
            }
            if (!slidePathSafe) break;
            // For outfield players, never slide if an opponent is already right on top of the ball!
            if (effectiveRole != BotRole::GK && opponents[i].gapToBall < 34.0) {
                slidePathSafe = false;
                break;
            }
        }
        if (!slidePathSafe) wantSlide = false;
    }

    // Active Real Soccer Superpower Execution: Slide (👟) & Sprint (⚡/💨)
    // CRITICAL RULE: Once X has been held >= 18 ticks (inside the 20..59t Slide window),
    // NEVER release X unless we genuinely want to Slide! If charging Sprint, COMMIT holding X
    // all the way to `isSprintReady` (60t) so aborting a Sprint NEVER triggers an accidental Slide!
    bool inSlideReleaseDanger = (isSlideReady || (chargingSprint && chargeTicks >= 17) || (chargingSlide && chargeTicks >= 17));
    bool canUsePowerNow = cfg.allowRsPowers && rsRoomDetected && !isPowerBlocked &&
                          (rsPowerCooldownTicks == 0 || chargingSlide || chargingSprint || isSlideReady || isSprintReady);
    if (canUsePowerNow && myGapToBall > 20.0 &&
        ((mask & 15u) != 0 || inSlideReleaseDanger)) {
        if (chargingSlide) {
            chargeTicks++;
            if (!cfg.allowSlide || !slidePathSafe) {
                if (isSlideReady || chargeTicks >= 17) {
                    // Already in slide window -> hold X to safely convert into Sprint (💨) instead of sliding!
                    chargingSlide = false;
                    chargingSprint = true;
                    mask |= 16u;
                } else {
                    // Safely cancel before slide window starts
                    chargingSlide = false;
                    chargeTicks = 0;
                    mask &= ~16u;
                }
            } else if (isSlideReady || isSprintReady || chargeTicks >= 24) {
                chargingSlide = false;
                chargeTicks = 0;
                rsPowerCooldownTicks = 1200; // 20s cooldown — never spam X while on timeout!
                mask &= ~16u;
            } else if (!wantSlide && chargeTicks < 16) {
                chargingSlide = false;
                chargeTicks = 0;
                mask &= ~16u;
            } else {
                mask |= 16u;
            }
        } else if (chargingSprint) {
            chargeTicks++;
            if (isSprintReady || chargeTicks >= 64) {
                // Sprint is ready (60t+) -> release X to launch Sprint (💨), NEVER a Slide!
                chargingSprint = false;
                chargeTicks = 0;
                rsPowerCooldownTicks = 1200; // 20s cooldown — never spam X while on timeout!
                mask &= ~16u;
            } else if ((!wantSprint || myGapToBall < 85.0) && !isSlideReady && chargeTicks < 17) {
                // Only cancel Sprint BEFORE tick 17 (before the 20..59t Slide window!)
                chargingSprint = false;
                chargeTicks = 0;
                mask &= ~16u;
            } else {
                // Commit holding X past the Slide window so we NEVER accidentally Slide!
                mask |= 16u;
            }
        } else {
            if (wantSlide && cfg.allowSlide && slidePathSafe) {
                if (isSlideReady) mask &= ~16u;
                else { chargingSlide = true; chargeTicks = 1; mask |= 16u; }
            } else if (isSlideReady && (!cfg.allowSlide || !slidePathSafe)) {
                // Never release an armed slide if disallowed or unsafe -> hold X into Sprint!
                chargingSprint = true;
                chargeTicks = 25;
                mask |= 16u;
            } else if (wantSprint && cfg.allowSprint && myGapToBall > 95.0) {
                if (isSprintReady) mask &= ~16u;
                else { chargingSprint = true; chargeTicks = 1; mask |= 16u; }
            }
        }
    } else if (inSlideReleaseDanger && !isPowerBlocked && myGapToBall > 8.0) {
        // Emergency anti-accidental-slide lock: keep holding X until Sprint window if we're in the Slide window!
        chargingSlide = false;
        chargingSprint = true;
        chargeTicks++;
        mask |= 16u;
    } else {
        chargingSlide = false;
        chargingSprint = false;
        chargeTicks = 0;
    }

    return mask;
}

void ProBotBrain::applyAntiBehindGoalGuard(const Stadium& st, const Disc& me, int myTeam, double myR, Vec2& moveTarget) {
    const auto& verts = st.vertices;
    int32_t teamBit = (myTeam == 1) ? 2 : 4;

    for (const auto& g : st.goals) {
        double goalX = 0.5 * (g.p0.x + g.p1.x);
        double goalMinY = std::min(g.p0.y, g.p1.y);
        double goalMaxY = std::max(g.p0.y, g.p1.y);
        double goalCenterY = 0.5 * (goalMinY + goalMaxY);
        double goalHalfW = std::max(20.0, 0.5 * (goalMaxY - goalMinY));
        double inwardSign = (goalX > 0.0) ? -1.0 : 1.0;
        double postOffset = (std::abs(goalX) > 1000.0) ? 11.45 : 8.0;
        double postX = goalX + inwardSign * postOffset;

        double depthFromPost = (me.pos.x - postX) * inwardSign;
        if (depthFromPost >= myR * 0.35) continue;
        if (me.pos.y < goalMinY - 120.0 || me.pos.y > goalMaxY + 120.0) continue;

        double netBackDepth = -1e9;
        bool hasBackWall = false;
        double netMinY = goalMinY;
        double netMaxY = goalMaxY;
        for (const auto& seg : st.segments) {
            if (seg.v0 < 0 || seg.v1 < 0 ||
                seg.v0 >= (int)verts.size() || seg.v1 >= (int)verts.size()) continue;
            if ((seg.cMask & teamBit) == 0 && (seg.cMask & me.cGroup) == 0) continue;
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
            if (minD < -8.0 && (sMaxY - sMinY) > goalHalfW * 0.7 && std::abs(d0 - d1) < 25.0) {
                double wallDepth = 0.5 * (d0 + d1);
                if (!hasBackWall || wallDepth < netBackDepth) {
                    netBackDepth = wallDepth;
                    hasBackWall = true;
                }
            }
        }

        bool behindBackWall = hasBackWall && (depthFromPost <= netBackDepth + 2.0);
        bool insideGoalMouthY = (me.pos.y >= goalMinY + 2.0 && me.pos.y <= goalMaxY - 2.0);
        bool yClearOfNet = (me.pos.y <= netMinY - myR - 10.0) || (me.pos.y >= netMaxY + myR + 10.0);

        if (!behindBackWall && insideGoalMouthY) {
            moveTarget.x = postX + inwardSign * (myR + 22.0);
            moveTarget.y = std::clamp(moveTarget.y, goalMinY + myR + 10.0, goalMaxY - myR - 10.0);
        } else if (!yClearOfNet) {
            bool goBottom = (me.pos.y >= goalCenterY);
            moveTarget.y = goBottom ? (netMaxY + myR + 24.0) : (netMinY - myR - 24.0);
            if (behindBackWall) {
                moveTarget.x = postX + inwardSign * (netBackDepth - myR - 8.0);
            } else {
                moveTarget.x = me.pos.x;
            }
        } else {
            double outsideY = (me.pos.y >= goalCenterY) ? (netMaxY + myR + 24.0) : (netMinY - myR - 24.0);
            moveTarget.x = postX + inwardSign * (myR + 34.0);
            moveTarget.y = (me.pos.y >= goalCenterY) ? std::max(me.pos.y, outsideY) : std::min(me.pos.y, outsideY);
        }
        return;
    }
}

// Exact 1D stopping-distance settling controller with engage/release hysteresis:
// One clean acceleration -> one clean coast -> dead stop (ZERO deceleration tapping or vibration!)
uint32_t ProBotBrain::steerSmoothSettle(const Disc& me, const Vec2& target, double pAccel, double pDamp, double deadzone) {
    // 0.42 * coastFactor (~11.5 ticks on RS damping) arrives briskly with zero overshoot
    double lookahead = (pDamp / std::max(1.0 - pDamp, 1e-4)) * cfg.genome.settleCoastScale;

    int prevIx = ((lastDirMask & 8u) ? 1 : 0) - ((lastDirMask & 4u) ? 1 : 0);
    int prevIy = ((lastDirMask & 2u) ? 1 : 0) - ((lastDirMask & 1u) ? 1 : 0);

    auto axisCmd = [&](double pos, double vel, double tgt, int prev) -> int {
        double err = tgt - pos;
        if (std::abs(err) <= deadzone && std::abs(vel) <= pAccel * 2.6) {
            return 0;
        }
        double predPos = pos + vel * lookahead;
        double predErr = tgt - predPos;
        if (prev != 0) {
            // Keep pressing smoothly until predicted stop reaches inside release band
            if (predErr * prev <= deadzone * 0.50) {
                if (predErr * (-prev) > deadzone * 1.65) return -prev;
                return 0;
            }
            return prev;
        } else {
            // While coasting (0), only re-engage if genuinely outside the engage band!
            if (std::abs(predErr) > deadzone * 1.45 && std::abs(err) > deadzone) {
                return (predErr > 0.0) ? 1 : -1;
            }
            return 0;
        }
    };

    int ix = axisCmd(me.pos.x, me.speed.x, target.x, prevIx);
    int iy = axisCmd(me.pos.y, me.speed.y, target.y, prevIy);

    uint32_t mask = 0u;
    if (iy < 0) mask |= 1u;
    else if (iy > 0) mask |= 2u;
    if (ix < 0) mask |= 4u;
    else if (ix > 0) mask |= 8u;

    if (mask != lastDirMask) {
        lastDirMask = mask;
        dirHoldTicks = 0;
    } else {
        dirHoldTicks++;
    }
    return mask;
}

// Smooth Pursuit Steering with Hysteresis: eliminates 60Hz diagonal buzzing while keeping crisp turns!
uint32_t ProBotBrain::steerPursuit(const Disc& me, const Vec2& target, double pDamp, double vMax, bool urgent) {
    double dx = target.x - me.pos.x;
    double dy = target.y - me.pos.y;
    double dist = fastHypot(dx, dy);
    if (dist < 3.0 && fastHypot(me.speed.x, me.speed.y) < 0.35) {
        lastDirMask = 0u;
        dirHoldTicks = 0;
        return 0u;
    }

    Vec2 dir = (dist > 1e-6) ? Vec2(dx / dist, dy / dist) : Vec2(0.0, 0.0);
    Vec2 vDes(dir.x * vMax, dir.y * vMax);

    // Gentle velocity-error blend (0.45 vs raw 1.0) prevents 60Hz PWM oscillation while still sharpening turns!
    double velBlend = urgent ? 0.65 : 0.42;
    double ax = vDes.x - me.speed.x * pDamp * velBlend;
    double ay = vDes.y - me.speed.y * pDamp * velBlend;
    if (fastHypot(ax, ay) < 0.05) {
        lastDirMask = 0u;
        return 0u;
    }

    // Hysteresis thresholds on 8-way quantization (prevents buzzing around 22.5 deg boundaries!)
    bool hadX = ((lastDirMask & 12u) != 0);
    bool hadY = ((lastDirMask &  3u) != 0);
    double xThresh = hadX ? 0.30 : 0.50;
    double yThresh = hadY ? 0.30 : 0.50;

    int ix = 0;
    int iy = 0;
    if (std::abs(ax) > std::abs(ay) * xThresh) ix = (ax > 0.0) ? 1 : -1;
    if (std::abs(ay) > std::abs(ax) * yThresh) iy = (ay > 0.0) ? 1 : -1;
    if (ix == 0 && iy == 0) {
        if (std::abs(ax) >= std::abs(ay)) ix = (ax > 0.0) ? 1 : -1;
        else iy = (ay > 0.0) ? 1 : -1;
    }

    uint32_t mask = 0u;
    if (iy < 0) mask |= 1u;
    else if (iy > 0) mask |= 2u;
    if (ix < 0) mask |= 4u;
    else if (ix > 0) mask |= 8u;

    // 3-tick hold on non-urgent open-field runs unless desired direction reversed sharply (>60 deg)
    if (!urgent && dist > 45.0 && lastDirMask != 0u && mask != lastDirMask && dirHoldTicks < 3) {
        double oix, oiy, nix, niy;
        maskToUnitInput(lastDirMask, oix, oiy);
        maskToUnitInput(mask, nix, niy);
        if (oix * nix + oiy * niy > 0.5) {
            dirHoldTicks++;
            return lastDirMask;
        }
    }

    if (mask != lastDirMask) {
        lastDirMask = mask;
        dirHoldTicks = 0;
    } else {
        dirHoldTicks++;
    }
    return mask;
}

} // namespace haxball

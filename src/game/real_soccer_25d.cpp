#include "real_soccer_25d.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <sstream>

namespace haxball {

namespace {

constexpr double kPi = 3.14159265358979323846;

int32_t lerpColor(int32_t c0, int32_t c1, double t) {
    t = std::clamp(t, 0.0, 1.0);
    int r0 = (c0 >> 16) & 0xFF, g0 = (c0 >> 8) & 0xFF, b0 = c0 & 0xFF;
    int r1 = (c1 >> 16) & 0xFF, g1 = (c1 >> 8) & 0xFF, b1 = c1 & 0xFF;
    int r = static_cast<int>(std::round(r0 + (r1 - r0) * t));
    int g = static_cast<int>(std::round(g0 + (g1 - g0) * t));
    int b = static_cast<int>(std::round(b0 + (b1 - b0) * t));
    return (r << 16) | (g << 8) | b;
}

Vec2 inputToDir(uint32_t inp) {
    double dx = static_cast<double>(((inp & 8u) != 0) - ((inp & 4u) != 0));
    double dy = static_cast<double>(((inp & 2u) != 0) - ((inp & 1u) != 0));
    if (dx != 0.0 && dy != 0.0) {
        dx *= 0.7071067811865475;
        dy *= 0.7071067811865475;
    }
    return Vec2(dx, dy);
}

} // namespace

// ============================================================================
// Exact 3D Broadcast Camera Projection & Closed-Form Inverse
// ============================================================================

ScreenProj RealSoccer25D::project3D(double wx, double wy, double wz) {
    double depthT = (wy + kPitchHalfH) / (2.0 * kPitchHalfH);
    double scale = kPerspFar + (kPerspNear - kPerspFar) * depthT;
    scale = std::clamp(scale, 0.65, 1.35);
    double sx = wx * scale;
    double sy = (wy * kCamYTilt - wz * kCamZLift) * scale;
    return {sx, sy, scale};
}

Vec2 RealSoccer25D::project3DVel(double wx, double wy, double wz, double vx, double vy, double vz) {
    ScreenProj p0 = project3D(wx, wy, wz);
    ScreenProj p1 = project3D(wx + vx, wy + vy, wz + vz);
    return Vec2(p1.sx - p0.sx, p1.sy - p0.sy);
}

Vec2 RealSoccer25D::unprojectGround(double sx, double sy) {
    constexpr double dP = kPerspNear - kPerspFar;
    constexpr double kSlope = dP / (2.0 * kPitchHalfH);
    constexpr double a = kCamYTilt * kSlope;
    constexpr double b = kCamYTilt * (kPerspFar + dP * 0.5);

    double disc = b * b + 4.0 * a * sy;
    double wy = (disc > 0.0) ? ((-b + std::sqrt(disc)) / (2.0 * a)) : (sy / b);
    double depthT = (wy + kPitchHalfH) / (2.0 * kPitchHalfH);
    double scale = std::clamp(kPerspFar + dP * depthT, 0.65, 1.35);
    double wx = sx / scale;
    return Vec2(wx, wy);
}

// ============================================================================
// Polished 4v4 2.5D Broadcast Stadium (3D Bowl, Corner Flags, 3D Goal Cages)
// ============================================================================

std::shared_ptr<Stadium> RealSoccer25D::createStadium() {
    auto st = std::make_shared<Stadium>();
    st->defaultStadiumId = 255;
    st->name = "Super 2.5D Real Soccer 4v4";
    st->width = 960.0;
    st->height = 420.0;
    st->spawnDistance = 320.0;
    st->maxViewWidth = 0;
    st->cameraFollow = 0;
    st->canBeStored = false;
    st->kickOffResetFull = false;

    // Clean turf canvas — all pitch markings & 3D architecture projected through project3D!
    st->bgType = 0;
    st->bgWidth = 0.0;
    st->bgHeight = 0.0;
    st->bgKickOffRadius = 0.0;
    st->bgCornerRadius = 0.0;
    st->bgGoalLine = 0.0;
    st->bgColor = 0x568248;

    // Zero client kick expectation (kickStrength=0) so high-extrapolation clients NEVER fake-kick!
    st->playerPhysics.radius = kPlayerBaseRadius;
    st->playerPhysics.bCoef = 0.1;
    st->playerPhysics.invMass = 0.4;
    st->playerPhysics.damping = 0.965;
    st->playerPhysics.acceleration = 0.105;
    st->playerPhysics.kickingAcceleration = 0.105;
    st->playerPhysics.kickingDamping = 0.965;
    st->playerPhysics.kickStrength = 0.0;
    st->playerPhysics.kickback = 0.0;
    st->playerPhysics.cGroup = 0;

    auto addV3 = [&](double wx, double wy, double wz, double bCoef = 1.0, int32_t cMask = 0, int32_t cGroup = 32) -> int {
        ScreenProj p = project3D(wx, wy, wz);
        Vertex v;
        v.id = static_cast<int>(st->vertices.size());
        v.pos = Vec2(p.sx, p.sy);
        v.bCoef = bCoef;
        v.cMask = cMask;
        v.cGroup = cGroup;
        st->vertices.push_back(v);
        return v.id;
    };

    auto addSeg = [&](int v0, int v1, int32_t color, bool vis, double bCoef = 1.0, int32_t cMask = 0, int32_t cGroup = 32, double curveDeg = 0.0) {
        Segment s;
        s.v0 = v0;
        s.v1 = v1;
        s.color = color;
        s.visible = vis;
        s.bCoef = bCoef;
        s.cMask = cMask;
        s.cGroup = cGroup;
        if (std::abs(curveDeg) > 1e-6) s.setCurveDeg(curveDeg);
        st->segments.push_back(s);
    };

    const int32_t kLineCol       = 0xF2FAEE;
    const int32_t kStripeCol     = 0x4C7540;
    const int32_t kBoardDarkCol  = 0x223326;
    const int32_t kBoardMidCol   = 0x38543F;
    const int32_t kBoardAccent   = 0x5B8A66;
    const int32_t kFlagPoleCol   = 0xE6ECE4;
    const int32_t kNetCol        = 0xCBE2C4;
    const int32_t kFrameCol      = 0xFFFFFF;
    const int32_t kGroundShadCol = 0x3A5C30;

    // --- 1. 3D Perspective Grass Mow Stripes (7 clean depth stripes) ---
    for (int i = -3; i <= 3; ++i) {
        if (i == 0) continue;
        double x = i * (kPitchHalfW / 4.0);
        int s0 = addV3(x, -kPitchHalfH, 0.0);
        int s1 = addV3(x,  kPitchHalfH, 0.0);
        addSeg(s0, s1, kStripeCol, true);
    }

    // --- 2. 3D Angled Trapezoid Pitch Boundary + Halfway Line ---
    {
        int fl = addV3(-kPitchHalfW, -kPitchHalfH, 0.0);
        int fr = addV3( kPitchHalfW, -kPitchHalfH, 0.0);
        int nl = addV3(-kPitchHalfW,  kPitchHalfH, 0.0);
        int nr = addV3( kPitchHalfW,  kPitchHalfH, 0.0);
        addSeg(fl, fr, kLineCol, true);
        addSeg(nl, nr, kLineCol, true);
        addSeg(fl, nl, kLineCol, true);
        addSeg(fr, nr, kLineCol, true);

        int mt = addV3(0.0, -kPitchHalfH, 0.0);
        int mb = addV3(0.0,  kPitchHalfH, 0.0);
        addSeg(mt, mb, kLineCol, true);
    }

    // --- 3. 3D Projected Elliptical Center Circle (16 smooth segments) ---
    {
        constexpr int kSegs = 16;
        constexpr double kR = 115.0;
        int firstV = -1, prevV = -1;
        for (int i = 0; i < kSegs; ++i) {
            double ang = (2.0 * kPi * i) / kSegs;
            int vid = addV3(std::cos(ang) * kR, std::sin(ang) * kR, 0.0);
            if (firstV < 0) firstV = vid;
            if (prevV >= 0) addSeg(prevV, vid, kLineCol, true);
            prevV = vid;
        }
        addSeg(prevV, firstV, kLineCol, true);
    }

    // --- 4. 3D Stadium Perimeter Bowl (North Ad-Board Wall + Angled Side Wing Walls) ---
    {
        const double by = -kPitchHalfH - 44.0;
        const double bw = kPitchHalfW + 90.0;
        const double sy =  kPitchHalfH + 46.0;
        const double bh = 42.0;

        int bL = addV3(-bw, by, 0.0);
        int bR = addV3( bw, by, 0.0);
        int tL = addV3(-bw, by, bh);
        int tR = addV3( bw, by, bh);
        int mL = addV3(-bw, by, bh * 0.5);
        int mR = addV3( bw, by, bh * 0.5);

        addSeg(bL, bR, kBoardDarkCol, true);
        addSeg(mL, mR, kBoardMidCol,  true);
        addSeg(tL, tR, kBoardAccent,  true);
        addSeg(bL, tL, kBoardAccent,  true);
        addSeg(bR, tR, kBoardAccent,  true);

        // Angled side perimeter base rails (completes the 3D stadium bowl look!)
        int sL = addV3(-bw, sy, 0.0);
        int sR = addV3( bw, sy, 0.0);
        addSeg(bL, sL, kBoardDarkCol, true);
        addSeg(bR, sR, kBoardDarkCol, true);
        addSeg(sL, sR, kBoardDarkCol, true);

        // 5 Vertical ad-board ribs
        for (int i = -2; i <= 2; ++i) {
            double rx = i * (bw / 3.0);
            int rb = addV3(rx, by, 0.0);
            int rt = addV3(rx, by, bh);
            addSeg(rb, rt, kBoardDarkCol, true);
        }
    }

    // --- 5. 4 3D Vertical Corner Flagpoles (wz = 0..26) ---
    {
        const Vec2 corners[4] = {
            {-kPitchHalfW, -kPitchHalfH}, {-kPitchHalfW, kPitchHalfH},
            { kPitchHalfW, -kPitchHalfH}, { kPitchHalfW, kPitchHalfH}
        };
        for (const auto& pt : corners) {
            int fBase = addV3(pt.x, pt.y, 0.0);
            int fTop  = addV3(pt.x, pt.y, 26.0);
            addSeg(fBase, fTop, kFlagPoleCol, true);
        }
    }

    // --- 6. 3D Projected Penalty Boxes, 6-Yard Boxes, Penalty Arcs ---
    auto buildHalf3D = [&](double sgn) {
        int pb0 = addV3(sgn * kPitchHalfW,  205.0, 0.0);
        int pb1 = addV3(sgn * 540.0,        205.0, 0.0);
        int pb2 = addV3(sgn * 540.0,       -205.0, 0.0);
        int pb3 = addV3(sgn * kPitchHalfW, -205.0, 0.0);
        addSeg(pb0, pb1, kLineCol, true);
        addSeg(pb1, pb2, kLineCol, true);
        addSeg(pb2, pb3, kLineCol, true);

        int gb0 = addV3(sgn * kPitchHalfW,  110.0, 0.0);
        int gb1 = addV3(sgn * 675.0,        110.0, 0.0);
        int gb2 = addV3(sgn * 675.0,       -110.0, 0.0);
        int gb3 = addV3(sgn * kPitchHalfW, -110.0, 0.0);
        addSeg(gb0, gb1, kLineCol, true);
        addSeg(gb1, gb2, kLineCol, true);
        addSeg(gb2, gb3, kLineCol, true);

        int prev = -1;
        for (int i = 0; i <= 4; ++i) {
            double t = -0.95 + (1.90 * i) / 4.0;
            double ax = sgn * (615.0 - std::cos(t) * 95.0);
            double ay = std::sin(t) * 95.0;
            int v = addV3(ax, ay, 0.0);
            if (prev >= 0) addSeg(prev, v, kLineCol, true);
            prev = v;
        }
    };
    buildHalf3D(-1.0);
    buildHalf3D(+1.0);

    // --- 7. TRUE 3D-Projected Goal Cages ---
    auto buildGoal3D = [&](double sgn) {
        const double gx = sgn * kPitchHalfW;
        const double bx = sgn * (kPitchHalfW + kGoalDepth);
        const double rx = sgn * (kPitchHalfW + kGoalDepth - 10.0);
        const double gy = kGoalHalfW;
        const double gh = kCrossbarHeight;

        int gfT = addV3(gx, -gy, 0.0);
        int gfB = addV3(gx,  gy, 0.0);
        int gbT = addV3(bx, -gy - 4.0, 0.0);
        int gbB = addV3(bx,  gy + 4.0, 0.0);
        addSeg(gfT, gbT, kGroundShadCol, true);
        addSeg(gfB, gbB, kGroundShadCol, true);
        addSeg(gbT, gbB, kGroundShadCol, true);

        int ufT = addV3(gx, -gy, gh);
        int ufB = addV3(gx,  gy, gh);
        int ubT = addV3(rx, -gy - 4.0, gh - 8.0);
        int ubB = addV3(rx,  gy + 4.0, gh - 8.0);

        addSeg(gfT, ufT, kFrameCol, true);
        addSeg(gfB, ufB, kFrameCol, true);
        addSeg(ufT, ufB, kFrameCol, true);
        addSeg(ufT, ubT, kFrameCol, true);
        addSeg(ufB, ubB, kFrameCol, true);
        addSeg(ubT, ubB, kNetCol,   true);
        addSeg(ubT, gbT, kNetCol,   true);
        addSeg(ubB, gbB, kNetCol,   true);

        const double ys[3] = {-46.0, 0.0, 46.0};
        for (double y : ys) {
            int r0 = addV3(gx, y, gh);
            int r1 = addV3(rx, y, gh - 8.0);
            int g1 = addV3(bx, y, 0.0);
            addSeg(r0, r1, kNetCol, true);
            addSeg(r1, g1, kNetCol, true);
        }
        int midT = addV3(bx - sgn * 5.0, -gy - 4.0, gh * 0.45);
        int midB = addV3(bx - sgn * 5.0,  gy + 4.0, gh * 0.45);
        addSeg(midT, midB, kNetCol, true);
    };
    buildGoal3D(-1.0);
    buildGoal3D(+1.0);

    // --- 8. Angled 3D Trapezoid Outer Arena Walls (keeps players aligned with 3D view!) ---
    {
        const double ox = kPitchHalfW + 88.0;
        const double oy = kPitchHalfH + 44.0;
        int wFL = addV3(-ox, -oy, 0.0, 0.0, 2 | 4, 32);
        int wFR = addV3( ox, -oy, 0.0, 0.0, 2 | 4, 32);
        int wNL = addV3(-ox,  oy, 0.0, 0.0, 2 | 4, 32);
        int wNR = addV3( ox,  oy, 0.0, 0.0, 2 | 4, 32);
        addSeg(wFL, wFR, 0, false, 0.0, 2 | 4, 32);
        addSeg(wNL, wNR, 0, false, 0.0, 2 | 4, 32);
        addSeg(wFL, wNL, 0, false, 0.0, 2 | 4, 32);
        addSeg(wFR, wNR, 0, false, 0.0, 2 | 4, 32);
    }

    // Fallback Outer Planes
    {
        Plane pTop{Vec2(0, 1), -420.0, 0.0, 63, 32};
        Plane pBot{Vec2(0, -1), -440.0, 0.0, 63, 32};
        Plane pLeft{Vec2(1, 0), -1020.0, 0.0, 63, 32};
        Plane pRight{Vec2(-1, 0), -1020.0, 0.0, 63, 32};
        st->planes = {pTop, pBot, pLeft, pRight};
    }

    // --- 9. Off-Screen Score Trigger Goal Lines ---
    {
        Goal gRed{Vec2(-9000.0, -60.0), Vec2(-9000.0, 60.0), 1};
        Goal gBlue{Vec2(9000.0,  60.0), Vec2(9000.0, -60.0), 2};
        st->goals = {gRed, gBlue};
        st->goalWidth = kGoalHalfW;
    }

    // --- 10. Reserved Stadium Discs (58 total) ---
    st->discs.reserve(kTotalStadiumDiscs);

    // [0] 3D-Projected Ball (uses native damping + parabolic ygravity for 60/144fps smoothness!)
    {
        Disc b;
        ScreenProj p = project3D(0.0, 0.0, 0.0);
        b.pos = Vec2(p.sx, p.sy);
        b.radius = kBallBaseRadius * p.scale;
        b.bCoef = 0.0;
        b.invMass = 0.0;
        b.damping = 0.988;
        b.color = 0xFFFFFF;
        b.cMask = 0;
        b.cGroup = 0;
        st->discs.push_back(b);
    }

    // [1] Ball Ground Shadow (sleek dark turf disc, glued to Z=0)
    {
        Disc sh;
        ScreenProj p = project3D(0.0, 0.0, 0.0);
        sh.pos = Vec2(p.sx, p.sy);
        sh.radius = 0.0;
        sh.bCoef = 0.0;
        sh.invMass = 0.0;
        sh.damping = 0.992;
        sh.color = 0x35582C;
        sh.cMask = 0;
        sh.cGroup = 0;
        st->discs.push_back(sh);
    }

    // [2] Ball Landing-Zone Marker (cyan/white spot on turf where high lobs will land!)
    {
        Disc lm;
        lm.pos = Vec2(0.0, -9000.0);
        lm.radius = 0.0;
        lm.bCoef = 0.0;
        lm.invMass = 0.0;
        lm.damping = 1.0;
        lm.color = 0x9BF6FF;
        lm.cMask = 0;
        lm.cGroup = 0;
        st->discs.push_back(lm);
    }

    // [3..5] 3 Fading Power-Shot Trail Dots
    for (int i = 0; i < kBallTrailCount; ++i) {
        Disc tr;
        tr.pos = Vec2(0.0, -9000.0);
        tr.radius = 0.0;
        tr.bCoef = 0.0;
        tr.invMass = 0.0;
        tr.damping = 1.0;
        tr.color = 0xFFE699;
        tr.cMask = 0;
        tr.cGroup = 0;
        st->discs.push_back(tr);
    }

    // [6] Off-Screen Official Score Trigger Disc
    {
        Disc trg;
        trg.pos = Vec2(0.0, -9000.0);
        trg.radius = 0.0;
        trg.bCoef = 0.0;
        trg.invMass = 1.0;
        trg.damping = 1.0;
        trg.color = 0xFFFFFF;
        trg.cMask = 0;
        trg.cGroup = 128;
        st->discs.push_back(trg);
    }

    // [7] Red Blocker, [8] Blue Blocker
    for (int i = 0; i < 2; ++i) {
        Disc blk;
        blk.pos = Vec2(i == 0 ? -300.0 : 300.0, 1200.0);
        blk.radius = 0.0;
        blk.bCoef = 0.0;
        blk.invMass = 0.0;
        blk.damping = 0.99;
        blk.color = 0xFFFFFF;
        blk.cMask = (i == 0) ? 2 : 4;
        blk.cGroup = 1;
        st->discs.push_back(blk);
    }

    // [9..12] Ground Goalpost Base Discs
    const Vec2 posts[4] = {
        {-kPitchHalfW, -kGoalHalfW}, {-kPitchHalfW, kGoalHalfW},
        { kPitchHalfW, -kGoalHalfW}, { kPitchHalfW, kGoalHalfW}
    };
    for (const auto& pt : posts) {
        ScreenProj sp = project3D(pt.x, pt.y, 0.0);
        Disc p;
        p.pos = Vec2(sp.sx, sp.sy);
        p.radius = 4.5 * sp.scale;
        p.bCoef = 0.8;
        p.invMass = 0.0;
        p.damping = 0.99;
        p.color = 0xFFFFFF;
        p.cMask = 2 | 4;
        p.cGroup = 32;
        st->discs.push_back(p);
    }

    // [13..16] Corner Flag Tips (at top of 3D flagpoles, wz=26!)
    const Vec2 corners[4] = {
        {-kPitchHalfW, -kPitchHalfH}, {-kPitchHalfW, kPitchHalfH},
        { kPitchHalfW, -kPitchHalfH}, { kPitchHalfW, kPitchHalfH}
    };
    for (const auto& pt : corners) {
        ScreenProj sp = project3D(pt.x, pt.y, 26.0);
        Disc c;
        c.pos = Vec2(sp.sx, sp.sy);
        c.radius = 3.2 * sp.scale;
        c.bCoef = 0.2;
        c.invMass = 0.0;
        c.damping = 1.0;
        c.color = 0xFFD93D;
        c.cMask = 0;
        c.cGroup = 0;
        st->discs.push_back(c);
    }

    // [17..24] Throw-in sideline indicator discs
    const double lineWY[4] = {-kPitchHalfH, -kPitchHalfH, kPitchHalfH, kPitchHalfH};
    for (int i = 0; i < 4; ++i) {
        ScreenProj sp = project3D(-kPitchHalfW, lineWY[i], 0.0);
        for (int end = 0; end < 2; ++end) {
            Disc d;
            d.pos = Vec2(sp.sx, sp.sy);
            d.radius = 0.0;
            d.bCoef = 0.0;
            d.invMass = 0.0;
            d.damping = 1.0;
            d.color = 0xFFFFFF;
            d.cMask = 0;
            d.cGroup = 0;
            st->discs.push_back(d);
        }
    }

    // [25..32] 8 Permanent 4v4 Player Ground Foot-Shadows (always sits at player's feet on turf!)
    for (int i = 0; i < kPlayerVisualSlots; ++i) {
        Disc sh;
        sh.pos = Vec2(0.0, -9000.0);
        sh.radius = 0.0;
        sh.bCoef = 0.0;
        sh.invMass = 0.0;
        sh.damping = 0.965;
        sh.color = 0x35582C;
        sh.cMask = 0;
        sh.cGroup = 0;
        st->discs.push_back(sh);
    }

    // [33..40] 8 Permanent 4v4 Player 2.5D Head Discs (floats right above jersey for 2.5D figure!)
    for (int i = 0; i < kPlayerVisualSlots; ++i) {
        Disc hd;
        hd.pos = Vec2(0.0, -9000.0);
        hd.radius = 0.0;
        hd.bCoef = 0.0;
        hd.invMass = 0.0;
        hd.damping = 0.965;
        hd.color = 0xFDE0C2;
        hd.cMask = 0;
        hd.cGroup = 0;
        st->discs.push_back(hd);
    }

    // [41..46] Goal Celebration Spark Discs
    for (int i = 0; i < kGoalFxCount; ++i) {
        Disc fx;
        fx.pos = Vec2(0.0, -9000.0);
        fx.radius = 0.0;
        fx.bCoef = 0.0;
        fx.invMass = 0.0;
        fx.damping = 0.94;
        fx.color = 0xFFD166;
        fx.cMask = 0;
        fx.cGroup = 0;
        st->discs.push_back(fx);
    }

    // [47..57] Per-Player Private HUD Discs
    for (int i = kHudStamBgL; i <= kHudPowTip; ++i) {
        Disc h;
        h.pos = Vec2(0.0, -9000.0);
        h.radius = 0.0;
        h.bCoef = 0.0;
        h.invMass = 0.0;
        h.damping = 0.965;
        h.color = (i == kHudPowTip) ? 0xFFD166 : 0x1A2128;
        h.cMask = 0;
        h.cGroup = 0;
        st->discs.push_back(h);
    }

    // --- 11. Visual Joints (strength = 0) ---
    auto addVisJoint = [&](uint8_t d0, uint8_t d1, int32_t color) {
        Joint jt;
        jt.d0 = d0;
        jt.d1 = d1;
        jt.minLength = 0.0;
        jt.maxLength = 0.0;
        jt.strength = 0.0;
        jt.color = color;
        st->joints.push_back(jt);
    };

    addVisJoint(17, 18, 0xEC7458);
    addVisJoint(19, 20, 0x48BEF9);
    addVisJoint(21, 22, 0xEC7458);
    addVisJoint(23, 24, 0x48BEF9);

    addVisJoint(kHudStamBgL,  kHudStamBgR,  0x1A2128);
    addVisJoint(kHudStamOkL,  kHudStamOkR,  0x2EE6A6);
    addVisJoint(kHudStamLowL, kHudStamLowR, 0xFF6B35);
    addVisJoint(kHudPowBgL,   kHudPowBgR,   0x1A2128);
    addVisJoint(kHudPowFillL, kHudPowFillR, 0xFFD166);

    st->recompute();
    return st;
}

// ============================================================================
// Server Hook Wiring
// ============================================================================

void RealSoccer25D::attach(HaxballServer& server) {
    server.onPlayerJoin = [this, &server](const Player& p) {
        playerStates[p.id] = PlayerState{};
        server.sendAnnouncement(
            "⚽ Super 2.5D Real Soccer 4v4 | Tap X (off-ball) = Jump | Hold X (off-ball) = 1.5x Sprint | Touch Ball + Hold X = Power Shot",
            0x7BF1A8, 1, 1, p.id
        );
    };

    server.onPlayerLeave = [this, &server](uint32_t pid, const std::string&) {
        auto it = playerStates.find(pid);
        if (it != playerStates.end()) {
            releaseVisualSlot(server, it->second);
            playerStates.erase(it);
        }
    };

    server.onGameStart = [this, &server]() {
        resetMatchState(server, server.getWorld());
    };

    server.onGameStop = [this, &server]() {
        resetMatchState(server, server.getWorld());
    };

    server.onGoal = [this, &server](int scoringTeam) {
        const auto& w = server.getWorld();
        std::string teamStr = (scoringTeam == 1) ? "🔴 RED" : "🔵 BLUE";
        uint32_t col = (scoringTeam == 1) ? 0xFF7B7B : 0x7BB8FF;

        std::ostringstream oss;
        if (lastTouch.playerId != 0 && lastTouch.team == scoringTeam) {
            oss << "⚽ GOAL! " << lastTouch.name << " scores for " << teamStr << "!";
            if (ball.lastShotSpeedKmh >= 18.0) {
                oss << " (" << static_cast<int>(std::round(ball.lastShotSpeedKmh)) << " km/h";
                if (!ball.lastShotTag.empty()) oss << " • " << ball.lastShotTag;
                oss << ")";
            }
            if (prevTouch.playerId != 0 && prevTouch.playerId != lastTouch.playerId &&
                prevTouch.team == scoringTeam && (w.currentTick - prevTouch.frame) < 420) {
                oss << "  🎯 Assist: " << prevTouch.name;
            }
        } else if (lastTouch.playerId != 0) {
            oss << "😱 OWN GOAL by " << lastTouch.name << "! Point to " << teamStr << "!";
        } else {
            oss << "⚽ GOAL for " << teamStr << "!";
        }

        server.sendAnnouncement(oss.str(), col, 1, 2);
        triggerGoalCelebration(server, w, scoringTeam);
    };

    server.onTick = [this, &server](World& world, uint32_t frame) {
        onTick(server, world, frame);
    };

    server.onPlayerChat = [this, &server](const Player& p, const std::string& msg) -> bool {
        if (msg == "!help") {
            server.sendAnnouncement(
                "Commands: !red / !blue / !spec | !start / !stop / !reset | Tap X = Jump, Hold X = Sprint, On Ball + Hold X = Charge Shot",
                0x88CCFF, 0, 1, p.id
            );
            return false;
        }
        if (msg == "!red") {
            server.setPlayerTeam(p.id, 1);
            if (!server.getWorld().hasMatch) server.startGame();
            return false;
        }
        if (msg == "!blue") {
            server.setPlayerTeam(p.id, 2);
            if (!server.getWorld().hasMatch) server.startGame();
            return false;
        }
        if (msg == "!spec") {
            server.setPlayerTeam(p.id, 0);
            return false;
        }
        if (msg == "!start" && p.admin) { server.startGame(); return false; }
        if (msg == "!stop" && p.admin) { server.stopGame(); return false; }
        if (msg == "!reset" && p.admin) { server.stopGame(); server.startGame(); return false; }
        if (msg == "!admin") { server.setPlayerAdmin(p.id, true); return false; }
        return true;
    };
}

const RealSoccer25D::PlayerState* RealSoccer25D::getPlayerState(uint32_t playerId) const {
    auto it = playerStates.find(playerId);
    return (it != playerStates.end()) ? &it->second : nullptr;
}

void RealSoccer25D::resetMatchState(HaxballServer& server, World& world) {
    ball = Ball3D{};
    inPlay = true;
    setPiece = SetPieceType::None;
    setPieceTeam = 0;
    lastTouch = TouchRecord{};
    prevTouch = TouchRecord{};
    goalFxActive = false;
    scoreTriggerResetTicks = 0;

    for (int i = 0; i < kPlayerVisualSlots; ++i) visualSlotOwner[i] = 0;
    for (auto& kv : playerStates) {
        kv.second = PlayerState{};
        hidePlayerHud(server, kv.first, kv.second);
    }

    if (world.hasMatch && world.discs.size() >= kTotalStadiumDiscs) {
        syncBallVisuals(server, world.currentTick, true);
        DiscPropUpdate hide;
        hide.radius = 0.0f;
        hide.x = 0.0f;
        hide.y = -9000.0f;
        hide.xspeed = 0.0f;
        hide.yspeed = 0.0f;
        hide.xgravity = 0.0f;
        hide.ygravity = 0.0f;
        server.setDiscProperties(kBallLandingDisc, false, hide);
        server.setDiscProperties(kScoreTriggerDisc, false, hide);
        for (int i = 0; i < kBallTrailCount; ++i) server.setDiscProperties(kBallTrailStart + i, false, hide);
        for (int i = 0; i < kPlayerVisualSlots; ++i) {
            server.setDiscProperties(kPlayerShadowStart + i, false, hide);
            server.setDiscProperties(kPlayerHeadStart + i, false, hide);
        }
        for (int i = 0; i < kGoalFxCount; ++i) server.setDiscProperties(kGoalFxStart + i, false, hide);
        clearSetPieceBarriers(server, world);
    }
}

void RealSoccer25D::recordTouch(const Player& p, uint32_t frame) {
    if (lastTouch.playerId != p.id) prevTouch = lastTouch;
    lastTouch.playerId = p.id;
    lastTouch.name = p.name;
    lastTouch.team = p.team;
    lastTouch.frame = frame;
}

int RealSoccer25D::allocateVisualSlot(uint32_t playerId) {
    for (int i = 0; i < kPlayerVisualSlots; ++i) if (visualSlotOwner[i] == playerId) return i;
    for (int i = 0; i < kPlayerVisualSlots; ++i) {
        if (visualSlotOwner[i] == 0) {
            visualSlotOwner[i] = playerId;
            return i;
        }
    }
    return -1;
}

void RealSoccer25D::releaseVisualSlot(HaxballServer& server, PlayerState& ps) {
    if (ps.visualSlot >= 0 && ps.visualSlot < kPlayerVisualSlots) {
        int slot = ps.visualSlot;
        visualSlotOwner[slot] = 0;
        ps.visualSlot = -1;
        DiscPropUpdate hide;
        hide.radius = 0.0f;
        hide.x = 0.0f;
        hide.y = -9000.0f;
        hide.xspeed = 0.0f;
        hide.yspeed = 0.0f;
        hide.xgravity = 0.0f;
        hide.ygravity = 0.0f;
        server.setDiscProperties(kPlayerShadowStart + slot, false, hide);
        server.setDiscProperties(kPlayerHeadStart + slot, false, hide);
    }
}

void RealSoccer25D::triggerOfficialGoal(HaxballServer& server, int scoringTeam) {
    DiscPropUpdate trg;
    if (scoringTeam == 1) {
        trg.x = 8990.0f; trg.y = 0.0f; trg.xspeed = 25.0f; trg.yspeed = 0.0f;
    } else {
        trg.x = -8990.0f; trg.y = 0.0f; trg.xspeed = -25.0f; trg.yspeed = 0.0f;
    }
    server.setDiscProperties(kScoreTriggerDisc, false, trg);
    scoreTriggerResetTicks = 3;
}

// ============================================================================
// Main 60Hz Authoritative 3D Tick
// ============================================================================

void RealSoccer25D::onTick(HaxballServer& server, World& world, uint32_t frame) {
    if (!world.hasMatch || world.discs.size() < kTotalStadiumDiscs) {
        lastMatchState = -1;
        return;
    }

    if (scoreTriggerResetTicks > 0) {
        scoreTriggerResetTicks--;
        if (scoreTriggerResetTicks == 0) {
            DiscPropUpdate park;
            park.x = 0.0f; park.y = -9000.0f; park.xspeed = 0.0f; park.yspeed = 0.0f;
            server.setDiscProperties(kScoreTriggerDisc, false, park);
        }
    }

    if (world.matchState == 0 && lastMatchState == 2) {
        ball = Ball3D{};
        inPlay = true;
        setPiece = SetPieceType::None;
        goalFxActive = false;
        clearSetPieceBarriers(server, world);
        syncBallVisuals(server, frame, true);

        DiscPropUpdate hide;
        hide.radius = 0.0f; hide.x = 0.0f; hide.y = -9000.0f; hide.xspeed = 0.0f; hide.yspeed = 0.0f;
        server.setDiscProperties(kBallLandingDisc, false, hide);
        for (int i = 0; i < kBallTrailCount; ++i) server.setDiscProperties(kBallTrailStart + i, false, hide);
        for (int i = 0; i < kGoalFxCount; ++i) server.setDiscProperties(kGoalFxStart + i, false, hide);
        for (auto& kv : playerStates) {
            kv.second.z = 0.0;
            kv.second.vz = 0.0;
            kv.second.jumpingOverBall = false;
            kv.second.mode = ActionMode::Idle;
            kv.second.chargeTicks = 0;
            kv.second.appliedGrav = Vec2(0.0, 0.0);
            kv.second.groundInitialized = false;
        }
    }
    lastMatchState = world.matchState;

    if (world.pauseTickCounter > 0) return;

    updatePlayers(server, world, frame);
    stepBall3D(server, world, frame);
    if (world.matchState == 1 && !ball.inGoalNet) {
        updateSetPieces(server, world, frame);
    }
    if (goalFxActive) {
        updateGoalCelebration(server, frame);
    }
}

// ============================================================================
// Smooth Competitive Player Controller (2.5D Figure + Parabolic Jump + Sprint + Charge Shot)
// ============================================================================

void RealSoccer25D::triggerJump(HaxballServer& server, const Player& player, PlayerState& ps) {
    if (ps.z > 0.1 || ps.jumpCooldown > 0 || ps.stamina < 14.0) return;
    ps.vz = kJumpInitialVz; // Peak z ≈ 48.0 (~0.70s hang time)
    ps.z = 0.5;
    ps.stamina = std::max(0.0, ps.stamina - 14.0);
    ps.staminaRegenDelay = 22;
    ps.jumpCooldown = 14;
    if (ps.stamina <= 0.1) ps.exhausted = true;

    // Set exact parabolic screen velocity & downward ygravity ONCE on takeoff so browser traces
    // a buttery-smooth 60/144fps arc with ZERO per-tick snapping!
    ScreenProj airProj = project3D(ps.wx, ps.wy, ps.z);
    Vec2 screenVel = project3DVel(ps.wx, ps.wy, ps.z, ps.wvx, ps.wvy, ps.vz);
    DiscPropUpdate launch;
    launch.x = static_cast<float>(airProj.sx);
    launch.y = static_cast<float>(airProj.sy);
    launch.xspeed = static_cast<float>(screenVel.x);
    launch.yspeed = static_cast<float>(screenVel.y);
    launch.xgravity = 0.0f;
    launch.ygravity = static_cast<float>(kPlayerGravity * kCamZLift * airProj.scale);
    server.setDiscProperties(static_cast<int32_t>(player.id), true, launch);
    ps.appliedGrav = Vec2(0.0, *launch.ygravity);
}

void RealSoccer25D::releaseChargedShot(HaxballServer& server, World& world, const Player& player, PlayerState& ps, uint32_t frame) {
    Vec2 diff(ball.x - ps.wx, ball.y - ps.wy);
    double dist = diff.length();
    double maxKickDist = kPlayerBaseRadius + kBallBaseRadius + 16.0;
    if (dist > maxKickDist || std::abs(ball.z - ps.z) > 26.0) {
        return;
    }

    double power = std::clamp(static_cast<double>(ps.chargeTicks) / static_cast<double>(kMaxChargeTicks), 0.0, 1.0);
    Vec2 dir = (dist > 1e-4) ? (diff / dist) : ps.lastMoveDir;
    Vec2 moveDir = inputToDir(player.input);
    if (moveDir.lengthSq() > 0.01) {
        Vec2 blended = dir * 0.85 + moveDir * 0.15;
        if (blended.lengthSq() > 1e-6) dir = blended.normalized();
    }

    double shotSpeed = 0.0;
    double shotVz = 0.0;
    bool isAerial = (ps.z >= 5.0);

    if (isAerial) {
        shotSpeed = 6.4 + power * 5.2;
        shotVz = std::clamp(0.45 + power * 1.25 - (ball.z > 28.0 ? 0.95 : 0.0), -1.4, 2.2);
        ball.lastShotTag = (ball.z >= 20.0) ? "Header!" : "Volley!";
    } else if (power < 0.14) {
        shotSpeed = 5.2 + power * 3.5;
        shotVz = 0.30;
        ball.lastShotTag = "";
    } else {
        shotSpeed = 5.4 + power * 6.8;
        shotVz = 0.45 + std::pow(power, 1.32) * 4.55;
        if (power >= 0.88) ball.lastShotTag = "Thunderbolt!";
        else if (power >= 0.68) ball.lastShotTag = "Top Bins!";
        else if (power >= 0.42) ball.lastShotTag = "Power Shot!";
        else ball.lastShotTag = "";
    }

    // Predictable, skill-based Magnus curve spin
    double latVel = dir.x * ps.wvy - dir.y * ps.wvx;
    if (std::abs(latVel) > 0.35 && power > 0.18) {
        ball.spin = std::clamp(latVel * 0.025 * power, -0.065, 0.065);
        ball.spinDir = Vec2(-dir.y, dir.x);
    } else {
        ball.spin = 0.0;
    }

    Vec2 newVel = dir * shotSpeed + Vec2(ps.wvx, ps.wvy) * 0.22;
    ball.vx = newVel.x;
    ball.vy = newVel.y;
    ball.vz = std::max(ball.vz * 0.30, 0.0) + shotVz;
    if (ball.vz > 0.15 && ball.z < 0.2) ball.z = 0.2;
    ball.lastShotSpeedKmh = newVel.length() * 10.5;
    ball.color = (power >= 0.60) ? lerpColor(0xFFFFFF, 0xFFB703, (power - 0.60) / 0.40) : 0xFFFFFF;
    if (power >= 0.55) {
        ball.trailTimer = 36;
        for (int i = 0; i < kBallTrailCount; ++i) ballTrailHistory[i] = {ball.x, ball.y, ball.z};
    }

    if (world.matchState == 0) world.matchState = 1;
    recordTouch(player, frame);
    if (!inPlay && setPiece != SetPieceType::None && player.team == setPieceTeam) {
        inPlay = true;
        setPiece = SetPieceType::None;
        clearSetPieceBarriers(server, world);
    }

    syncBallVisuals(server, frame, true);
}

void RealSoccer25D::updatePlayers(HaxballServer& server, World& world, uint32_t frame) {
    for (const auto& player : world.players) {
        auto& ps = playerStates[player.id];

        if (player.team == 0 || player.discIndex < 0 || player.discIndex >= static_cast<int>(world.discs.size())) {
            releaseVisualSlot(server, ps);
            if (ps.hudVisible) hidePlayerHud(server, player.id, ps);
            ps.mode = ActionMode::Idle;
            ps.chargeTicks = 0;
            ps.z = 0.0;
            ps.vz = 0.0;
            ps.jumpingOverBall = false;
            ps.groundInitialized = false;
            continue;
        }

        const Disc& pDisc = world.discs[player.discIndex];
        Vec2 moveDir = inputToDir(player.input);
        if (moveDir.lengthSq() > 0.01) ps.lastMoveDir = moveDir;

        // Sync true 3D ground coordinates
        if (ps.z <= 0.0) {
            Vec2 curW = unprojectGround(pDisc.pos.x, pDisc.pos.y);
            if (ps.groundInitialized) {
                ps.wvx = curW.x - ps.wx;
                ps.wvy = curW.y - ps.wy;
            } else {
                ps.wvx = 0.0;
                ps.wvy = 0.0;
                ps.groundInitialized = true;
            }
            ps.wx = curW.x;
            ps.wy = curW.y;
        } else {
            // Smooth air momentum (matches browser's damping=0.965)
            ps.wvx = (ps.wvx + moveDir.x * 0.045) * 0.975;
            ps.wvy = (ps.wvy + moveDir.y * 0.045) * 0.975;
            ps.wx = std::clamp(ps.wx + ps.wvx, -kPitchHalfW - 82.0, kPitchHalfW + 82.0);
            ps.wy = std::clamp(ps.wy + ps.wvy, -kPitchHalfH - 40.0, kPitchHalfH + 40.0);
        }

        double distToBall3D = std::hypot(ball.x - ps.wx, ball.y - ps.wy);
        double ballGap = distToBall3D - (kPlayerBaseRadius + kBallBaseRadius);
        bool heightMatch = (ball.z <= ps.z + kStandingHeadZ && ball.z + 11.0 >= ps.z);
        bool inBallControl = (ballGap <= 13.0) && heightMatch;

        bool xNow = (player.input & 16u) != 0;
        bool xPressed = (!ps.prevXHeld && xNow);
        bool xReleased = (ps.prevXHeld && !xNow);
        ps.prevXHeld = xNow;

        if (ps.jumpCooldown > 0) ps.jumpCooldown--;
        if (ps.staminaRegenDelay > 0) ps.staminaRegenDelay--;

        // --- Clean Competitive X-Button State Machine (NO Slide, NO Random Jumps!) ---
        if (xPressed) {
            ps.xHoldTicks = 1;
            if (inBallControl) {
                ps.mode = ActionMode::ChargingShot;
                ps.chargeTicks = 1;
                if (ps.z <= 0.0) {
                    DiscPropUpdate brake;
                    brake.xspeed = static_cast<float>(pDisc.speed.x * 0.80);
                    brake.yspeed = static_cast<float>(pDisc.speed.y * 0.80);
                    server.setDiscProperties(static_cast<int32_t>(player.id), true, brake);
                }
            } else {
                ps.mode = ActionMode::PendingTapOrSprint;
                ps.chargeTicks = 0;
            }
        } else if (xNow) {
            ps.xHoldTicks++;
            if (ps.mode == ActionMode::PendingTapOrSprint) {
                if (ps.xHoldTicks >= 9) {
                    if (!ps.exhausted && ps.stamina > 2.0) {
                        ps.mode = ActionMode::Sprinting;
                    }
                }
            } else if (ps.mode == ActionMode::Sprinting) {
                if (moveDir.lengthSq() > 0.01) {
                    ps.stamina = std::max(0.0, ps.stamina - (26.0 / 60.0));
                    ps.staminaRegenDelay = 22;
                    if (ps.stamina <= 0.05) {
                        ps.exhausted = true;
                        ps.mode = ActionMode::Idle;
                    }
                }
            } else if (ps.mode == ActionMode::ChargingShot) {
                if (ballGap > 28.0 || std::abs(ball.z - ps.z) > 28.0) {
                    ps.mode = ActionMode::Idle;
                    ps.chargeTicks = 0;
                } else {
                    ps.chargeTicks = std::min(ps.chargeTicks + 1, kMaxChargeTicks);
                }
            }
        } else if (xReleased) {
            if (ps.mode == ActionMode::PendingTapOrSprint) {
                // Single tap off-ball -> Jump (NEVER jumps if on the ball!)
                if (ps.xHoldTicks <= 10 && !inBallControl) {
                    triggerJump(server, player, ps);
                }
            } else if (ps.mode == ActionMode::ChargingShot) {
                releaseChargedShot(server, world, player, ps, frame);
            }
            ps.mode = ActionMode::Idle;
            ps.xHoldTicks = 0;
            ps.chargeTicks = 0;
        } else {
            ps.mode = ActionMode::Idle;
            ps.xHoldTicks = 0;
            ps.chargeTicks = 0;
        }

        // --- Stamina Regeneration ---
        if (ps.mode != ActionMode::Sprinting && ps.staminaRegenDelay == 0 && ps.stamina < 100.0) {
            ps.stamina = std::min(100.0, ps.stamina + (20.0 / 60.0));
            if (ps.exhausted && ps.stamina >= 18.0) ps.exhausted = false;
        }

        // --- 3D Jump Integration (Smooth Parabolic ygravity — Zero Snapping!) ---
        bool wasAirborne = (ps.z > 0.0);
        if (ps.z > 0.0 || std::abs(ps.vz) > 1e-4) {
            ps.vz -= kPlayerGravity;
            ps.z += ps.vz;
            if (ps.z <= 0.0) {
                ps.z = 0.0;
                ps.vz = 0.0;
            }
        }

        ps.jumpingOverBall = (ps.z > ball.z + 11.0);

        ScreenProj groundProj = project3D(ps.wx, ps.wy, 0.0);
        ScreenProj airProj = project3D(ps.wx, ps.wy, ps.z);

        if (ps.z > 0.0) {
            // Smooth parabolic sync only every 4 ticks (browser integrates ygravity smoothly between!)
            if (frame % 4 == 0) {
                Vec2 screenVel = project3DVel(ps.wx, ps.wy, ps.z, ps.wvx, ps.wvy, ps.vz);
                DiscPropUpdate lift;
                lift.x = static_cast<float>(airProj.sx);
                lift.y = static_cast<float>(airProj.sy);
                lift.xspeed = static_cast<float>(screenVel.x);
                lift.yspeed = static_cast<float>(screenVel.y);
                lift.xgravity = 0.0f;
                lift.ygravity = static_cast<float>(kPlayerGravity * kCamZLift * airProj.scale);
                lift.radius = static_cast<float>(kPlayerBaseRadius * airProj.scale * (1.0 + ps.z * 0.004));
                server.setDiscProperties(static_cast<int32_t>(player.id), true, lift);
                ps.appliedGrav = Vec2(0.0, *lift.ygravity);
                ps.lastSentRadius = *lift.radius;
            }
        } else {
            if (wasAirborne) {
                Vec2 landVel = project3DVel(ps.wx, ps.wy, 0.0, ps.wvx, ps.wvy, 0.0);
                DiscPropUpdate land;
                land.x = static_cast<float>(groundProj.sx);
                land.y = static_cast<float>(groundProj.sy);
                land.xspeed = static_cast<float>(landVel.x);
                land.yspeed = static_cast<float>(landVel.y);
                land.xgravity = 0.0f;
                land.ygravity = 0.0f;
                land.radius = static_cast<float>(kPlayerBaseRadius * groundProj.scale);
                server.setDiscProperties(static_cast<int32_t>(player.id), true, land);
                ps.appliedGrav = Vec2(0.0, 0.0);
                ps.lastSentRadius = *land.radius;
            }

            // Perspective depth radius scaling
            float desiredR = static_cast<float>(kPlayerBaseRadius * groundProj.scale);
            if (std::abs(desiredR - ps.lastSentRadius) > 0.22f) {
                DiscPropUpdate rp;
                rp.radius = desiredR;
                server.setDiscProperties(static_cast<int32_t>(player.id), true, rp);
                ps.lastSentRadius = desiredR;
            }

            // True 3D-view-compensated ground movement
            constexpr double kBaseAcc = 0.105;
            double speedMult = 1.0;
            if (ps.mode == ActionMode::Sprinting) speedMult = 1.50;
            else if (ps.mode == ActionMode::ChargingShot) speedMult = 0.30;

            Vec2 desiredGrav(0.0, 0.0);
            if (moveDir.lengthSq() > 0.01) {
                double targetAx = moveDir.x * kBaseAcc * speedMult * groundProj.scale;
                double targetAy = moveDir.y * kBaseAcc * speedMult * kCamYTilt * groundProj.scale;
                desiredGrav.x = targetAx - moveDir.x * kBaseAcc;
                desiredGrav.y = targetAy - moveDir.y * kBaseAcc;
            }

            if ((desiredGrav - ps.appliedGrav).lengthSq() > 1e-5) {
                DiscPropUpdate gp;
                gp.xgravity = static_cast<float>(desiredGrav.x);
                gp.ygravity = static_cast<float>(desiredGrav.y);
                server.setDiscProperties(static_cast<int32_t>(player.id), true, gp);
                ps.appliedGrav = desiredGrav;
            }
        }

        // --- Clean Ground Shadow ONLY While Jumping (nothing extra around player on ground!) ---
        if (ps.z > 0.4) {
            if (ps.visualSlot < 0) ps.visualSlot = allocateVisualSlot(player.id);
            if (ps.visualSlot >= 0 && (frame % 3 == 0 || !wasAirborne)) {
                Vec2 shVel = project3DVel(ps.wx, ps.wy, 0.0, ps.wvx, ps.wvy, 0.0);
                DiscPropUpdate sh;
                sh.x = static_cast<float>(groundProj.sx);
                sh.y = static_cast<float>(groundProj.sy);
                sh.xspeed = static_cast<float>(shVel.x);
                sh.yspeed = static_cast<float>(shVel.y);
                sh.radius = static_cast<float>(std::clamp((8.0 - ps.z * 0.07) * groundProj.scale, 4.0, 9.0));
                server.setDiscProperties(kPlayerShadowStart + ps.visualSlot, false, sh);
            }
        } else if (ps.visualSlot >= 0) {
            releaseVisualSlot(server, ps);
        }

        // --- Private Per-Player HUD ---
        updatePlayerHud(server, world, player, ps, frame);
    }
}

// ============================================================================
// TRUE 3D Ball Physics Engine (Parabolic ygravity + Landing Spot Marker + Trail!)
// ============================================================================

void RealSoccer25D::stepBall3D(HaxballServer& server, World& world, uint32_t frame) {
    if (ball.crossbarCooldown > 0) ball.crossbarCooldown--;

    // 1. Magnus Curve Spin
    if (std::abs(ball.spin) > 0.002) {
        ball.vx += ball.spinDir.x * ball.spin;
        ball.vy += ball.spinDir.y * ball.spin;
        ball.spin *= 0.96;
        if (std::abs(ball.spin) <= 0.002) ball.spin = 0.0;
    }

    // 2. Integrate 3D Position & Damping
    double prevX = ball.x;
    ball.x += ball.vx;
    ball.y += ball.vy;
    double horizDamp = (ball.z > 0.5) ? 0.994 : 0.988;
    ball.vx *= horizDamp;
    ball.vy *= horizDamp;

    // 3. Vertical 3D Gravity & Turf Bounce
    bool bounced = false;
    bool landedFlat = false;
    if (ball.z > 0.0 || std::abs(ball.vz) > 1e-4) {
        ball.vz -= kBallGravity;
        ball.z += ball.vz;
        if (ball.z <= 0.0) {
            ball.z = 0.0;
            if (ball.vz < -0.55) {
                ball.vz = -ball.vz * 0.58;
                ball.vx *= 0.93;
                ball.vy *= 0.93;
                bounced = true;
            } else {
                ball.vz = 0.0;
                landedFlat = true;
            }
        }
    }

    // 4. True 3D Ball-vs-Player Collisions
    bool hitPlayer = false;
    for (const auto& p : world.players) {
        if (p.team == 0 || p.discIndex < 0 || p.discIndex >= static_cast<int>(world.discs.size())) continue;
        auto it = playerStates.find(p.id);
        if (it == playerStates.end()) continue;
        const auto& ps = it->second;

        if (ps.z > ball.z + 11.0) continue;        // Player leaped OVER the ball!
        if (ball.z > ps.z + kStandingHeadZ) continue; // Ball flew OVER standing player!

        double dx = ball.x - ps.wx;
        double dy = ball.y - ps.wy;
        double minDist = kPlayerBaseRadius + kBallBaseRadius;
        double distSq = dx * dx + dy * dy;
        if (distSq > 1e-6 && distSq < minDist * minDist) {
            double dist = std::sqrt(distSq);
            double nx = dx / dist, ny = dy / dist;
            double overlap = minDist - dist;
            ball.x += nx * overlap;
            ball.y += ny * overlap;

            double relVn = (ball.vx - ps.wvx) * nx + (ball.vy - ps.wvy) * ny;
            if (relVn < 0.0) {
                ball.vx -= nx * relVn * 1.35;
                ball.vy -= ny * relVn * 1.35;
                if (ps.z > 4.0) {
                    ball.vz = std::clamp(ball.vz * -0.35 + ps.vz * 0.45, -1.5, 2.5);
                    ball.lastShotTag = "Header!";
                }
                hitPlayer = true;
            }

            if (world.matchState == 0) world.matchState = 1;
            recordTouch(p, frame);
            if (!inPlay && setPiece != SetPieceType::None && p.team == setPieceTeam) {
                inPlay = true;
                setPiece = SetPieceType::None;
                clearSetPieceBarriers(server, world);
            }
        }
    }

    // 5. True 3D Goalposts
    bool hitWoodwork = false;
    if (ball.z <= kCrossbarHeight + 4.0) {
        const Vec2 posts[4] = {
            {-kPitchHalfW, -kGoalHalfW}, {-kPitchHalfW, kGoalHalfW},
            { kPitchHalfW, -kGoalHalfW}, { kPitchHalfW, kGoalHalfW}
        };
        for (const auto& pt : posts) {
            double dx = ball.x - pt.x, dy = ball.y - pt.y;
            double minD = 5.0 + kBallBaseRadius;
            double dSq = dx * dx + dy * dy;
            if (dSq > 1e-6 && dSq < minD * minD) {
                double d = std::sqrt(dSq);
                double nx = dx / d, ny = dy / d;
                ball.x += nx * (minD - d);
                ball.y += ny * (minD - d);
                double vn = ball.vx * nx + ball.vy * ny;
                if (vn < 0.0) {
                    ball.vx -= nx * vn * 1.82;
                    ball.vy -= ny * vn * 1.82;
                    hitWoodwork = true;
                }
            }
        }
    }

    // 6. True 3D Crossbar
    if (ball.crossbarCooldown == 0 && std::abs(ball.y) < kGoalHalfW) {
        bool crossedLeft  = (prevX >= -kPitchHalfW && ball.x < -kPitchHalfW) || (std::abs(ball.x + kPitchHalfW) < 7.0 && ball.vx < 0.0);
        bool crossedRight = (prevX <=  kPitchHalfW && ball.x >  kPitchHalfW) || (std::abs(ball.x - kPitchHalfW) < 7.0 && ball.vx > 0.0);
        if ((crossedLeft || crossedRight) && ball.z >= kCrossbarHeight - 6.0 && ball.z <= kCrossbarHeight + 6.0) {
            ball.crossbarCooldown = 20;
            ball.vx = -ball.vx * 0.58;
            ball.vz = std::abs(ball.vz) * 0.45 + 1.8;
            ball.x = std::copysign(kPitchHalfW - 8.0, ball.x);
            ball.color = 0xFFD166;
            hitWoodwork = true;
            server.sendAnnouncement("💥 CLANG! Off the crossbar!", 0xFFD166, 1, 2);
        }
    }

    // 7. True 3D Goal Detection & 3D Net Cage Containment
    if (!ball.inGoalNet && world.matchState == 1 && std::abs(ball.y) < kGoalHalfW) {
        if (ball.x > kPitchHalfW + 6.0 && ball.z < kCrossbarHeight - 2.0) {
            ball.inGoalNet = true;
            triggerOfficialGoal(server, 1);
        } else if (ball.x < -(kPitchHalfW + 6.0) && ball.z < kCrossbarHeight - 2.0) {
            ball.inGoalNet = true;
            triggerOfficialGoal(server, 2);
        }
    }

    if (ball.inGoalNet) {
        double sgn = (ball.x >= 0.0) ? 1.0 : -1.0;
        double maxBackX = kPitchHalfW + kGoalDepth - kBallBaseRadius;
        if (std::abs(ball.x) > maxBackX) {
            ball.x = sgn * maxBackX;
            ball.vx = -ball.vx * 0.28;
            ball.vy *= 0.65;
            hitWoodwork = true;
        }
        if (std::abs(ball.y) > kGoalHalfW - kBallBaseRadius) {
            ball.y = std::copysign(kGoalHalfW - kBallBaseRadius, ball.y);
            ball.vy = -ball.vy * 0.30;
            hitWoodwork = true;
        }
        if (ball.z > kCrossbarHeight - 6.0) {
            ball.z = kCrossbarHeight - 6.0;
            ball.vz = -std::abs(ball.vz) * 0.25;
        }
    } else {
        if (std::abs(ball.x) > kPitchHalfW + 85.0) {
            ball.x = std::copysign(kPitchHalfW + 85.0, ball.x);
            ball.vx = -ball.vx * 0.5;
            hitWoodwork = true;
        }
        if (std::abs(ball.y) > kPitchHalfH + 45.0) {
            ball.y = std::copysign(kPitchHalfH + 45.0, ball.y);
            ball.vy = -ball.vy * 0.5;
            hitWoodwork = true;
        }
    }

    if (std::hypot(ball.vx, ball.vy) < 7.0 && ball.z < 6.0) {
        ball.color = 0xFFFFFF;
    }

    // 8. Power-Shot Trail Dots (3 smooth trailing dots on strong shots!)
    if (ball.trailTimer > 0) {
        ball.trailTimer--;
        if (frame % 2 == 0) {
            for (int i = kBallTrailCount - 1; i > 0; --i) ballTrailHistory[i] = ballTrailHistory[i - 1];
            ballTrailHistory[0] = {ball.x, ball.y, ball.z};
            for (int i = 0; i < kBallTrailCount; ++i) {
                DiscPropUpdate tr;
                if (ball.trailTimer == 0) {
                    tr.radius = 0.0f; tr.x = 0.0f; tr.y = -9000.0f;
                } else {
                    ScreenProj tp = project3D(ballTrailHistory[i].x, ballTrailHistory[i].y, ballTrailHistory[i].z);
                    float fade = static_cast<float>(ball.trailTimer) / 36.0f;
                    tr.x = static_cast<float>(tp.sx);
                    tr.y = static_cast<float>(tp.sy);
                    tr.radius = std::max(0.0f, static_cast<float>((4.4 - i * 1.1) * tp.scale * fade));
                }
                server.setDiscProperties(kBallTrailStart + i, false, tr);
            }
        }
    }

    syncBallVisuals(server, frame, bounced || landedFlat || hitPlayer || hitWoodwork);
}

void RealSoccer25D::syncBallVisuals(HaxballServer& server, uint32_t frame, bool force) {
    // Because we set native damping + exact parabolic ygravity on the ball disc,
    // we only need to send periodic drift-sync every 5 ticks (or immediately on events)!
    if (!force && (frame - ball.lastSyncFrame) < 5) return;
    ball.lastSyncFrame = frame;

    ScreenProj bp3 = project3D(ball.x, ball.y, ball.z);
    Vec2 bVel = project3DVel(ball.x, ball.y, ball.z, ball.vx, ball.vy, ball.vz);

    DiscPropUpdate bp;
    bp.x = static_cast<float>(bp3.sx);
    bp.y = static_cast<float>(bp3.sy);
    bp.xspeed = static_cast<float>(bVel.x);
    bp.yspeed = static_cast<float>(bVel.y);
    bp.damping = (ball.z > 0.5) ? 0.994f : 0.988f;
    bp.xgravity = static_cast<float>(ball.spinDir.x * ball.spin * bp3.scale);
    bp.ygravity = static_cast<float>(
        (ball.z > 0.2 ? (kBallGravity * kCamZLift * bp3.scale) : 0.0) +
        (ball.spinDir.y * ball.spin * kCamYTilt * bp3.scale)
    );
    bp.radius = static_cast<float>(kBallBaseRadius * bp3.scale * (1.0 + ball.z * 0.0042));
    bp.color = (ball.z > 10.0 && ball.color == 0xFFFFFF)
        ? lerpColor(0xFFFFFF, 0xE6F7FF, std::min(ball.z / 55.0, 1.0))
        : ball.color;
    server.setDiscProperties(kBallDisc, false, bp);

    // Ball Ground Shadow (glued cleanly to turf at Z=0!)
    ScreenProj sp3 = project3D(ball.x, ball.y, 0.0);
    Vec2 sVel = project3DVel(ball.x, ball.y, 0.0, ball.vx, ball.vy, 0.0);
    DiscPropUpdate sh;
    sh.x = static_cast<float>(sp3.sx);
    sh.y = static_cast<float>(sp3.sy);
    sh.xspeed = static_cast<float>(sVel.x);
    sh.yspeed = static_cast<float>(sVel.y);
    sh.damping = (ball.z > 0.5) ? 0.994f : 0.988f;
    sh.radius = (ball.z > 0.5)
        ? static_cast<float>(std::clamp((6.2 - ball.z * 0.04) * sp3.scale, 3.0, 7.2))
        : 0.0f;
    server.setDiscProperties(kBallShadowDisc, false, sh);

    // Competitive Landing-Zone Marker for High Lobs (z > 16): shows exact landing spot on turf!
    if (ball.z > 16.0 && !ball.inGoalNet) {
        double disc = ball.vz * ball.vz + 2.0 * kBallGravity * ball.z;
        double tLand = (disc > 0.0) ? ((ball.vz + std::sqrt(disc)) / kBallGravity) : 0.0;
        tLand = std::clamp(tLand, 0.0, 90.0);
        // Geometric sum of damped velocity: (1 - d^t) / (1 - d)
        double geom = (1.0 - std::pow(0.994, tLand)) / (1.0 - 0.994);
        double lx = std::clamp(ball.x + ball.vx * geom, -kPitchHalfW - 40.0, kPitchHalfW + 40.0);
        double ly = std::clamp(ball.y + ball.vy * geom, -kPitchHalfH - 20.0, kPitchHalfH + 20.0);
        ScreenProj lp = project3D(lx, ly, 0.0);
        DiscPropUpdate lm;
        lm.x = static_cast<float>(lp.sx);
        lm.y = static_cast<float>(lp.sy);
        lm.radius = static_cast<float>(3.8 * lp.scale);
        server.setDiscProperties(kBallLandingDisc, false, lm);
        ball.landingMarkerVisible = true;
    } else if (ball.landingMarkerVisible) {
        DiscPropUpdate hide;
        hide.radius = 0.0f; hide.x = 0.0f; hide.y = -9000.0f;
        server.setDiscProperties(kBallLandingDisc, false, hide);
        ball.landingMarkerVisible = false;
    }
}

// ============================================================================
// 4v4 Out-of-Bounds (Throw-Ins, Corners, Goal Kicks)
// ============================================================================

void RealSoccer25D::clearSetPieceBarriers(HaxballServer& server, World& world) {
    DiscPropUpdate parkL, parkR;
    parkL.x = -300.0f; parkL.y = 1200.0f; parkL.radius = 0.0f;
    parkR.x =  300.0f; parkR.y = 1200.0f; parkR.radius = 0.0f;
    server.setDiscProperties(kRedBlockerDisc, false, parkL);
    server.setDiscProperties(kBlueBlockerDisc, false, parkR);

    const double lineWY[4] = {-kPitchHalfH, -kPitchHalfH, kPitchHalfH, kPitchHalfH};
    for (int i = 0; i < 4; ++i) {
        ScreenProj sp = project3D(-kPitchHalfW, lineWY[i], 0.0);
        DiscPropUpdate collapse;
        collapse.x = static_cast<float>(sp.sx);
        collapse.y = static_cast<float>(sp.sy);
        server.setDiscProperties(kThrowLineStart + i * 2 + 1, false, collapse);
    }

    for (const auto& p : world.players) {
        if (p.team == 1 || p.team == 2) {
            DiscPropUpdate restore;
            restore.cGroup = (p.team == 1) ? 2 : 4;
            server.setDiscProperties(static_cast<int32_t>(p.id), true, restore);
        }
    }
}

void RealSoccer25D::updateSetPieces(HaxballServer& server, World& world, uint32_t frame) {
    if (!inPlay) {
        if (frame - setPieceStartFrame > 540) {
            inPlay = true;
            setPiece = SetPieceType::None;
            clearSetPieceBarriers(server, world);
        }
        return;
    }

    bool overBarOut = (std::abs(ball.x) > kPitchHalfW + 8.0 && std::abs(ball.y) <= kGoalHalfW && ball.z >= kCrossbarHeight - 1.0);
    bool endlineOut = (std::abs(ball.x) > kPitchHalfW + 8.0 && std::abs(ball.y) > kGoalHalfW + 2.0);
    bool sidelineOut = (std::abs(ball.y) > kPitchHalfH + 8.0 && std::abs(ball.x) <= kPitchHalfW + 8.0);

    if (!overBarOut && !endlineOut && !sidelineOut) return;

    int lastTeam = (lastTouch.team == 1 || lastTouch.team == 2) ? lastTouch.team : 1;
    inPlay = false;
    setPieceStartFrame = frame;
    ball.z = 0.0;
    ball.vx = ball.vy = ball.vz = 0.0;
    ball.spin = 0.0;

    if (overBarOut || endlineOut) {
        bool leftEnd = (ball.x < 0.0);
        int defendingTeam = leftEnd ? 1 : 2;
        int attackingTeam = leftEnd ? 2 : 1;
        double sgnX = leftEnd ? -1.0 : 1.0;

        if (!overBarOut && lastTeam == defendingTeam) {
            setPiece = SetPieceType::Corner;
            setPieceTeam = attackingTeam;
            double sgnY = (ball.y >= 0.0) ? 1.0 : -1.0;
            setPieceBallPos = Vec2(sgnX * (kPitchHalfW - 12.0), sgnY * (kPitchHalfH - 14.0));

            ScreenProj blkPos = project3D(sgnX * (kPitchHalfW + 20.0), sgnY * (kPitchHalfH + 20.0), 0.0);
            int blockerDisc = (defendingTeam == 1) ? kRedBlockerDisc : kBlueBlockerDisc;
            DiscPropUpdate blk;
            blk.x = static_cast<float>(blkPos.sx);
            blk.y = static_cast<float>(blkPos.sy);
            blk.radius = 200.0f;
            server.setDiscProperties(blockerDisc, false, blk);

            server.sendAnnouncement(
                std::string("🚩 Corner kick for ") + (attackingTeam == 1 ? "Red!" : "Blue!"),
                attackingTeam == 1 ? 0xFF8C8C : 0x8CC4FF, 0, 1
            );
        } else {
            setPiece = SetPieceType::GoalKick;
            setPieceTeam = defendingTeam;
            setPieceBallPos = Vec2(sgnX * (kPitchHalfW - 72.0), 0.0);

            std::string msg = overBarOut
                ? (std::string("📏 Over the crossbar! Goal kick for ") + (defendingTeam == 1 ? "Red!" : "Blue!"))
                : (std::string("🥅 Goal kick for ") + (defendingTeam == 1 ? "Red!" : "Blue!"));
            server.sendAnnouncement(msg, defendingTeam == 1 ? 0xFF8C8C : 0x8CC4FF, 0, 1);
        }
    } else {
        setPiece = SetPieceType::ThrowIn;
        setPieceTeam = (lastTeam == 1) ? 2 : 1;
        bool topSide = (ball.y < 0.0);
        setPieceBallPos = Vec2(std::clamp(ball.x, -kPitchHalfW + 24.0, kPitchHalfW - 24.0), topSide ? -kPitchHalfH : kPitchHalfH);

        int lineIdx = (topSide ? 0 : 2) + (setPieceTeam == 1 ? 0 : 1);
        ScreenProj spR = project3D(kPitchHalfW, topSide ? -kPitchHalfH : kPitchHalfH, 0.0);
        DiscPropUpdate showLine;
        showLine.x = static_cast<float>(spR.sx);
        showLine.y = static_cast<float>(spR.sy);
        server.setDiscProperties(kThrowLineStart + lineIdx * 2 + 1, false, showLine);

        server.sendAnnouncement(
            std::string("🙌 Throw-in for ") + (setPieceTeam == 1 ? "Red!" : "Blue!"),
            setPieceTeam == 1 ? 0xFF8C8C : 0x8CC4FF, 0, 1
        );
    }

    ball.x = setPieceBallPos.x;
    ball.y = setPieceBallPos.y;
    ball.color = (setPieceTeam == 1) ? 0xFFB3B3 : 0xB3D9FF;
    syncBallVisuals(server, frame, true);
}

// ============================================================================
// Private Per-Player HUD (Targeted Packet Type 6)
// ============================================================================

void RealSoccer25D::hidePlayerHud(HaxballServer& server, uint32_t playerId, PlayerState& ps) {
    DiscPropUpdate hide;
    hide.x = 0.0f; hide.y = -9000.0f; hide.xspeed = 0.0f; hide.yspeed = 0.0f; hide.radius = 0.0f;
    for (int d = kHudStamBgL; d <= kHudPowTip; ++d) {
        server.sendDiscPropertiesToPlayer(playerId, d, false, hide);
    }
    ps.hudVisible = false;
    ps.powHudVisible = false;
}

void RealSoccer25D::updatePlayerHud(HaxballServer& server, const World& world, const Player& player, PlayerState& ps, uint32_t frame) {
    uint32_t cadence = (ps.mode == ActionMode::ChargingShot || ps.mode == ActionMode::Sprinting) ? 2u : 4u;
    if (ps.hudVisible && (frame - ps.lastHudFrame) < cadence) return;
    ps.lastHudFrame = frame;
    ps.hudVisible = true;

    const Disc& pDisc = world.discs[player.discIndex];
    const float px = static_cast<float>(pDisc.pos.x);
    const float py = static_cast<float>(pDisc.pos.y);
    const float vx = static_cast<float>(pDisc.speed.x);
    const float vy = static_cast<float>(pDisc.speed.y);

    auto sendPt = [&](int discId, float x, float y, std::optional<float> r = std::nullopt, std::optional<int32_t> col = std::nullopt) {
        DiscPropUpdate u;
        u.x = x; u.y = y; u.xspeed = vx; u.yspeed = vy;
        if (r) u.radius = *r;
        if (col) u.color = *col;
        server.sendDiscPropertiesToPlayer(player.id, discId, false, u);
    };

    auto hidePt = [&](int discId) {
        DiscPropUpdate u;
        u.x = 0.0f; u.y = -9000.0f; u.xspeed = 0.0f; u.yspeed = 0.0f;
        server.sendDiscPropertiesToPlayer(player.id, discId, false, u);
    };

    constexpr float kStamW = 34.0f;
    const float stamY = py + 24.0f;
    const float stamL = px - kStamW * 0.5f;
    const float stamR = px + kStamW * 0.5f;
    const float stamFrac = static_cast<float>(std::clamp(ps.stamina / 100.0, 0.0, 1.0));
    const bool isLow = (ps.exhausted || ps.stamina < 25.0);

    sendPt(kHudStamBgL, stamL, stamY);
    sendPt(kHudStamBgR, stamR, stamY);

    if (!isLow) {
        sendPt(kHudStamOkL, stamL, stamY);
        sendPt(kHudStamOkR, stamL + kStamW * stamFrac, stamY);
        hidePt(kHudStamLowL);
        hidePt(kHudStamLowR);
    } else {
        hidePt(kHudStamOkL);
        hidePt(kHudStamOkR);
        sendPt(kHudStamLowL, stamL, stamY);
        sendPt(kHudStamLowR, stamL + kStamW * stamFrac, stamY);
    }

    if (ps.mode == ActionMode::ChargingShot) {
        constexpr float kPowW = 40.0f;
        const float powY = py + 30.0f;
        const float powL = px - kPowW * 0.5f;
        const float powR = px + kPowW * 0.5f;
        const float powFrac = static_cast<float>(std::clamp(static_cast<double>(ps.chargeTicks) / kMaxChargeTicks, 0.0, 1.0));
        const float tipX = powL + kPowW * powFrac;

        int32_t tipColor = (powFrac < 0.5f)
            ? lerpColor(0x66FF99, 0xFFD166, powFrac * 2.0)
            : lerpColor(0xFFD166, 0xFF3B3B, (powFrac - 0.5) * 2.0);

        sendPt(kHudPowBgL, powL, powY);
        sendPt(kHudPowBgR, powR, powY);
        sendPt(kHudPowFillL, powL, powY);
        sendPt(kHudPowFillR, tipX, powY);
        sendPt(kHudPowTip, tipX, powY, 2.7f, tipColor);
        ps.powHudVisible = true;
    } else if (ps.powHudVisible) {
        DiscPropUpdate hide;
        hide.x = 0.0f; hide.y = -9000.0f; hide.xspeed = 0.0f; hide.yspeed = 0.0f; hide.radius = 0.0f;
        for (int d = kHudPowBgL; d <= kHudPowTip; ++d) {
            server.sendDiscPropertiesToPlayer(player.id, d, false, hide);
        }
        ps.powHudVisible = false;
    }
}

// ============================================================================
// Goal Celebration Spark Burst
// ============================================================================

void RealSoccer25D::triggerGoalCelebration(HaxballServer& server, const World& world, int scoringTeam) {
    goalFxActive = true;
    goalFxStartFrame = world.currentTick;
    goalFxTeam = scoringTeam;
    double sgn = (scoringTeam == 1) ? 1.0 : -1.0;
    double outDir = -sgn;

    int32_t teamCol = (scoringTeam == 1) ? 0xFF4D4D : 0x4DA6FF;
    int32_t goldCol = 0xFFD166;
    int32_t whiteCol = 0xFFFFFF;

    for (int i = 0; i < kGoalFxCount; ++i) {
        double frac = (static_cast<double>(i) / (kGoalFxCount - 1)) * 2.0 - 1.0;
        double angle = frac * 0.9;
        double spd = 5.5 + (i % 2) * 2.2;
        ScreenProj sp = project3D(sgn * (kPitchHalfW + 20.0), frac * 70.0, 26.0);

        DiscPropUpdate fx;
        fx.x = static_cast<float>(sp.sx);
        fx.y = static_cast<float>(sp.sy);
        fx.xspeed = static_cast<float>(outDir * std::cos(angle) * spd);
        fx.yspeed = static_cast<float>(std::sin(angle) * spd * kCamYTilt - 1.2);
        fx.radius = static_cast<float>(7.0 + (i % 2) * 2.5);
        fx.color = (i % 3 == 0) ? teamCol : ((i % 3 == 1) ? goldCol : whiteCol);
        server.setDiscProperties(kGoalFxStart + i, false, fx);
    }
}

void RealSoccer25D::updateGoalCelebration(HaxballServer& server, uint32_t frame) {
    uint32_t elapsed = frame - goalFxStartFrame;
    if (elapsed % 4 != 0) return;

    if (elapsed >= 120) {
        DiscPropUpdate hide;
        hide.radius = 0.0f; hide.x = 0.0f; hide.y = -9000.0f; hide.xspeed = 0.0f; hide.yspeed = 0.0f;
        for (int i = 0; i < kGoalFxCount; ++i) server.setDiscProperties(kGoalFxStart + i, false, hide);
        goalFxActive = false;
        return;
    }

    float t = static_cast<float>(elapsed) / 120.0f;
    for (int i = 0; i < kGoalFxCount; ++i) {
        DiscPropUpdate fx;
        fx.radius = std::max(0.0f, (7.5f + (i % 2) * 2.0f) * (1.0f - t));
        server.setDiscProperties(kGoalFxStart + i, false, fx);
    }
}

} // namespace haxball

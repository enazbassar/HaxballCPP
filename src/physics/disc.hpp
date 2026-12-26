#pragma once

#include "../math/vec2.hpp"
#include "../net/buffer.hpp"
#include <cstdint>

namespace haxball {

// Collision flags
enum CollisionMask : int32_t {
    COLL_BALL    = 1 << 0,  // 1
    COLL_RED     = 1 << 1,  // 2
    COLL_BLUE    = 1 << 2,  // 4
    COLL_RED_KO  = 1 << 3,  // 8
    COLL_BLUE_KO = 1 << 4,  // 16
    COLL_WALL    = 1 << 5,  // 32
    COLL_KICK    = 1 << 6,  // 64
    COLL_SCORE   = 1 << 7,  // 128
    COLL_ALL     = 63
};

struct Disc {
    Vec2 pos{0.0, 0.0};
    Vec2 speed{0.0, 0.0};
    Vec2 gravity{0.0, 0.0};
    double radius = 10.0;
    double bCoef = 0.5;
    double invMass = 1.0;
    double damping = 0.99;
    uint32_t color = 0xFFFFFF;
    int32_t cMask = 63;
    int32_t cGroup = 193; // 1 | 64 | 128
    int32_t playerId = -1;

    bool isImmovable() const { return invMass == 0.0; }

    void applyImpulse(double mag, double dx, double dy) {
        speed.x += mag * dx * invMass;
        speed.y += mag * dy * invMass;
    }

    void deserialize(::BufferReader& sr) {
        pos.x = sr.readF64BE();
        pos.y = sr.readF64BE();
        speed.x = sr.readF64BE();
        speed.y = sr.readF64BE();
        gravity.x = sr.readF64BE();
        gravity.y = sr.readF64BE();
        radius = sr.readF64BE();
        bCoef = sr.readF64BE();
        invMass = sr.readF64BE();
        damping = sr.readF64BE();
        color = sr.readU32BE();
        cMask = sr.readI32BE();
        cGroup = sr.readI32BE();
    }

    void serialize(::BufferWriter& sw) const {
        sw.writeF64BE(pos.x);
        sw.writeF64BE(pos.y);
        sw.writeF64BE(speed.x);
        sw.writeF64BE(speed.y);
        sw.writeF64BE(gravity.x);
        sw.writeF64BE(gravity.y);
        sw.writeF64BE(radius);
        sw.writeF64BE(bCoef);
        sw.writeF64BE(invMass);
        sw.writeF64BE(damping);
        sw.writeU32BE(color);
        sw.writeI32BE(cMask);
        sw.writeI32BE(cGroup);
    }
};

} // namespace haxball

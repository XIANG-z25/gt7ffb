// SPDX-License-Identifier: GPL-2.0-only
// GT7 "Simulator Interface" telemetry packet (UDP, game port 33739 -> client port 33740).
#pragma once
#include <stdint.h>
#include <string.h>
#include <math.h>
#include "salsa20.h"

namespace gt7 {

enum : int {
    OFF_MAGIC = 0x00, OFF_POS = 0x04, OFF_VEL = 0x10, OFF_ROT = 0x1C, OFF_ANGVEL = 0x2C,
    OFF_BODYH = 0x38, OFF_RPM = 0x3C, OFF_IV = 0x40, OFF_SPEED = 0x4C, OFF_PKTID = 0x70,
    OFF_FLAGS = 0x8E, OFF_GEAR = 0x90, OFF_THROTTLE = 0x91, OFF_BRAKE = 0x92,
    OFF_WHEELRPS = 0xA4, OFF_TYRERAD = 0xB4, OFF_SUSP = 0xC4, OFF_CARCODE = 0x124,
    OFF_STEER = 0x128, OFF_SWAY = 0x130, OFF_HEAVE = 0x134, OFF_SURGE = 0x138,
    OFF_FUEL = 0x44, OFF_FUELCAP = 0x48, OFF_BOOST = 0x50, OFF_TYRETEMP = 0x60, OFF_LAP = 0x74, OFF_BESTLAP = 0x78,
    OFF_LASTLAP = 0x7C, OFF_RACEPOS = 0x84, OFF_RPMALERT_MIN = 0x88, OFF_RPMALERT_MAX = 0x8A,
    OFF_CLUTCH = 0xF4,
};
enum : uint16_t { FLAG_IN_GEAR = 1 << 3, FLAG_HANDBRAKE = 1 << 6 };
enum : int { SIZE_A = 0x128, SIZE_B = 0x13C, SIZE_T = 0x158 };
enum : uint32_t { XOR_A = 0xDEADBEAFu, XOR_B = 0xDEADBEEFu, XOR_T = 0x55FABB4Fu };
enum : uint16_t { FLAG_ON_TRACK = 1, FLAG_PAUSED = 2, FLAG_LOADING = 4 };

inline uint32_t XorFor(char hb) { return hb == 'A' ? XOR_A : hb == '~' ? XOR_T : XOR_B; }
inline int SizeFor(char hb) { return hb == 'A' ? SIZE_A : hb == '~' ? SIZE_T : SIZE_B; }

struct Packet {
    char fmt;
    float speed, rpm;
    float vel[3], angVel[3];
    int32_t id;
    uint16_t flags;
    uint8_t gear, throttle, brake;
    float wheelRps[4], tyreRad[4], susp[4];
    int32_t carCode;
    bool hasB;
    float steer, sway, heave, surge;
    float pos[3], fuel, fuelCap, boost, tyreTemp[4], clutch;
    int16_t lap, racePos;
    int32_t bestLapMs, lastLapMs;
    uint16_t rpmAlertMin, rpmAlertMax;
};

inline float F(const uint8_t* p, int o) {
    float f;
    memcpy(&f, p + o, 4);
    return isfinite(f) ? f : 0.0f;
}

inline bool Decrypt(const uint8_t* in, int n, uint8_t* out, char* fmt) {
    struct K { uint32_t x; char f; } ks[3] = {{XOR_B, 'B'}, {XOR_A, 'A'}, {XOR_T, '~'}};
    for (const K& k : ks) {
        if (gt7_decrypt(in, (size_t)n, out, k.x)) { *fmt = k.f; return true; }
    }
    return false;
}

inline void Parse(const uint8_t* d, int n, char fmt, Packet& p) {
    memset(&p, 0, sizeof p);
    p.fmt = fmt;
    for (int i = 0; i < 3; i++) { p.vel[i] = F(d, OFF_VEL + 4 * i); p.angVel[i] = F(d, OFF_ANGVEL + 4 * i); }
    p.rpm = F(d, OFF_RPM);
    p.speed = F(d, OFF_SPEED);
    memcpy(&p.id, d + OFF_PKTID, 4);
    memcpy(&p.flags, d + OFF_FLAGS, 2);
    p.gear = d[OFF_GEAR] & 0x0F;
    p.throttle = d[OFF_THROTTLE];
    p.brake = d[OFF_BRAKE];
    for (int i = 0; i < 4; i++) {
        p.wheelRps[i] = F(d, OFF_WHEELRPS + 4 * i);
        p.tyreRad[i] = F(d, OFF_TYRERAD + 4 * i);
        p.susp[i] = F(d, OFF_SUSP + 4 * i);
    }
    memcpy(&p.carCode, d + OFF_CARCODE, 4);
    for (int i = 0; i < 3; i++) p.pos[i] = F(d, OFF_POS + 4 * i);
    for (int i = 0; i < 4; i++) p.tyreTemp[i] = F(d, OFF_TYRETEMP + 4 * i);
    p.fuel = F(d, OFF_FUEL);
    p.fuelCap = F(d, OFF_FUELCAP);
    p.boost = F(d, OFF_BOOST);
    p.clutch = F(d, OFF_CLUTCH);
    memcpy(&p.lap, d + OFF_LAP, 2);
    memcpy(&p.racePos, d + OFF_RACEPOS, 2);
    memcpy(&p.bestLapMs, d + OFF_BESTLAP, 4);
    memcpy(&p.lastLapMs, d + OFF_LASTLAP, 4);
    memcpy(&p.rpmAlertMin, d + OFF_RPMALERT_MIN, 2);
    memcpy(&p.rpmAlertMax, d + OFF_RPMALERT_MAX, 2);
    if (n >= SIZE_B) {
        p.hasB = true;
        p.steer = F(d, OFF_STEER);
        p.sway = F(d, OFF_SWAY);
        p.heave = F(d, OFF_HEAVE);
        p.surge = F(d, OFF_SURGE);
    }
}

}  // namespace gt7

// SPDX-License-Identifier: GPL-2.0-only
// Finds which joystick axis is the steering wheel by correlating every axis of every joystick with
// GT7's own steering angle from telemetry. Works for any wheel brand and yields the scale
// (radians of in-game steering per normalised axis unit), so no VID/PID or range has to be set.
#pragma once
#include <math.h>
#include <string.h>

struct WheelDetect {
    static const int MAXC = 16 * 6;
    struct Acc {
        int joy, axis;
        double n, sx, sy, sxx, syy, sxy;
    };
    Acc a[MAXC];
    int na = 0;

    struct Result {
        bool ok;
        int joy, axis;
        double scale, offset, r;
    };

    void reset() { na = 0; }

    // x: axis position normalised to -1..1, steer: telemetry steering angle (rad)
    void add(int joy, int axis, double x, double steer) {
        Acc* p = nullptr;
        for (int i = 0; i < na; i++)
            if (a[i].joy == joy && a[i].axis == axis) { p = &a[i]; break; }
        if (!p) {
            if (na >= MAXC) return;
            p = &a[na++];
            memset(p, 0, sizeof *p);
            p->joy = joy;
            p->axis = axis;
        }
        const double k = 0.999;  // forget slowly (~20 s at 50 Hz)
        p->n = p->n * k + 1;
        p->sx = p->sx * k + x;
        p->sy = p->sy * k + steer;
        p->sxx = p->sxx * k + x * x;
        p->syy = p->syy * k + steer * steer;
        p->sxy = p->sxy * k + x * steer;
    }

    // Best axis once the driver has steered enough (steering std > ~6 deg).
    Result best(double minR = 0.95) const {
        Result r = {false, -1, -1, 0, 0, 0};
        double bestAbs = 0;
        for (int i = 0; i < na; i++) {
            const Acc& p = a[i];
            if (p.n < 150) continue;
            double mx = p.sx / p.n, my = p.sy / p.n;
            double vx = p.sxx / p.n - mx * mx, vy = p.syy / p.n - my * my, cov = p.sxy / p.n - mx * my;
            if (vx < 1e-4 || vy < 0.01) continue;
            double rr = cov / sqrt(vx * vy);
            if (fabs(rr) > bestAbs) {
                bestAbs = fabs(rr);
                r.joy = p.joy;
                r.axis = p.axis;
                r.r = rr;
                r.scale = cov / vx;
                r.offset = my - r.scale * mx;
            }
        }
        r.ok = bestAbs >= minR;
        return r;
    }
};

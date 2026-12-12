// SPDX-License-Identifier: GPL-2.0-only
// selftest.exe - checks the wheel auto-detection and the slide-chatter filter
// with synthetic data.
#define _USE_MATH_DEFINES
#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#include "wheeldetect.h"
#include <string.h>
#include "latcomp.h"
#include <stddef.h>

static int fails = 0;
static void Check(bool ok, const char* what) {
    printf("%-58s %s\n", what, ok ? "OK" : "FAIL");
    if (!ok) fails++;
}

// Game force at 50 updates/s through the same 80 Hz smoothing as the DLL, then the chatter filter
// (cap 0.15, 8 Hz). Returns peak-to-peak and mean of the last 0.5 s, and the largest gap between the
// filtered and the unfiltered force.
struct ChatRun { double ppIn, ppOut, meanIn, meanOut, maxDiff; };
static ChatRun RunChatter(double (*game)(int)) {
    ChatterFilter f;
    LP2 smooth;
    const double dt = 0.002;
    double held = 0, mnI = 1e9, mxI = -1e9, mnO = 1e9, mxO = -1e9, sum = 0, sumIn = 0, maxDiff = 0;
    int cnt = 0;
    for (int i = 0; i < 1500; i++) {  // 3 s
        double t = i * dt;
        if (i % 10 == 0) { held = game(i / 10); f.update(held, t); }
        double x = smooth.step(held, 80.0, dt);
        double y = f.step(x, t, 0.15, 8.0, 1.0, dt);
        maxDiff = std::max(maxDiff, fabs(y - x));
        if (t >= 2.5) {
            mnI = std::min(mnI, x); mxI = std::max(mxI, x);
            mnO = std::min(mnO, y); mxO = std::max(mxO, y);
            sum += y; sumIn += x; cnt++;
        }
    }
    return {mxI - mnI, mxO - mnO, sumIn / cnt, sum / cnt, maxDiff};
}
static double GameChatter(int k) {  // slide: around -0.3, jumps of +-0.3 with a 3-4 update pattern
    static const double p[7] = {+0.30, -0.32, +0.35, -0.30, -0.33, +0.28, -0.31};
    return -0.25 + p[k % 7];
}
static double GameRamp(int k) { return std::min(k, 40) * 0.015 * (k < 100 ? 1 : 0.5); }  // turn-in, then a 50 % step
static double GameBumpy(int k) { return 0.2 + 0.015 * sin(k * 1.3) + 0.01 * sin(k * 0.4); }  // normal driving
int main() {
    // joystick 1 axis X is the wheel (720 deg, inverted, 50 ms ahead of the game), joystick 2 has
    // pedals, joystick 3 a noisy axis that loosely follows steering, joystick 1 axis Y is a pedal.
    WheelDetect d;
    const double range = 720.0 * M_PI / 180.0 / 2.0;  // rad per normalised unit
    srand(1);
    double steerHist[8] = {};
    for (int i = 0; i < 1500; i++) {  // 30 s at 50 Hz
        double t = i / 50.0;
        double wheelRad = 1.2 * sin(t * 0.9) + 0.4 * sin(t * 2.7);  // driver input
        double norm = -wheelRad / range;                           // inverted axis
        for (int k = 7; k > 0; k--) steerHist[k] = steerHist[k - 1];
        steerHist[0] = wheelRad;
        double gameSteer = steerHist[3];  // game lags ~60 ms
        double noise = (rand() % 1000 - 500) / 5000.0;
        d.add(1, 0, norm, gameSteer);
        d.add(1, 1, -1.0 + fabs(sin(t * 0.3)), gameSteer);
        d.add(2, 0, sin(t * 1.7), gameSteer);
        d.add(3, 2, 0.3 * norm + noise, gameSteer);
        if (i == 100) Check(!d.best().ok, "no decision before enough samples");
    }
    WheelDetect::Result r = d.best();
    printf("  picked joy %d axis %d r=%.3f scale=%.3f (expect -%.3f)\n", r.joy, r.axis, r.r, r.scale, range);
    Check(r.ok && r.joy == 1 && r.axis == 0, "picks joystick 1 axis X");
    Check(fabs(r.scale + range) < 0.05 * range, "scale and sign within 5%");

    WheelDetect still;
    for (int i = 0; i < 1500; i++) still.add(1, 0, 0.0, 0.0);
    Check(!still.best().ok, "no decision when nobody steers");

    ChatRun a = RunChatter(GameChatter), b = RunChatter(GameRamp), n = RunChatter(GameBumpy);
    printf("  chatter: p-p %.3f -> %.3f, mean %.3f -> %.3f | ramp+step max change %.3f | normal max change %.4f\n",
           a.ppIn, a.ppOut, a.meanIn, a.meanOut, b.maxDiff, n.maxDiff);
    Check(a.ppOut < 0.4 * a.ppIn, "slide chatter cut to under 40 %");
    Check(fabs(a.meanOut - a.meanIn) < 0.02, "slide force average kept");
    Check(b.maxDiff < 0.05, "turn-in ramp and a sudden step stay almost untouched");
    Check(n.maxDiff < 0.005, "normal driving untouched");
    // which parts of the game's rumble the chatter filter leaves alone (kerb_ref 0.30, angles in rad)
    Check(ChatterWeight(0.12, 0.30, 1.15) < 0.01, "kerb at 66 deg keeps the game's rumble");
    Check(ChatterWeight(0.056, 0.30, 0.30) < 0.35, "grass / rough tarmac near centre mostly kept");
    Check(ChatterWeight(0.03, 0.30, 0.30) > 0.99, "smoothest rough surfaces: filter may act");
    Check(ChatterWeight(0.09, 0.30, -1.0) < 0.01, "rough surface, wheel angle unknown: kept");
    Check(ChatterWeight(0.013, 0.30, 0.50) > 0.99, "smooth road: filter may act");
    Check(ChatterWeight(0.013, 0.30, 2.40) > 0.99, "big slide (140 deg, calm suspension): filtered");
    Check(ChatterWeight(0.15, 0.30, 2.40) > 0.99, "big slide over a kerb: still filtered");
    LearnGate lg;
    bool g0 = lg.ok(10.0, false, 0.5), g1 = lg.ok(10.5, true, 0.5), g2 = lg.ok(13.4, false, 0.5),
         g3 = lg.ok(13.6, false, 0.5), g4 = lg.ok(14.0, false, 3.5);
    Check(g0 && !g1 && !g2 && g3, "latency learning pauses 3 s after a slide or spin");
    Check(!g4, "no learning while the wheel is flicked through centre");
    // Latency estimator learned with the physical angle (manual mode, 720 deg), then the wheel is
    // measured as the game's steering angle (auto mode: 431 deg per half range, opposite sign).
    // After rescale the compensation k*lag*wheelSpeed must be the same force, not the opposite.
    PhaseEst pe;
    const double sOld = 360.0 * M_PI / 180.0, sNew = -431.0 * M_PI / 180.0;
    for (int i = 0; i < 3000; i++) {  // 30 s at 100 Hz near centre, force trails the wheel by 50 ms
        double t = i * 0.01, tl = t - 0.05;
        double th = 0.05 * sin(2 * M_PI * 0.7 * t) + 0.03 * sin(2 * M_PI * 1.9 * t);
        double thd = 0.05 * 2 * M_PI * 0.7 * cos(2 * M_PI * 0.7 * t) + 0.03 * 2 * M_PI * 1.9 * cos(2 * M_PI * 1.9 * t);
        double thl = 0.05 * sin(2 * M_PI * 0.7 * tl) + 0.03 * sin(2 * M_PI * 1.9 * tl);
        pe.add(th, thd, 0.88 * thl);
        if (i % 50 == 49) pe.solve();
    }
    printf("  phase estimator: k %.3f lag %.1f ms\n", pe.k, pe.lag * 1000.0);
    // (the phase fit reads k a little low for the faster component: cos(w*lag) ~ 0.83 at 1.9 Hz)
    Check(pe.valid && fabs(pe.k - 0.88) < 0.1 && fabs(pe.lag - 0.05) < 0.006, "latency estimator learns k and lag");
    double normRate = 0.2;  // axis units per second
    double compOld = pe.k * pe.lag * (sOld * normRate);
    pe.rescale(sOld / sNew);
    double compNew = pe.k * pe.lag * (sNew * normRate);
    printf("  manual -> auto measure: k %.3f, comp %.4f -> %.4f\n", pe.k, compOld, compNew);
    Check(pe.k < 0 && fabs(compNew - compOld) < 1e-9, "learned k converts between wheel measures");

    printf(fails ? "\n%d FAILED\n" : "\nALL OK\n", fails);
    return fails ? 1 : 0;
}

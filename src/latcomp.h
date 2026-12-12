// SPDX-License-Identifier: GPL-2.0-only
// Latency compensation: learns how many ms the game's force lags the physical wheel angle
// and how stiff it is around centre, then predicts the force change that is still "in flight".
#pragma once
#include <math.h>
#include <string.h>
#include <algorithm>
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#include "dsp.h"

// Is the game sending a force at all? GT7 sends none while it drives the car itself (rolling start,
// after the finish line, replays); in real driving the force is never exactly 0 for more than ~0.25 s.
struct GameForceGate {
    double lastNZ = -1e9, g = 0;
    bool on = false;
    double step(double t, double raw, double dt) {
        if (fabs(raw) > 1e-4) lastNZ = t;
        on = t - lastNZ < 0.3;
        g = Ema(g, on ? 1.0 : 0.0, dt, 0.08);
        return g;
    }
};

// Filtered wheel speed (rad/s) from the polled angle.
// The compensation is  strength * k * lag * wheelSpeed : for slow steering this equals the force change
// the game will make during its lag (k*(angle now - angle lag ago)), and at higher frequencies it stays
// a pure damper. The angle-difference form turns into a stiff spring around 1/(2*lag) (7-9 Hz), which
// let the wheel shiver on straights with the hands off.
struct WheelRate {
    LP2 lp;
    double prev = 0;
    bool init = false;
    double step(double a, double dt, double hz) {
        if (!init || dt <= 0) {
            prev = a;
            init = true;
            lp.reset(0);
            return 0;
        }
        double v = (a - prev) / dt;
        prev = a;
        return lp.step(v, hz, dt);
    }
};

// Extra damping for quick wheel motion only (high-passed wheel speed): calms the 5-12 Hz shiver a
// hands-off wheel gets from the game's late centring force, while slow steering (< ~2 Hz) stays
// as light as before.
struct ShiverDamp {
    HP1 hp;
    double step(double wheelSpeed, double d, double dt) { return d > 0 ? d * hp.step(wheelSpeed, 3.0, dt) : (hp.step(wheelSpeed, 3.0, dt), 0.0); }
};

// Turns the predicted force change into the added force: soft limit (no flat tops, no hard corners
// when it saturates during quick corrections), faded by the gate, then smoothed.
struct LatComp {
    LP2 lp;
    double step(double u, double cmax, double gate, double dt, double hz = 100.0) {
        double c = cmax > 0 ? cmax * tanh(u / cmax) : 0.0;
        return lp.step(c * gate, hz, dt);
    }
};

// Caps how fast the game's own force may change (full scale per second). Crashes and wall hits
// arrive as 50-70 % steps within one game frame; normal driving stays below ~12 FS/s.
struct SlewLimiter {
    double y = 0;
    bool init = false;
    double step(double x, double rate, double dt) {
        if (!init || rate <= 0) {
            y = x;
            init = true;
            return x;
        }
        double m = rate * dt;
        y += std::clamp(x - y, -m, m);
        return y;
    }
};

// Recent physical wheel angles (rad), ~1 s at 500-1000 Hz.
struct AngleHist {
    static const int N = 1024;
    double t[N], a[N];
    int head = 0, n = 0;

    void push(double tt, double aa) {
        t[head] = tt;
        a[head] = aa;
        head = (head + 1) % N;
        if (n < N) n++;
    }
    double latest() const { return n ? a[(head - 1 + N) % N] : 0.0; }
    // Linear interpolation at time tq (clamped to the stored range).
    double at(double tq) const {
        if (!n) return 0.0;
        int newest = (head - 1 + N) % N;
        if (tq >= t[newest]) return a[newest];
        for (int i = 1; i < n; i++) {
            int j = (head - 1 - i + 2 * N) % N, k = (j + 1) % N;
            if (tq >= t[j]) {
                double d = t[k] - t[j];
                return d > 1e-9 ? a[j] + (a[k] - a[j]) * (tq - t[j]) / d : a[k];
            }
        }
        return a[(head - n + N) % N];
    }
};

// Phase method: near centre, fit  force = k*angle + c*angleRate + b. A force that trails the wheel by L
// shows up as c = -k*L, so L = -c/k is the delay the wheel actually feels (game + emulator + our own
// smoothing when fed with the pre-compensation output). A force that already leads gives L <= 0.
struct PhaseEst {
    double S[10];  // n, x, v, y, xx, xv, vv, xy, vy, yy
    bool valid = false;
    double lag = 0.0, k = 0.0, r2 = 0.0;
    double phase = 0.0;  // last unclamped -c/k in seconds (negative = force leads)
    long adds = 0;

    PhaseEst() { reset(); }
    void reset() {
        memset(S, 0, sizeof S);
        valid = false;
        adds = 0;
    }
    // The wheel angle is now measured in different units (manual <-> auto mode, another detected
    // scale): express k in the new ones and drop the data collected in the old ones.
    void rescale(double f) {
        k *= f;
        memset(S, 0, sizeof S);
        adds = 0;
    }
    void add(double x, double v, double y, double forget = 0.9995) {
        for (double& s : S) s *= forget;
        S[0] += 1; S[1] += x; S[2] += v; S[3] += y;
        S[4] += x * x; S[5] += x * v; S[6] += v * v;
        S[7] += x * y; S[8] += v * y; S[9] += y * y;
        adds++;
    }
    // Call a few times per second.
    void solve() {
        double n = S[0];
        if (n < 300 || adds < 300) return;
        double mx = S[1] / n, mv = S[2] / n, my = S[3] / n;
        double cxx = S[4] / n - mx * mx, cxv = S[5] / n - mx * mv, cvv = S[6] / n - mv * mv;
        double cxy = S[7] / n - mx * my, cvy = S[8] / n - mv * my, cyy = S[9] / n - my * my;
        double det = cxx * cvv - cxv * cxv;
        if (cxx < 1e-5 || cvv < 1e-3 || det <= 1e-12 || cyy < 1e-7) return;
        double kk = (cxy * cvv - cvy * cxv) / det;
        double cc = (cvy * cxx - cxy * cxv) / det;
        double rr = (kk * cxy + cc * cvy) / cyy;
        r2 = rr;
        if (fabs(kk) > 1e-6) phase = -cc / kk;
        if (fabs(kk) < 0.1 || rr < (valid ? 0.2 : 0.3)) return;  // keep the last good values
        double L = std::clamp(-cc / kk, 0.0, 0.15);
        if (!valid) { lag = L; k = kk; valid = true; }
        else { lag += (L - lag) * 0.2; k += (kk - k) * 0.2; }
    }
};

// Which samples PhaseEst may learn from. After a slide, a spin, wheelspin or a lock-up the force follows
// the car rather than the wheel, and flicking the wheel through centre (> 3 rad/s, e.g. catching a
// spin) gives those samples so much weight that one recovery pulled the learned delay from ~50 to 2 ms.
// Call every tick: `unsettled` holds learning off for 3 s after it was last true.
struct LearnGate {
    double calmUntil = -1e9;
    bool ok(double t, bool unsettled, double wheelRate) {
        if (unsettled) calmUntil = t + 3.0;
        return t >= calmUntil && fabs(wheelRate) < 3.0;
    }
};

// When the front tyres are far past their grip (big slides, full lock) GT7 sends a force that jumps
// back and forth by 30-60 % of full scale from one update to the next (20-40 Hz). The second
// difference of successive game updates picks that up while a ramp gives ~0 and a single step only
// a short blip. While it lasts, the part of the force above `hz` is scaled down so the chatter stays
// near `cap` (in |second difference| units, ~4x the swing amplitude); normal driving passes untouched.
struct ChatterFilter {
    double h[3] = {0, 0, 0};
    int n = 0;
    double lastUpd = -1e9, d2 = 0, C = 0, s = 0;
    LP2 lp;
    bool init = false;
    // a new value from the game
    void update(double raw, double t) {
        h[0] = h[1];
        h[1] = h[2];
        h[2] = raw;
        if (n < 3) n++;
        d2 = n >= 3 ? fabs(h[2] - 2.0 * h[1] + h[0]) : 0.0;
        lastUpd = t;
    }
    // w: 0..1 how much the filter may act (lets kerbs through), returns the filtered force
    double step(double x, double t, double cap, double hz, double w, double dt) {
        if (!init) { lp.reset(x); init = true; }
        double xs = lp.step(x, hz, dt);
        C = Ema(C, t - lastUpd < 0.1 ? d2 : 0.0, dt, 0.10);
        double g = (cap > 0 && C > cap) ? cap / C : 1.0;
        double target = std::clamp(w, 0.0, 1.0) * (1.0 - g);
        s = Ema(s, target, dt, target > s ? 0.02 : 0.25);
        return xs + (1.0 - s) * (x - xs);
    }
};

// How much the chatter filter may act (the `w` of ChatterFilter::step), from what the front suspension
// does and how far the wheel is turned. Kerbs, grass, gravel and rough tarmac shake the suspension
// (telemetry "rough" 0.04-0.25 m/s, smooth road under 0.04); in the big slides that make GT7's force
// chatter it stays calm (median 0.013) and the wheel is far round (median ~140 deg, rarely under
// 100 deg). So from rough 0.03 (full at 0.07, with kerb_ref 0.30) the game's own rumble is kept up to
// ~90 deg of wheel angle; past ~125 deg it counts as a slide again.
// absWheel in rad (negative = unknown: texture alone decides).
inline double ChatterWeight(double rough, double kerbRef, double absWheel) {
    double tex = Smooth01((rough / std::max(kerbRef, 0.01) - 0.10) / 0.133);
    double big = absWheel >= 0 ? Smooth01((absWheel - 1.6) / 0.6) : 0.0;
    return 1.0 - tex * (1.0 - big);
}

// Exponentially-forgetting linear regression of force against the angle delayed by each
// candidate lag (0..200 ms); the lag with the best fit is the game's delay, its slope the stiffness.
struct LatEst {
    static const int NK = 21;
    static constexpr double STEP = 0.010;
    double S[NK][6];  // n, sx, sy, sxx, sxy, syy
    double lastT = 0;
    bool valid = false;
    double lag = 0.06, k = 0.0, r2 = 0.0;

    LatEst() { reset(); }
    void reset() {
        memset(S, 0, sizeof S);
        lastT = 0;
        valid = false;
        r2 = 0;
    }
    void add(double t, double force, const AngleHist& h, double tau = 20.0) {
        double w = lastT > 0 ? exp(-std::max(0.0, t - lastT) / tau) : 1.0;
        lastT = t;
        for (int i = 0; i < NK; i++) {
            double x = h.at(t - i * STEP);
            double* s = S[i];
            for (int j = 0; j < 6; j++) s[j] *= w;
            s[0] += 1;
            s[1] += x;
            s[2] += force;
            s[3] += x * x;
            s[4] += x * force;
            s[5] += force * force;
        }
    }
    // Re-evaluates the best lag; call a few times per second.
    void solve() {
        int best = -1;
        double bestR2 = 0, bestSlope = 0;
        for (int i = 0; i < NK; i++) {
            const double* s = S[i];
            double n = s[0];
            if (n < 150) continue;
            double mx = s[1] / n, my = s[2] / n;
            double vx = s[3] / n - mx * mx, vy = s[5] / n - my * my, cov = s[4] / n - mx * my;
            if (vx < 1e-4 || vy < 1e-6) continue;  // needs at least ~0.6 deg of steering activity
            double rr = cov * cov / (vx * vy);
            if (rr > bestR2) { bestR2 = rr; best = i; bestSlope = cov / vx; }
        }
        r2 = bestR2;
        if (best < 0 || bestR2 < 0.25) {
            if (bestR2 < 0.15) valid = false;
            return;
        }
        double L = best * STEP;
        if (!valid) { lag = L; k = bestSlope; valid = true; }
        else { lag += (L - lag) * 0.2; k += (bestSlope - k) * 0.2; }
    }
};

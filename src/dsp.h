// SPDX-License-Identifier: GPL-2.0-only
// Signal processing helpers for gt7ffb.
#pragma once
#include <math.h>
#include <algorithm>
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

// Time-stamped samples of a signal that arrives at ~60 Hz (only on change),
// evaluated at any time with a fixed delay so it can be linearly interpolated.
struct Ring {
    struct S { double t, v; };
    static const int N = 128;
    S b[N];
    int head = 0, n = 0;
    double period = 1.0 / 60.0;  // estimated sample period

    void reset() { head = 0; n = 0; }
    const S& at(int i) const { return b[(head - 1 - i + 2 * N) % N]; }  // i-th newest
    double latest() const { return n ? at(0).v : 0.0; }
    double latestT() const { return n ? at(0).t : -1e9; }

    void push(double t, double v) {
        if (n > 0) {
            double dt = t - at(0).t;
            if (dt > 0.005 && dt < 0.040) period += (dt - period) * 0.05;
        }
        b[head] = {t, v};
        head = (head + 1) % N;
        if (n < N) n++;
    }

    // Value at time (t - delayFrames * period). Between two samples the signal is held
    // and then ramps to the newer sample during the last sample period before it.
    double eval(double t, double delayFrames) const {
        if (!n) return 0.0;
        double tq = t - delayFrames * period;
        if (tq >= at(0).t) return at(0).v;
        for (int i = 0; i < n - 1; i++) {
            const S& s1 = at(i);
            const S& s0 = at(i + 1);
            if (tq >= s0.t) {
                double start = std::max(s0.t, s1.t - period);
                if (tq <= start || s1.t <= start) return s0.v;
                double a = (tq - start) / (s1.t - start);
                return s0.v + (s1.v - s0.v) * a;
            }
        }
        return at(n - 1).v;
    }
};

// Critically damped 2nd-order low-pass (two cascaded 1st-order stages).
struct LP2 {
    double y1 = 0, y2 = 0;
    void reset(double v) { y1 = y2 = v; }
    double step(double x, double hz, double dt) {
        if (hz <= 0) { y1 = y2 = x; return x; }
        double a = 1.0 - exp(-2.0 * M_PI * hz * dt);
        y1 += a * (x - y1);
        y2 += a * (y1 - y2);
        return y2;
    }
};

// 1st-order high-pass.
struct HP1 {
    double y = 0, xp = 0;
    bool init = false;
    void reset() { init = false; y = 0; }
    double step(double x, double hz, double dt) {
        if (!init) { init = true; xp = x; y = 0; return 0; }
        double rc = 1.0 / (2.0 * M_PI * hz);
        double a = rc / (rc + dt);
        y = a * (y + x - xp);
        xp = x;
        return y;
    }
};

inline double SoftClip(double x, double knee) {
    double ax = fabs(x);
    if (knee >= 1.0 || ax <= knee) return x;
    double r = 1.0 - knee;
    double y = knee + r * tanh((ax - knee) / r);
    return x < 0 ? -y : y;
}

inline double Smooth01(double x) {
    x = std::clamp(x, 0.0, 1.0);
    return x * x * (3.0 - 2.0 * x);
}

inline double Ema(double cur, double target, double dt, double tau) {
    return cur + (target - cur) * (1.0 - exp(-dt / tau));
}

// SPDX-License-Identifier: GPL-2.0-only
// replay.exe - replays a recorded logs\rec-*.csv (needs the "wheel" column) through the latency
// compensation and the impact limiter offline.
//   replay.exe rec.csv
// For several settings it prints how far the centre force trails (+) or leads (-) the wheel, whether
// the force damps (+) or feeds (-) a 5-12 Hz shiver of the wheel on straights, how jerky the added
// force is, and how much the impact limiter takes off the game's force steps.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <string>
#include <vector>
#include "latcomp.h"

struct Row { double t, x, raw, wheel, speed, telAge, compRec; int flags; double chat, slip; };

static bool Driving(const Row& r) {
    return (r.flags & 1) && !(r.flags & 6) && r.telAge < 0.25 && !isnan(r.wheel);
}

static double Pct(std::vector<double> v, double q) {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    return v[std::min(v.size() - 1, (size_t)(q * v.size()))];
}

// Least squares  y = a*x + b*v  on band-passed signals.
struct Fit2 {
    double xx = 0, xv = 0, vv = 0, xy = 0, vy = 0;
    void add(double x, double v, double y) { xx += x * x; xv += x * v; vv += v * v; xy += x * y; vy += v * y; }
    double damping() const {
        double det = xx * vv - xv * xv;
        return det > 0 ? (vy * xx - xy * xv) / det : 0;
    }
};

// 5-12 Hz band-pass (difference of two critically damped low-passes).
struct BP {
    LP2 hi, lo;
    double step(double x, double dt) { return hi.step(x, 12, dt) - lo.step(x, 5, dt); }
};

struct Variant {
    const char* name;
    double latcomp, cmax, hz;
    bool velForm;
    double velHz;
    double damp = 0;
};

struct Result { double phase, jerk99, sat, dampGame, dampComp, dampTotal, recRatio, recCorr; };

static double g_gamma = 0.85;  // force curve used in the recorded drive (gt7ffb.ini gamma)

// Centre feel, measured like the wheel feels it: fit  out = k*angle + c*angleRate + b  with a central
// difference for the rate, on the force after the force curve. Returns -c/k (s): + = force trails.
struct CentreJudge {
    std::vector<double> t, a, y;
    double solve() const {
        double S[3][4] = {};
        for (size_t i = 1; i + 1 < t.size(); i++) {
            double dt = t[i + 1] - t[i - 1];
            if (dt <= 0 || dt > 0.05) continue;
            double x[3] = {a[i], (a[i + 1] - a[i - 1]) / dt, 1.0};
            for (int r = 0; r < 3; r++) {
                for (int q = 0; q < 3; q++) S[r][q] += x[r] * x[q];
                S[r][3] += x[r] * y[i];
            }
        }
        for (int col = 0; col < 3; col++) {
            int p = col;
            for (int r = col + 1; r < 3; r++) if (fabs(S[r][col]) > fabs(S[p][col])) p = r;
            for (int q = 0; q < 4; q++) std::swap(S[col][q], S[p][q]);
            if (fabs(S[col][col]) < 1e-12) return 0;
            for (int r = 0; r < 3; r++) {
                if (r == col) continue;
                double f = S[r][col] / S[col][col];
                for (int q = 0; q < 4; q++) S[r][q] -= f * S[col][q];
            }
        }
        double k = S[0][3] / S[0][0], c = S[1][3] / S[1][1];
        return fabs(k) > 1e-6 ? -c / k : 0;
    }
};

// Online run, like the DLL's output thread (at the recording's 100 Hz instead of 500 Hz).
static Result Run(const std::vector<Row>& rows, const Variant& v, bool print) {
    AngleHist h;
    PhaseEst est, judge;
    LearnGate lg;
    GameForceGate gfg;
    LatComp lc;
    WheelRate wr;
    ShiverDamp sd;
    BP bpT, bpG, bpC, bpX;
    Fit2 fG, fC, fT;
    double nextSolve = 0, nextPrint = 0, prevComp = 0, prevT = -1, prevBx = 0;
    long sat = 0, on = 0;
    std::vector<double> jerk;
    CentreJudge cj, cjRec;
    double sRC = 0, sCC = 0, sRR = 0;
    Fit2 fR;
    BP bpR;
    const Row* pr = nullptr;
    double g = 0, wv = 0, comp = 0, shv = 0;
    for (const Row& r : rows) {
        if (isnan(r.wheel)) continue;
        double dt = prevT > 0 ? std::clamp(r.t - prevT, 1e-4, 0.05) : 0.01;
        prevT = r.t;
        // the DLL runs at 500 Hz: step the filters in 2 ms sub-steps between recorded rows
        int sub = pr ? std::max(1, (int)lround(dt / 0.002)) : 1;
        for (int s = 1; s <= sub; s++) {
            double a = (double)s / sub, ts = pr ? pr->t + (r.t - pr->t) * a : r.t;
            double ws = pr ? pr->wheel + (r.wheel - pr->wheel) * a : r.wheel;
            double sdt = dt / sub;
            if (s < sub) h.push(ts, ws);
            g = gfg.step(ts, r.raw, sdt);
            wv = wr.step(ws, sdt, v.velHz);
            double dmp = sd.step(wv, v.damp, sdt);
            if (s < sub && est.valid && v.latcomp > 0 && Driving(r)) {
                double wAng = std::clamp((0.45 - fabs(ws)) / 0.30, 0.0, 1.0);
                double wSpd = std::clamp((r.speed * 3.6 - 20.0) / 20.0, 0.0, 1.0);
                double d = v.velForm ? est.lag * wv : ws - h.at(ts - est.lag);
                comp = lc.step((v.latcomp * est.k * d + dmp) * wAng * wSpd, v.cmax, g, sdt, v.hz);
            } else if (s < sub) {
                comp = lc.step(0, v.cmax, g, sdt, v.hz);
            }
        }
        pr = &r;
        h.push(r.t, r.wheel);
        double rowDt = dt;
        dt /= sub;
        double rate = (r.wheel - h.at(r.t - 0.02)) / 0.02;
        bool ok = Driving(r);
        bool centre = ok && r.speed * 3.6 > 50 && fabs(r.wheel) < 0.07;
        bool settled = lg.ok(r.t, r.chat > 0.1 || r.slip > 0, rate);
        if (centre && gfg.on && settled) est.add(r.wheel, rate, r.x);
        if (r.t >= nextSolve) { nextSolve = r.t + 0.5; est.solve(); }
        double dmpRow = sd.step(wv, v.damp, 0);
        double u = 0;
        if (v.latcomp > 0 && ok && est.valid) {
            double wAng = std::clamp((0.45 - fabs(r.wheel)) / 0.30, 0.0, 1.0);
            double wSpd = std::clamp((r.speed * 3.6 - 20.0) / 20.0, 0.0, 1.0);
            double d = v.velForm ? est.lag * wv : r.wheel - h.at(r.t - est.lag);
            u = (v.latcomp * est.k * d + dmpRow) * wAng * wSpd;
        }
        comp = lc.step(u, v.cmax, g, dt, v.hz);
        // shiver check on straights
        double br = bpR.step(r.compRec, rowDt), bx = bpX.step(r.wheel, rowDt), bg = bpG.step(r.x, rowDt),
               bc = bpC.step(comp, rowDt), bt = bpT.step(r.x + comp, rowDt);
        shv = Ema(shv, bx * bx, rowDt, 0.3);
        double shAmp = sqrt(shv) * 180 / M_PI;  // 5-12 Hz wheel motion, deg rms
        if (ok && gfg.on && r.speed * 3.6 > 80 && fabs(r.wheel) < 0.05 && shAmp > 0.3 && shAmp < 3.0) {
            double bv = (bx - prevBx) / rowDt;
            fG.add(bx, bv, bg);
            fC.add(bx, bv, bc);
            fT.add(bx, bv, bt);
            fR.add(bx, bv, br);
        }
        prevBx = bx;
        if (ok && r.speed * 3.6 > 30 && gfg.on) {
            on++;
            jerk.push_back(fabs(comp - prevComp));
            if (fabs(comp) > 0.9 * v.cmax) sat++;
        }
        prevComp = comp;
        if (ok && gfg.on && r.speed * 3.6 > 50) { sRC += r.compRec * comp; sCC += comp * comp; sRR += r.compRec * r.compRec; }
        if (est.valid && gfg.on && ok && r.speed * 3.6 > 80 && fabs(r.wheel) < 0.07) {
            double tot = r.x + comp;
            cj.t.push_back(r.t);
            cj.a.push_back(r.wheel);
            cj.y.push_back(copysign(pow(fabs(tot), g_gamma), tot));
            double totR = r.x + r.compRec;
            cjRec.t.push_back(r.t);
            cjRec.a.push_back(r.wheel);
            cjRec.y.push_back(copysign(pow(fabs(totR), g_gamma), totR));
        } else if (!cj.t.empty() && cj.t.back() > -1) {
            cj.t.push_back(-1e9);  // break: no central difference across gaps
            cj.a.push_back(0);
            cj.y.push_back(0);
            cjRec.t.push_back(-1e9);
            cjRec.a.push_back(0);
            cjRec.y.push_back(0);
        }
        if (print && r.t >= nextPrint) {
            nextPrint = r.t + 60;
            printf("  t=%7.0f valid=%d lag=%4.0f ms k=%.3f /rad R2=%.2f\n", r.t, est.valid, est.lag * 1000, est.k, est.r2);
        }
    }
    double ph = cj.solve();
    if (print && getenv("JUDGE_DUMP")) {
        FILE* jd = fopen(getenv("JUDGE_DUMP"), "w");
        for (size_t i = 0; i < cjRec.t.size(); i++) fprintf(jd, "%.4f,%.6f,%.5f\n", cjRec.t[i], cjRec.a[i], cjRec.y[i]);
        fclose(jd);
    }
    if (print) printf("  recorded comp (from the DLL) shiver damping %+.4f, recorded output centre %+.0f ms (n=%zu)\n", fR.damping(), cjRec.solve() * 1000, cjRec.t.size());
    return {ph, Pct(jerk, 0.99), on ? (double)sat / on : 0.0, fG.damping(), fC.damping(), fT.damping(),
            sCC > 0 ? sRC / sCC : 0, sCC > 0 && sRR > 0 ? sRC / sqrt(sCC * sRR) : 0};
}

int main(int argc, char** argv) {
    if (argc < 2) { printf("usage: replay rec.csv [gamma]\n"); return 1; }
    if (argc > 2) g_gamma = atof(argv[2]);
    FILE* f = fopen(argv[1], "rb");
    if (!f) { printf("cannot open %s\n", argv[1]); return 1; }
    char line[4096];
    if (!fgets(line, sizeof line, f)) return 1;
    std::vector<std::string> cols;
    for (char* p = strtok(line, ",\r\n"); p; p = strtok(NULL, ",\r\n")) cols.push_back(p);
    auto idx = [&](const char* n) { for (size_t i = 0; i < cols.size(); i++) if (cols[i] == n) return (int)i; return -1; };
    int iT = idx("t"), iMain = idx("main"), iComp = idx("comp"), iRaw = idx("raw"), iW = idx("wheel"), iSp = idx("speed"),
        iFl = idx("flags"), iAge = idx("tel_age"), iChat = idx("chat"), iSlip = idx("slipAmt");
    if (iT < 0 || iMain < 0 || iRaw < 0 || iW < 0 || iSp < 0 || iFl < 0 || iAge < 0) { printf("missing columns (needs wheel)\n"); return 1; }
    std::vector<Row> rows;
    while (fgets(line, sizeof line, f)) {
        std::vector<double> v;
        for (char* p = strtok(line, ",\r\n"); p; p = strtok(NULL, ",\r\n")) v.push_back(strcmp(p, "nan") ? atof(p) : NAN);
        if (v.size() < cols.size()) continue;
        double comp = iComp >= 0 ? v[iComp] : 0.0;
        double m = v[iMain], pre = copysign(pow(fabs(m), 1.0 / g_gamma), m);  // undo the force curve
        rows.push_back({v[iT], pre - comp, v[iRaw], v[iW], v[iSp], v[iAge], comp, (int)v[iFl], iChat >= 0 ? v[iChat] : 0.0,
                        iSlip >= 0 ? v[iSlip] : 0.0});
    }
    fclose(f);
    printf("%zu rows\nestimator (fed with the output before compensation):\n", rows.size());
    Run(rows, {"", 0, 0.12, 35, false, 30}, true);

    Variant vs[] = {
        {"none", 0.0, 0.12, 100, true, 30, 0},
        {"as run: 2.0, speed 30Hz", 2.0, 0.12, 100, true, 30, 0},
        {"v6 2.0, speed 15Hz", 2.0, 0.12, 100, true, 15, 0},
        {"v6 1.9, speed 15Hz", 1.9, 0.12, 100, true, 15, 0},
        {"v6 1.8, speed 15Hz", 1.8, 0.12, 100, true, 15, 0},
        {"v6 1.7, speed 15Hz", 1.7, 0.12, 100, true, 15, 0},
        {"v6 1.6, speed 15Hz", 1.6, 0.12, 100, true, 15, 0},
        {"drive6 cfg: 1.8, 30Hz, damp .05", 1.8, 0.12, 100, true, 30, 0.05},    };
    printf("\n%-36s %7s %9s %9s %9s %9s %8s\n", "latency compensation", "centre", "shiver:", "", "", "jerk p99", "near max");
    printf("%-36s %7s %9s %9s %9s %9s %8s\n", "", "ms", "game", "comp", "total", "%FS/10ms", "% time");
    for (const Variant& v : vs) {
        Result r = Run(rows, v, false);
        printf("%-36s %+7.0f %+9.4f %+9.4f %+9.4f %9.2f %8.2f   recorded/replayed comp %.2f (corr %.2f)\n", v.name, r.phase * 1000,
               r.dampGame, r.dampComp, r.dampTotal, r.jerk99 * 100, r.sat * 100, r.recRatio, r.recCorr);
    }
    printf("(shiver: damping of a 5-12 Hz wheel shiver on straights, FS per rad/s; + = calms it, - = feeds it)\n");

    // impact limiter on the game's force
    printf("\nimpact limiter (game force, after smoothing):\n");
    double rates[] = {10, 15, 20, 30};
    for (double rate : rates) {
        SlewLimiter sl;
        double prevT = -1, maxCut = 0;
        long eng = 0, drv = 0;
        std::vector<double> steps;
        double prevY = 0;
        for (const Row& r : rows) {
            double dt = prevT > 0 ? std::clamp(r.t - prevT, 1e-4, 0.05) : 0.01;
            prevT = r.t;
            double y = sl.step(r.x, rate, dt);
            if ((r.flags & 1) && r.speed > 3) {
                drv++;
                if (fabs(y - r.x) > 0.02) eng++;
                maxCut = std::max(maxCut, fabs(y - r.x));
                steps.push_back(fabs(y - prevY));
            }
            prevY = y;
        }
        printf("  %2.0f FS/s: active (>2%%FS) %.2f%% of driving, biggest cut %.0f%%FS, largest 10ms step %.1f%%FS\n", rate,
               100.0 * eng / std::max(1L, drv), maxCut * 100, Pct(steps, 1.0) * 100);
    }
    return 0;
}

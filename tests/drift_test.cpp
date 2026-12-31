// Simule deux horloges différentes, avec retards irréguliers du Bluetooth, et compare avec l'ancienne lecture.
#include "../src/drift.h"
#include <cstdio>
#include <random>
static int fails = 0;
static void check(bool ok, const char* m) { std::printf("%s %s\n", ok ? "ok   :" : "ECHEC:", m); if (!ok) ++fails; }

struct Res { unsigned drop; double maxJump; double maxFill, minFill; };
// ppm : écart d'horloge ; jitter : retard aléatoire des lectures (s)
static Res sim(double ppm, double outRate, size_t inChunk, size_t outChunk, size_t reserve, double jitter, double secs, bool old, double stallAt = -1) {
    Ring r(48000); DriftReader d; d.prepare(&r, 48000 / outRate, reserve, outRate);
    std::mt19937 g(1); std::uniform_real_distribution<double> U(0, 1);
    std::vector<float> in(inChunk), out(outChunk);
    double tIn = 0, tOut = 0.0013, nextOut = tOut; double ph = 0, w = 2 * M_PI * 440 / 48000;
    Res R{0, 0, 0, 1e9}; float prev = 0; size_t k = 0;
    while (tIn < secs) {
        if (tIn <= nextOut) {
            for (auto& x : in) { x = 0.5f * (float)std::sin(ph); ph += w; }
            r.push(in.data(), inChunk);
            tIn += inChunk / 48000.0;
        } else {
            if (old) {   // algorithme de la 2.5.1
                if (r.size() > 672) r.skip(r.size() - 192);
                size_t got = r.pop(out.data(), outChunk);
                for (size_t i = got; i < outChunk; ++i) out[i] = 0;
                if (got < outChunk && tOut > 1) R.drop++;
            } else d.render(out.data(), outChunk);
            if (tOut > 3) {
                for (float x : out) { R.maxJump = std::max(R.maxJump, (double)std::fabs(x - prev)); prev = x; }
                R.maxFill = std::max(R.maxFill, (double)r.size()); R.minFill = std::min(R.minFill, (double)r.size());
            } else prev = out.back();
            tOut += outChunk / (outRate * (1 + ppm * 1e-6)); ++k;
            nextOut = tOut + U(g) * jitter;
            if (stallAt > 0 && tOut > stallAt) { nextOut += 0.4; tOut += 0.4; stallAt = -1; }
        }
    }
    if (!old) R.drop = d.dropouts();
    return R;
}
int main() {
    double legit = 0.5 * 2 * M_PI * 440 / 44100 * 1.05;   // pente maximale normale de la sinusoïde
    for (double rate : {48000.0, 44100.0}) for (double ppm : {-300.0, -50.0, 0.0, 50.0, 300.0}) for (size_t oc : {128, 512, 1024}) {
        Res a = sim(ppm, rate, 128, oc, 960, 0.008, 600, false);
        char m[200]; snprintf(m, sizeof m, "BT %.0f Hz %+.0f ppm bloc %zu : %u coupure, saut max %.4f, file %.0f-%.0f", rate, ppm, oc, a.drop, a.maxJump, a.minFill, a.maxFill);
        check(a.drop == 0 && a.maxJump < legit, m);
    }
    for (double ppm : {0.0, 80.0, -80.0}) {
        Res a = sim(ppm, 48000, 128, 256, 512, 0.002, 600, false);
        char m[200]; snprintf(m, sizeof m, "micro virtuel %+.0f ppm : %u coupure, saut %.4f", ppm, a.drop, a.maxJump); check(a.drop == 0 && a.maxJump < legit, m);
    }
    { Res a = sim(0, 48000, 128, 128, 160, 0.0005, 600, false); char m[200]; snprintf(m, sizeof m, "M2 meme horloge : %u coupure, file %.0f-%.0f", a.drop, a.minFill, a.maxFill); check(a.drop == 0 && a.maxJump < legit, m); }
    { Res a = sim(50, 48000, 128, 512, 960, 0.008, 60, false, 20); char m[200]; snprintf(m, sizeof m, "blocage de 400 ms puis reprise : saut max %.4f, file finale max %.0f", a.maxJump, a.maxFill); check(a.maxJump < 0.06, m); }
    for (size_t oc : {128, 512}) { Res a = sim(50, 48000, 128, oc, 0, 0.008, 60, true); std::printf("ancien 2.5.1, bloc %zu : %u coupures en 60 s, saut max %.3f\n", oc, a.drop, a.maxJump); }
    std::printf(fails ? "%d echec(s)\n" : "Tous les tests passent\n", fails); return fails;
}

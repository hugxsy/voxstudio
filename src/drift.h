// Vox Studio - lecture d'une file audio entre deux horloges indépendantes
// (carte son -> écouteurs Bluetooth, carte son -> micro virtuel).
// Deux appareils ne tournent jamais exactement à la même vitesse : sans correction, la file se vide
// ou déborde peu à peu, ce qui s'entend comme des craquements. On ajuste la vitesse de lecture de façon
// inaudible (0,3 % au plus) pour garder une réserve constante, avec des fondus si la file se vide quand même.
#pragma once
#include "ring.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <vector>

class DriftReader {
public:
    // nominal : échantillons lus par échantillon produit (48000 / taux de la sortie)
    // reserve : échantillons à garder en file après chaque lecture
    void prepare(Ring* ring, double nominal, size_t reserve, double outRate) {
        ring_ = ring; nominal_ = nominal; reserve_ = (double)reserve; outRate_ = outRate;
        tmp_.assign(16384, 0.0f);
        fresh_ = true; primed_ = false; dropouts_ = 0;
        env_ = 0; hold_ = 0; resetHistory();
    }
    // Aucune allocation ni verrou : appelable depuis le fil audio
    void render(float* out, size_t n) {
        while (n > 0) { size_t k = std::min<size_t>(n, 2048); block(out, k); out += k; n -= k; }
    }
    unsigned dropouts() const { return dropouts_.load(std::memory_order_relaxed); }
    double correction() const { return corr_; }

private:
    void resetHistory() { h_[0] = h_[1] = h_[2] = h_[3] = 0; frac_ = 0; fill_ = reserve_; corr_ = 0; draining_ = false; }

    void block(float* out, size_t n) {
        const float fade = 1.0f / 240.0f;   // 5 ms
        if (fresh_) { ring_->skip(ring_->size()); fresh_ = false; }   // rien de périmé au démarrage
        size_t want = (size_t)std::ceil(n * nominal_ * 1.004) + 4;
        if (!primed_) {
            size_t need = want + (size_t)reserve_, have = ring_->size();
            if (have < need) { for (size_t i = 0; i < n; ++i) { hold_ *= 0.98f; out[i] = hold_; } return; }
            if (have > need) ring_->skip(have - need);
            resetHistory(); primed_ = true; env_ = 0;
        }
        double after = (double)ring_->size() - n * nominal_;
        double a = std::min(1.0, n / outRate_);                       // lissage sur environ 1 s
        fill_ += (after - fill_) * a;
        corr_ = std::max(-0.003, std::min(0.003, (fill_ - reserve_) / (48000.0 * 6.0)));
        if (after > reserve_ + 7200) draining_ = true;                // gros retard (150 ms) : saut propre, entre deux fondus
        double step = nominal_ * (1.0 + corr_);
        size_t take = (size_t)(frac_ + step * n);
        size_t got = ring_->pop(tmp_.data(), std::min(take, tmp_.size()));
        size_t used = 0;
        bool dry = false;
        for (size_t i = 0; i < n; ++i) {
            frac_ += step;
            while (frac_ >= 1.0) {
                frac_ -= 1.0;
                h_[0] = h_[1]; h_[1] = h_[2]; h_[2] = h_[3];
                if (used < got) h_[3] = tmp_[used++]; else if (used >= take) h_[3] = h_[2]; else { dry = true; h_[3] = h_[2]; }
            }
            if (dry) { hold_ *= 0.98f; out[i] = hold_; continue; }    // file vide : extinction douce, pas de claquement
            float f = (float)frac_;
            float c1 = 0.5f * (h_[2] - h_[0]), c2 = h_[0] - 2.5f * h_[1] + 2.0f * h_[2] - 0.5f * h_[3],
                  c3 = 0.5f * (h_[3] - h_[0]) + 1.5f * (h_[1] - h_[2]);
            float v = ((c3 * f + c2) * f + c1) * f + h_[1];
            env_ = draining_ ? std::max(0.0f, env_ - fade) : std::min(1.0f, env_ + fade);
            out[i] = hold_ = v * env_;
        }
        if (dry) { primed_ = false; dropouts_.fetch_add(1, std::memory_order_relaxed); }
        else if (draining_ && env_ <= 0) { primed_ = false; draining_ = false; }
    }

    Ring* ring_ = nullptr;
    double nominal_ = 1, reserve_ = 0, outRate_ = 48000, frac_ = 0, fill_ = 0, corr_ = 0;
    float h_[4] = {0, 0, 0, 0}, env_ = 0, hold_ = 0;
    bool fresh_ = true, primed_ = false, draining_ = false;
    std::atomic<unsigned> dropouts_{0};
    std::vector<float> tmp_;
};

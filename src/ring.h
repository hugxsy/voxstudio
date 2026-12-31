// Vox Studio - file circulaire audio
#pragma once
#include <atomic>
#include <vector>
#include <cstddef>

// File circulaire lock-free (1 producteur, 1 consommateur)
class Ring {
public:
    explicit Ring(size_t cap = 48000) : buf_(cap), cap_(cap) {}
    size_t size() const { return w_.load(std::memory_order_acquire) - r_.load(std::memory_order_acquire); }
    void push(const float* d, size_t n) {
        size_t w = w_.load(std::memory_order_relaxed), r = r_.load(std::memory_order_acquire);
        if (n > cap_ - (w - r)) n = cap_ - (w - r); // plein : on perd l'excédent
        for (size_t i = 0; i < n; ++i) buf_[(w + i) % cap_] = d[i];
        w_.store(w + n, std::memory_order_release);
    }
    size_t pop(float* d, size_t n) {
        size_t r = r_.load(std::memory_order_relaxed), w = w_.load(std::memory_order_acquire);
        if (n > w - r) n = w - r;
        for (size_t i = 0; i < n; ++i) d[i] = buf_[(r + i) % cap_];
        r_.store(r + n, std::memory_order_release);
        return n;
    }
    void skip(size_t n) {
        size_t r = r_.load(std::memory_order_relaxed), w = w_.load(std::memory_order_acquire);
        if (n > w - r) n = w - r;
        r_.store(r + n, std::memory_order_release);
    }
    void clear() { r_.store(w_.load()); }
private:
    std::vector<float> buf_;
    size_t cap_;
    std::atomic<size_t> w_{0}, r_{0};
};


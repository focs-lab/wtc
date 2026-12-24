// A ring for one producer and one consumer.
#pragma once
#include <atomic>
#include <cstdio>
#include <mutex>
#include <thread>

template <class T, unsigned N> class Ring {
    T b_[N];
    std::atomic<unsigned> h_{0}, t_{0};

public:
    bool push(const T& x) {
        const unsigned h = h_.load(std::memory_order_relaxed);
        if (h - t_.load(std::memory_order_acquire) == N) return false;
        b_[h % N] = x;
        h_.store(h + 1, std::memory_order_release);
        return true;
    }
    bool empty() const {
        return t_.load(std::memory_order_acquire) == h_.load(std::memory_order_acquire);
    }
    bool pop(T& x) {
        const unsigned t = t_.load(std::memory_order_relaxed);
        if (t == h_.load(std::memory_order_acquire)) return false;
        x = b_[t % N];
        t_.store(t + 1, std::memory_order_release);
        return true;
    }
};

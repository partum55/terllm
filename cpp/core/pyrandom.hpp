// CPython's random.Random (3.12): Mersenne Twister seeded like Random(int) / Random(str), with random(), getrandbits(), _randbelow(), randrange(),
// randint(), choice(), shuffle() and sample() consuming exactly the same 32-bit words. Corpora built from the same seeds match Python's.
#pragma once
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

#include "hash.hpp"

namespace terllm {

class PyRandom {
public:
    explicit PyRandom(uint64_t seed) { seed_key({(uint32_t)seed, (uint32_t)(seed >> 32)}, seed >> 32 ? 2 : 1); }
    explicit PyRandom(const std::string& seed) {                                         // Random(str): int.from_bytes(s + sha512(s), "big")
        auto d = sha512(seed);
        std::string b = seed + std::string((const char*)d.data(), 64);
        std::vector<uint32_t> key((b.size() + 3) / 4, 0);
        for (size_t i = 0; i < b.size(); i++) key[i / 4] |= (uint32_t)(uint8_t)b[b.size() - 1 - i] << (8 * (i % 4));
        while (key.size() > 1 && key.back() == 0) key.pop_back();
        seed_key(key, key.size());
    }

    uint32_t next32() {
        if (index_ >= N) generate();
        uint32_t y = mt_[index_++];
        y ^= y >> 11;
        y ^= (y << 7) & 0x9d2c5680U;
        y ^= (y << 15) & 0xefc60000U;
        y ^= y >> 18;
        return y;
    }
    double random() {
        uint32_t a = next32() >> 5, b = next32() >> 6;
        return (a * 67108864.0 + b) * (1.0 / 9007199254740992.0);
    }
    uint64_t getrandbits(int k) {                                                        // 0 <= k <= 64
        if (k == 0) return 0;
        if (k <= 32) return next32() >> (32 - k);
        uint64_t lo = next32(), hi = next32();
        if (k - 32 < 32) hi >>= (32 - (k - 32));
        return lo | (hi << 32);
    }
    uint64_t randbelow(uint64_t n) {                                                     // _randbelow_with_getrandbits
        int k = 0;
        for (uint64_t t = n; t; t >>= 1) k++;
        uint64_t r = getrandbits(k);
        while (r >= n) r = getrandbits(k);
        return r;
    }
    long randrange(long n) {
        if (n <= 0) throw std::invalid_argument("empty range for randrange()");
        return (long)randbelow(n);
    }
    long randrange(long a, long b) {
        if (b <= a) throw std::invalid_argument("empty range for randrange()");
        return a + (long)randbelow(b - a);
    }
    long randint(long a, long b) { return randrange(a, b + 1); }
    template <class V> auto& choice(V& v) {
        if (v.empty()) throw std::out_of_range("Cannot choose from an empty sequence");
        return v[randbelow(v.size())];
    }
    template <class V> void shuffle(V& x) {
        for (size_t i = x.size(); i-- > 1;) std::swap(x[i], x[randbelow(i + 1)]);
    }
    template <class T> std::vector<T> sample(const std::vector<T>& population, size_t k) {
        size_t n = population.size();
        if (k > n) throw std::invalid_argument("Sample larger than population or is negative");
        std::vector<T> result;
        size_t setsize = 21;
        if (k > 5) setsize += (size_t)std::pow(4.0, std::ceil(std::log((double)(k * 3)) / std::log(4.0)));
        if (n <= setsize) {
            std::vector<T> pool = population;
            for (size_t i = 0; i < k; i++) {
                size_t j = randbelow(n - i);
                result.push_back(pool[j]);
                pool[j] = pool[n - i - 1];
            }
        } else {
            std::vector<bool> selected(n, false);
            for (size_t i = 0; i < k; i++) {
                size_t j = randbelow(n);
                while (selected[j]) j = randbelow(n);
                selected[j] = true;
                result.push_back(population[j]);
            }
        }
        return result;
    }

private:
    static constexpr int N = 624, M = 397;
    uint32_t mt_[N];
    int index_ = N;

    void init_genrand(uint32_t s) {
        mt_[0] = s;
        for (int i = 1; i < N; i++) mt_[i] = 1812433253U * (mt_[i - 1] ^ (mt_[i - 1] >> 30)) + i;
    }
    void seed_key(const std::vector<uint32_t>& key, size_t len) {                        // init_by_array
        init_genrand(19650218U);
        size_t i = 1, j = 0;
        for (size_t k = N > len ? N : len; k; k--) {
            mt_[i] = (mt_[i] ^ ((mt_[i - 1] ^ (mt_[i - 1] >> 30)) * 1664525U)) + key[j] + (uint32_t)j;
            i++; j++;
            if (i >= N) { mt_[0] = mt_[N - 1]; i = 1; }
            if (j >= len) j = 0;
        }
        for (size_t k = N - 1; k; k--) {
            mt_[i] = (mt_[i] ^ ((mt_[i - 1] ^ (mt_[i - 1] >> 30)) * 1566083941U)) - (uint32_t)i;
            i++;
            if (i >= N) { mt_[0] = mt_[N - 1]; i = 1; }
        }
        mt_[0] = 0x80000000U;
        index_ = N;
    }
    void generate() {
        for (int kk = 0; kk < N; kk++) {
            uint32_t y = (mt_[kk] & 0x80000000U) | (mt_[(kk + 1) % N] & 0x7fffffffU);
            mt_[kk] = mt_[(kk + M) % N] ^ (y >> 1) ^ ((y & 1U) ? 0x9908b0dfU : 0U);
        }
        index_ = 0;
    }
};

}  // namespace terllm

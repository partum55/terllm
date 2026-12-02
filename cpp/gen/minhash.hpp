// datasketch 2.0 MinHash (num_perm=64, seed=1, scheme affine32) and the band index of MinHashLSH(threshold=0.88): b=4 bands of r=16 values.
// query() is true iff any band of the signature equals a band already inserted (datasketch returns exactly those candidates, without checking Jaccard).
#pragma once
#include <array>
#include <cstdint>
#include <set>
#include <string>

#include "hash.hpp"
#include "minhash_perm.hpp"

namespace terllm {

struct MinHash {
    std::array<uint32_t, 64> hv;
    MinHash() { hv.fill(0xFFFFFFFFu); }
    void update(const std::string& b) {
        auto d = sha1_digest(b);
        uint32_t h = d[0] | (d[1] << 8) | (d[2] << 16) | ((uint32_t)d[3] << 24);        // sha1_hash32: first 4 bytes, little-endian
        h ^= h >> 16; h *= 0x85EBCA6Bu; h ^= h >> 13; h *= 0xC2B2AE35u; h ^= h >> 16;      // MurmurHash3 finalizer
        for (int k = 0; k < 64; k++) hv[k] = std::min<uint32_t>(hv[k], MINHASH_A[k] * h + MINHASH_B[k]);
    }
};

class LshIndex {
public:
    bool query(const MinHash& m) const {
        for (int b = 0; b < 4; b++) if (tables_[b].count(band(m, b))) return true;
        return false;
    }
    void insert(const MinHash& m) { for (int b = 0; b < 4; b++) tables_[b].insert(band(m, b)); }

private:
    using Band = std::array<uint32_t, 16>;
    static Band band(const MinHash& m, int b) {
        Band out;
        for (int i = 0; i < 16; i++) out[i] = m.hv[b * 16 + i];
        return out;
    }
    std::set<Band> tables_[4];
};

}  // namespace terllm

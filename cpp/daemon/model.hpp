// llama.cpp in the daemon's process: greedy continuation of a prompt with per-token probabilities and KV-cache reuse across calls.
#pragma once
#include <atomic>
#include <mutex>
#include <string>
#include <vector>

#include "policy.hpp"

struct llama_model;
struct llama_context;
struct llama_vocab;

namespace terllm {

class Model {
public:
    Model(const std::string& path, int threads);
    ~Model();
    Model(const Model&) = delete;
    Model& operator=(const Model&) = delete;

    // Up to `n_predict` greedy tokens as (piece, softmax probability). Stops at <|end|>/EOG, after a piece containing a newline (that piece is
    // included, the policy abstains on it), after the first token with p < `stop_below` (confident_prefix() ends there for every threshold >=
    // stop_below, so decoding on is wasted time) or when `cancel` flips. ponytail: one context, callers serialize on a mutex; per-shell seq ids if
    // several shells type at the same moment.
    std::vector<Tok> complete(const std::string& prompt, const std::atomic<bool>& cancel, double stop_below = 0, int n_predict = 48);

private:
    std::string piece(int32_t tok) const;
    void reset_cache();

    llama_model* model_ = nullptr;
    llama_context* ctx_ = nullptr;
    const llama_vocab* vocab_ = nullptr;
    int32_t end_id_ = -1;
    int n_ctx_ = 4096;
    std::vector<int32_t> cached_;                // tokens whose KV entries are in the context, positions 0..size-1
    std::mutex mu_;
};

}  // namespace terllm

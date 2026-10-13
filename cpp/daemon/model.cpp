#include "model.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <stdexcept>

#include "llama.h"

namespace terllm {

Model::Model(const std::string& path, int threads) {
    llama_log_set([](ggml_log_level, const char*, void*) {}, nullptr);
    llama_backend_init();
    llama_model_params mp = llama_model_default_params();
    model_ = llama_model_load_from_file(path.c_str(), mp);
    if (!model_) throw std::runtime_error("cannot load model " + path);
    vocab_ = llama_model_get_vocab(model_);
    llama_context_params cp = llama_context_default_params();
    cp.n_ctx = n_ctx_;
    cp.n_batch = cp.n_ubatch = 512;
    cp.n_threads = cp.n_threads_batch = threads;
    cp.no_perf = true;
    ctx_ = llama_init_from_model(model_, cp);
    if (!ctx_) throw std::runtime_error("cannot create context");
    const char* e = "<|end|>";
    llama_token t[4];
    if (llama_tokenize(vocab_, e, 7, t, 4, false, true) == 1) end_id_ = t[0];
}

Model::~Model() {
    if (ctx_) llama_free(ctx_);
    if (model_) llama_model_free(model_);
}

std::string Model::piece(int32_t tok) const {
    std::string s(64, '\0');
    int n = llama_token_to_piece(vocab_, tok, s.data(), s.size(), 0, true);
    if (n < 0) {
        s.resize(-n);
        n = llama_token_to_piece(vocab_, tok, s.data(), s.size(), 0, true);
    }
    s.resize(std::max(n, 0));
    return s;
}

void Model::reset_cache() {
    llama_memory_clear(llama_get_memory(ctx_), true);
    cached_.clear();
}

std::vector<Tok> Model::complete(const std::string& prompt, const std::atomic<bool>& cancel, double stop_below, int n_predict) {
    std::lock_guard<std::mutex> lock(mu_);
    if (cancel.load()) return {};
    static const bool nocache = getenv("TERLLM_NOCACHE") != nullptr;      // parity checks: evaluate every prompt from scratch
    if (nocache) reset_cache();
    std::vector<llama_token> toks(prompt.size() + 8);
    int n = llama_tokenize(vocab_, prompt.data(), prompt.size(), toks.data(), toks.size(), true, true);
    if (n < 0) {
        toks.resize(-n);
        n = llama_tokenize(vocab_, prompt.data(), prompt.size(), toks.data(), toks.size(), true, true);
    }
    if (n <= 0 || n > n_ctx_ - n_predict - 1) return {};
    toks.resize(n);

    size_t keep = 0;                                           // longest common token prefix with what the KV cache holds
    while (keep < cached_.size() && keep < (size_t)n && cached_[keep] == toks[keep]) keep++;
    if (keep == (size_t)n) keep--;                             // the last prompt token is always re-evaluated: its logits are the first answer
    if (!llama_memory_seq_rm(llama_get_memory(ctx_), 0, keep, -1)) {
        reset_cache();
        keep = 0;
    }
    cached_.resize(keep);

    llama_set_abort_callback(ctx_, [](void* p) { return static_cast<const std::atomic<bool>*>(p)->load(); }, const_cast<std::atomic<bool>*>(&cancel));
    auto decode = [&](llama_token* p, int32_t count) {
        if (llama_decode(ctx_, llama_batch_get_one(p, count)) != 0) {      // aborted or failed: the cache is in an unknown state
            reset_cache();
            return false;
        }
        cached_.insert(cached_.end(), p, p + count);
        return true;
    };
    for (size_t i = keep; i < (size_t)n; i += 512)
        if (!decode(toks.data() + i, std::min<int>(512, n - i))) return {};

    std::vector<Tok> out;
    const int n_vocab = llama_vocab_n_tokens(vocab_);
    for (int k = 0; k < n_predict; k++) {
        const float* lg = llama_get_logits_ith(ctx_, -1);
        if (!lg) break;
        int best = 0;
        for (int v = 1; v < n_vocab; v++) if (lg[v] > lg[best]) best = v;
        double sum = 0;
        for (int v = 0; v < n_vocab; v++) sum += std::exp((double)lg[v] - lg[best]);
        if (best == end_id_ || llama_vocab_is_eog(vocab_, best)) break;
        std::string p = piece(best);
        out.push_back({p, 1.0 / sum});
        if (p.find('\n') != std::string::npos || out.back().second < stop_below || cancel.load()) break;
        llama_token t = best;
        if (k + 1 < n_predict && !decode(&t, 1)) break;
    }
    llama_set_abort_callback(ctx_, nullptr, nullptr);
    return out;
}

}  // namespace terllm

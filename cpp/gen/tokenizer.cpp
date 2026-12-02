#include "export.hpp"
#include "llama.h"

namespace terllm::gen {

Tokenizer::Tokenizer(const std::string& gguf) {
    llama_log_set([](ggml_log_level, const char*, void*) {}, nullptr);
    llama_backend_init();
    llama_model_params mp = llama_model_default_params();
    mp.vocab_only = true;
    model_ = llama_model_load_from_file(gguf.c_str(), mp);
    if (!model_) throw std::runtime_error("cannot load vocabulary from " + gguf);
    vocab_ = llama_model_get_vocab(model_);
}

Tokenizer::~Tokenizer() { if (model_) llama_model_free(model_); }

long Tokenizer::count(const std::string& text) const {
    int n = llama_tokenize(vocab_, text.data(), (int32_t)text.size(), nullptr, 0, false, true);
    return n < 0 ? -n : n;
}

}  // namespace terllm::gen

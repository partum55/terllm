// Training half of render.py plus the (optional) GGUF-vocabulary tokenizer used for token statistics.
#pragma once
#include <memory>

#include "gen.hpp"

struct llama_model;
struct llama_vocab;

namespace terllm::gen {

void set_bins_path(const std::string& path);                                       // scenarios/bins.txt
const Strs& load_bins();
Strs sample_bins(PyRandom& rng, bool venv = false);

class Bank {                                                                       // sorted unique commands of the corpus: look-alike history entries
public:
    explicit Bank(const Strs& cmds);
    Strs like(PyRandom& rng, const std::string& typed, long k) const;
    Strs xs;
};

std::vector<J> render_session(const J& s, PyRandom& rng, int cuts = 2, double p_other = 0.25, const Bank* bank = nullptr, double p_io = 0.5, double p_fs = 0.85);

class Tokenizer {                                                                  // exact token counts of the model's vocabulary (SmolLM2 + the <|..|> markers)
public:
    explicit Tokenizer(const std::string& gguf);
    ~Tokenizer();
    long count(const std::string& text) const;
private:
    llama_model* model_ = nullptr;
    const llama_vocab* vocab_ = nullptr;
};

}  // namespace terllm::gen

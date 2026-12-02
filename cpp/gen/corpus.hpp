// Session-level helpers shared by build, gates and export: render.canonical / digest on session JSON, the MinHash signature of build.py, shard IO.
#pragma once
#include "gen.hpp"
#include "minhash.hpp"
#include "zio.hpp"

namespace terllm::gen {

std::vector<Step> steps_of(const J& session);                              // session steps -> render.context input
Strs canonical(const J& session);                                          // render.canonical: context + "<|cmd|>" + cmd for every successful target step
uint64_t digest(const std::string& text);                                  // render.digest
MinHash signature(const J& session);                                       // build.sig
std::string repo_path(const std::string& root, const char* rel);

}  // namespace terllm::gen

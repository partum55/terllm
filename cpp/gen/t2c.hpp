// t2c.py: text-to-command sessions from tldr-pages and NL2Bash (the target command is never executed; the cwd holds the files it mentions).
#pragma once
#include <set>

#include "gen.hpp"

namespace terllm::gen {

struct TldrEx { std::string page, desc, tpl; };
using Nl2Pair = std::pair<std::string, std::string>;                       // (description, command)

std::vector<TldrEx> tldr_examples(const std::string& tldr_pages_dir);      // data/raw/tldr-src/pages
std::vector<Nl2Pair> nl2bash_pairs(const std::string& nl2bash_dir);        // data/raw/nl2bash
// (tldr templates, nl2bash commands) that pass `bash -n`; checked once in the sandbox and cached in cache_file
std::pair<std::set<std::string>, std::set<std::string>> valid_commands(const std::string& raw_dir, const std::string& repo_root);
J tldr_session(const TldrEx& ex, uint64_t seed);                           // throws Discard
J nl2bash_session(const Nl2Pair& pair, long idx, uint64_t seed);

}  // namespace terllm::gen

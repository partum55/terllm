// C++ port of the corpus generator: wordlists.py, sessions.py (scenario YAML -> sessions executed in the simulator).
// Every random draw happens in the same order as in the Python code (also the "hidden" draws of list/dict literals that Python builds before indexing them),
// so the same seed yields the same session.
#pragma once
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "json.hpp"
#include "omap.hpp"
#include "pyrandom.hpp"
#include "pystr.hpp"
#include "sim.hpp"

namespace terllm::gen {

using J = nlohmann::ordered_json;
using Strs = py::Strs;

struct Discard : std::runtime_error {                      // this seed does not make a usable session (a step failed, a command is unsupported, ...)
    using std::runtime_error::runtime_error;
};

// ---- wordlists.py
constexpr size_t MAX_OUT = 1000, MAX_ERR = 1500;
std::string pick(PyRandom& r, const Strs& xs);
std::string noun(PyRandom& r);
std::string project(PyRandom& r);
std::string user(PyRandom& r);
std::string branch(PyRandom& r);
std::string version(PyRandom& r);
std::string filename(PyRandom& r, const std::string& ext = "");
std::string base_dir(PyRandom& r);
using Generator = std::function<J(PyRandom&)>;
const std::map<std::string, Generator>& generators();
J draw(PyRandom& r, const J& spec);                        // {gen: name} | {choice: [...]} | {range: [a, b]}
const Strs& pip_names();
const Strs& npm_names();

// ---- sessions.py
using Vars = OMap<J>;
std::string pyformat(const std::string& tpl, const Vars& v);          // str.format(**v)
std::string fmt(const std::string& s, const Vars& v);                 // + the second pass over {placeholders} that foreach items carry
std::string typo(PyRandom& r, const std::string& w);
OMap<J> load_templates(const std::string& scenarios_dir);             // template id -> spec, variants and foreach flattened
J snapshot_json(const sim::Sim& s, const std::string& cmd);           // {cwd, ls, git, env, fs}: the state before a command
J run_step(sim::Sim& s, const std::string& cmd, bool target, const std::optional<std::string>& expect);
J build_session(const J& spec, uint64_t seed);                        // throws Discard
std::pair<std::optional<J>, std::string> make(const J& spec, uint64_t seed, int tries = 8);

// Python's json.dumps(obj, ensure_ascii=False, separators=(",", ":")) + "\n": one line of a shard
std::string shard_line(const J& j);

}  // namespace terllm::gen

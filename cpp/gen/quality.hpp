// quality.py: shared checks of the generator (program of a command, flag validation against the harvested --help, secrets in sessions).
#pragma once
#include <optional>
#include <string>

#include "gen.hpp"

namespace terllm::gen {

Strs shlex_split(const std::string& s);                                    // shlex.split(s) (POSIX); throws std::invalid_argument like ValueError
std::string program_of(const std::string& cmd);
std::optional<Strs> unknown_flags(const std::string& cmd);                 // nullopt = the program is not covered (None in Python)
bool session_has_secret(const J& session);
void set_flags_path(const std::string& path);                              // data/harvest/flags.json
Strs bash_n(const Strs& cmds, const std::string& repo_root, int jobs = 4, size_t chunk = 3000);   // commands that fail `bash -n` (run inside the docker sandbox)

}  // namespace terllm::gen

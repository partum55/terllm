// terllm-data templates [SCENARIOS_DIR]            template ids in load order
// terllm-data make-sessions PAIRS.jsonl [--scenarios DIR] [--data-dir DIR]   {"tid","seed","tries"} per line -> {"session"} | {"discard"} per line
#include <fstream>
#include <iostream>

#include "gen.hpp"
#include "quality.hpp"

using namespace terllm;

int cmd_templates(int argc, char** argv) {
    auto t = gen::load_templates(argc > 0 ? argv[0] : "scenarios");
    for (auto& [id, _] : t) std::cout << id << "\n";
    return 0;
}

int cmd_make_sessions(int argc, char** argv) {
    std::string pairs, scen = "scenarios", data = "data/harvest";
    for (int i = 0; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--scenarios" && i + 1 < argc) scen = argv[++i];
        else if (a == "--data-dir" && i + 1 < argc) data = argv[++i];
        else pairs = a;
    }
    sim::set_data_dir(data);
    auto templates = gen::load_templates(scen);
    std::ifstream in(pairs);
    for (std::string line; std::getline(in, line);) {
        auto j = gen::J::parse(line);
        const gen::J* spec = templates.find(j["tid"].get<std::string>());
        gen::J out = gen::J::object();
        if (!spec) out["discard"] = "no such template";
        else {
            auto [s, why] = gen::make(*spec, j["seed"].get<uint64_t>(), j.value("tries", 8));
            if (s) out["session"] = *s; else out["discard"] = why;
        }
        std::cout << out.dump(-1, ' ', false, gen::J::error_handler_t::replace) << "\n";
    }
    return 0;
}

// terllm-data quality-check CMDS.jsonl [--flags data/harvest/flags.json]: {"cmd"} per line -> {"prog","flags"} (flags null = program not covered)
int cmd_quality_check(int argc, char** argv) {
    std::string path;
    for (int i = 0; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--flags" && i + 1 < argc) gen::set_flags_path(argv[++i]);
        else path = a;
    }
    std::ifstream in(path);
    for (std::string line; std::getline(in, line);) {
        auto j = gen::J::parse(line);
        std::string cmd = j["cmd"];
        auto f = gen::unknown_flags(cmd);
        gen::J out = {{"prog", gen::program_of(cmd)}, {"flags", f ? gen::J(*f) : gen::J(nullptr)}};
        std::cout << out.dump(-1, ' ', false, gen::J::error_handler_t::replace) << "\n";
    }
    return 0;
}

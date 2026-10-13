// terllm-data yaml2json FILE...: print each YAML file as one JSON line (compared with PyYAML by cpp/tests/yaml_check.py).
#include <iostream>

#include "yaml.hpp"

int cmd_yaml2json(int argc, char** argv) {
    for (int i = 0; i < argc; i++) std::cout << terllm::Yaml::parse_file(argv[i]).dump() << "\n";
    return 0;
}

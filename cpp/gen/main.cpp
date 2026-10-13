// terllm-data: the corpus tooling (replaces the Python modules of datagen/).
//   terllm-data replay SHARD.jsonl.zst [--n N] [--source seed|tldr|nl2bash|llm] [--show K] [--data-dir data/harvest]
#include <cstdio>
#include <cstring>
#include <iostream>

int cmd_replay(int argc, char** argv);
int cmd_yaml2json(int argc, char** argv);

int main(int argc, char** argv) {
    if (argc >= 2 && !strcmp(argv[1], "replay")) return cmd_replay(argc - 2, argv + 2);
    if (argc >= 2 && !strcmp(argv[1], "yaml2json")) return cmd_yaml2json(argc - 2, argv + 2);
    std::cerr << "usage: terllm-data replay SHARD.jsonl.zst [--n N] [--source S] [--show K] [--data-dir DIR]\n";
    return 2;
}

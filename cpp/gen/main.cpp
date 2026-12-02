// terllm-data: the corpus tooling (replaces the Python modules of datagen/).
//   terllm-data replay SHARD.jsonl.zst [--n N] [--source seed|tldr|nl2bash|llm] [--show K] [--data-dir data/harvest]
#include <cstdio>
#include <cstring>
#include <iostream>

int cmd_replay(int argc, char** argv);
int cmd_yaml2json(int argc, char** argv);
int cmd_templates(int argc, char** argv);
int cmd_make_sessions(int argc, char** argv);
int cmd_quality_check(int argc, char** argv);
int cmd_build(int argc, char** argv);
int cmd_export(int argc, char** argv);
int cmd_gates(int argc, char** argv);
int cmd_export_shadow(int argc, char** argv);

int main(int argc, char** argv) {
    if (argc >= 2 && !strcmp(argv[1], "replay")) return cmd_replay(argc - 2, argv + 2);
    if (argc >= 2 && !strcmp(argv[1], "yaml2json")) return cmd_yaml2json(argc - 2, argv + 2);
    if (argc >= 2 && !strcmp(argv[1], "templates")) return cmd_templates(argc - 2, argv + 2);
    if (argc >= 2 && !strcmp(argv[1], "make-sessions")) return cmd_make_sessions(argc - 2, argv + 2);
    if (argc >= 2 && !strcmp(argv[1], "quality-check")) return cmd_quality_check(argc - 2, argv + 2);
    if (argc >= 2 && !strcmp(argv[1], "build")) return cmd_build(argc - 2, argv + 2);
    if (argc >= 2 && !strcmp(argv[1], "export")) return cmd_export(argc - 2, argv + 2);
    if (argc >= 2 && !strcmp(argv[1], "export-shadow")) return cmd_export_shadow(argc - 2, argv + 2);
    if (argc >= 2 && !strcmp(argv[1], "gates")) return cmd_gates(argc - 2, argv + 2);
    std::cerr << "usage: terllm-data replay SHARD.jsonl.zst [--n N] [--source S] [--show K] [--data-dir DIR]\n";
    return 2;
}

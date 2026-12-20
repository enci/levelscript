#include "debug_ui.hpp"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <optional> 
#include <string>
#include "seed_arg.hpp"
#include "version.hpp"

// levelscript-debugger -- the LevelScript debugger: an interactive ImGui frontend over the
// public run API (compile once, step application by application).

static void usage(char const* argv0) {
    std::cerr << "Usage: " << argv0 << " [--seed N] [--entry name] [file.lvs]\n"
              << "  --seed   the seed: decimal, or hex as the seed field shows it (72B709BB,\n"
              << "           0x00012345)\n"
              << "  --entry  the sequence to run (default: the file's @entry, else main)\n"
              << "  --screenshot out.png  save the window as a PNG and exit; with\n"
              << "           --theme light|dark|system, --size WxH, --steps N (Step Into\n"
              << "           N times first), --continue (run to the first breakpoint),\n"
              << "           --popup menu (the menu, shown open)\n"
              << "  Without a file the window opens empty; open one from there.\n";
}

int main(int argc, char* argv[]) {
    std::optional<uint64_t> seed;
    std::string path;
    std::string entry;   // "": the file's @entry, else main (tool conventions); changeable in the UI
    ls::debug_options opts;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--version") {
            std::cout << "levelscript-debugger " << LS_VERSION_STRING << '\n';
            return 0;
        } else if (arg == "--seed" && i + 1 < argc) {
            seed = parse_seed_arg(argv[++i]);
            if (!seed) {
                std::cerr << "Error: --seed takes a 64-bit number, decimal or hex, got '"
                          << argv[i] << "'\n";
                return 1;
            }
        } else if (arg == "--entry" && i + 1 < argc) {
            entry = argv[++i];
        } else if (arg == "--screenshot" && i + 1 < argc) {
            opts.screenshot = argv[++i];
        } else if (arg == "--theme" && i + 1 < argc) {
            opts.theme = argv[++i];
        } else if (arg == "--size" && i + 1 < argc) {
            if (std::sscanf(argv[++i], "%dx%d", &opts.width, &opts.height) != 2) {
                std::cerr << "--size wants WIDTHxHEIGHT\n";
                return 1;
            }
        } else if (arg == "--steps" && i + 1 < argc) {
            opts.steps = std::atoi(argv[++i]);
        } else if (arg == "--popup" && i + 1 < argc) {
            opts.popup = argv[++i];
        } else if (arg == "--continue") {
            opts.continue_run = true;
        } else if (arg == "--help" || arg == "-h") {
            usage(argv[0]);
            return 0;
        } else if (!arg.empty() && arg[0] != '-') {
            path = arg;
        } else {
            std::cerr << "Unknown option: " << arg << '\n';
            usage(argv[0]);
            return 1;
        }
    }
    return ls::run_debug_ui(path, seed, entry, opts);
}

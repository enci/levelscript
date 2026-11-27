#pragma once
#include <cstdint>
#include <optional>
#include <string>

namespace ls {

// Launch the interactive ImGui debugger for the script at `path`, or with no
// script when `path` is empty (one is opened from the window).
// Blocks until the user quits; returns the process exit code (nonzero when
// the initial load of `path` fails — errors go to stderr before any window opens).
// If fixed_seed has a value, Reset always reuses it; otherwise each Reset
// picks a fresh time-based seed (unless the user locks the current one).
// For scripted runs (screenshots for docs and visual checks). With
// `screenshot` set, the window saves a PNG after it has settled and exits,
// without touching the saved prefs.
struct debug_options {
    std::string screenshot;       // PNG to write, then quit
    std::string theme;            // "light", "dark" or "system": overrides the saved one
    int         width = 0;        // window size override, 0: the saved one
    int         height = 0;
    int         steps = 0;        // Step Into this many times first (a run in progress)
    std::string popup;            // "menu": the menu, shown open
    bool        continue_run = false;   // Continue to the first breakpoint (or the end)
};

int run_debug_ui(std::string const& path, std::optional<uint64_t> fixed_seed,
                 std::string const& entry = "main", debug_options const& opts = {});

}  // namespace ls

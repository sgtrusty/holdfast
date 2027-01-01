// holdfast - shell completion: what could come next on a command line (the scripts in completions/ only display it)
#pragma once
#include "cli/args.hpp"

namespace hf {

struct Candidate {
    std::string text;         // the whole word, e.g. "--net=pasta"; one ending in '=' or ':' wants more typed after it
    std::string help;
};
struct Completion {
    std::vector<Candidate> candidates;
    enum class Fallback { None, Files, Dirs, Command } fallback = Fallback::None;   // what the shell should offer itself
    std::string prefix;       // the part before the file name for Files/Dirs: "--open="
};

// `words`: everything after `holdfast`, the last one being typed (may be empty). Never throws for bad input.
Completion complete(const Strings& words, const User& user);
// The hidden `holdfast __complete WORD...`: one "TEXT<TAB>HELP" line each, then ":files PREFIX", ":dirs PREFIX", ":command"
// or ":none".
int cmd_complete(const Strings& words);
// Profile names as `list` finds them, without reading the files.
Strings profile_names(const std::string& home);

}  // namespace hf

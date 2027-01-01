// holdfast - command line: the command and option tables, help text, option parsing (no side effects, unit-testable)
#pragma once
#include <cstdio>
#include <optional>

#include "core/session.hpp"

#ifndef HOLDFAST_VERSION
#define HOLDFAST_VERSION "0.1.0"
#endif

namespace hf {

// The command line itself is wrong (exit code 2), as opposed to something failing while it runs (1).
struct UsageError : Error { using Error::Error; };

// Everything the command line says after the command word.
struct Cli {
    std::string cmd;          // run, print, check, libs, net-test, net-cleanup, ...
    Strings pos;              // positional words: PROFILE, NAME, OS, ...
    RunOptions run;           // what run/print/check/net-test read; run.command = the words after `--`
    bool verbose = false;     // -v
    bool yes = false;         // -y
    bool refresh = false;     // --refresh: rebuild a bundle / rewrite an OS file list
    bool check = false;       // --check: libs, compare instead of write
};

// One table each for commands and options. Parsing, `help`, completion and the check that man/holdfast.1 is complete all
// read these, so an option cannot exist in one of them and be missing from another.
enum class Takes { Nothing, Value, OptionalValue };   // OptionalValue is only ever given as --name=VALUE
// What a word is, for completion.
enum class Word { None, Profile, ProfileName, File, Dir, Net, Gpu, GpuConfig, Instance, Bridge, SshKey, ListKind, Artifact, ArtifactVerb,
                  ConfigKey, Os, DesktopVerb, Command };

struct OptionSpec {
    const char* name;         // "--net"
    char letter;              // 'n' for -n, 0 without a short form
    Takes takes;
    const char* value;        // shown in help: "none|pasta|host|wireguard"
    const char* commands;     // space-separated commands that take it; "*" for all
    const char* group;        // help heading
    const char* help;
    Word word;                // how to complete the value
    void (*apply)(Cli&, const std::string& value);
};
struct CommandSpec {
    const char* name;
    const char* args;         // "PROFILE[@INSTANCE] [-- CMD...]"
    const char* group;
    const char* help;         // one line
    std::vector<Word> words;  // how to complete each positional word
    size_t min_args, max_args;
    const char* detail;       // `holdfast help NAME`: paragraphs and examples
};
const std::vector<OptionSpec>& option_specs();
const std::vector<CommandSpec>& command_specs();
const CommandSpec* find_command(const std::string& name);
bool option_applies(const OptionSpec& o, const std::string& cmd);
// "--net=none|pasta|host|wireguard", "--gpu[=...]", "-y, --yes"
std::string option_label(const OptionSpec& o);
// The candidate `word` is most likely a typo of, if any is close enough.
std::optional<std::string> closest(const std::string& word, const Strings& candidates);

// The overview (every command), or one command with its options. Colour only on a terminal (see style.hpp).
void print_usage(FILE* f);
void print_command_help(FILE* f, const CommandSpec& c);

// `holdfast` with no arguments (usage on stderr, 2), `help [COMMAND]`, `-h`/`--help` anywhere before `--` (stdout, 0),
// `version`/`--version`/`-V` (0). Returns the process exit code when args were one of those, nullopt otherwise.
std::optional<int> handle_meta(const Strings& args);

// Parses the words after the command. Options and positionals may be mixed; `--name VALUE` and `--name=VALUE` are the same;
// everything after a bare `--` goes to run.command untouched. Throws UsageError on an unknown option, one that the command
// does not take, or a bad value.
Cli parse_args(const std::string& cmd, const Strings& rest);
// Throws UsageError when the command got too few or too many positional words.
void check_positionals(const Cli& c);

}  // namespace hf

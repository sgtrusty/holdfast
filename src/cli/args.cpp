#include "cli/args.hpp"

#include <algorithm>
#include <cstring>
#include <numeric>

#include "core/bridge.hpp"
#include "net/allow.hpp"
#include "util/style.hpp"

namespace hf {

namespace {

NetMode parse_net(const std::string& m) {
    if (m == "none") return NetMode::None;
    if (m == "pasta") return NetMode::Pasta;
    if (m == "host") return NetMode::Host;
    if (m == "wireguard") return NetMode::Wireguard;
    const auto near = closest(m, {"none", "pasta", "host", "wireguard"});
    throw UsageError(cat("--net expects none|pasta|host|wireguard, not '", m, "'", near ? cat(" (did you mean ", *near, "?)") : ""));
}

Strings comma_list(std::string v) {
    std::replace(v.begin(), v.end(), ',', ' ');
    return split_ws(v);
}

void set_allow(Cli& c, const std::string& v) {
    const Strings hosts = comma_list(v);
    if (hosts.empty()) throw UsageError("--allow expects host names separated by commas");
    for (const auto& h : hosts)
        if (!valid_allow_host(h)) throw UsageError("--allow expects host names separated by commas: " + h);
    c.run.allow = hosts;
}

void set_gpu(Cli& c, const std::string& v) {
    if (c.run.gpu) throw UsageError("give --gpu once");
    const Strings words = comma_list(v);
    if (words.empty()) throw UsageError("--gpu= expects default|all, GPU indices, or ids (or write just --gpu)");
    for (const auto& w : words)
        if ((lower(w) == "default" || lower(w) == "all") && words.size() != 1)
            throw UsageError("--gpu: default|all cannot be combined with other selections");
    c.run.gpu = words;
}

void set_bridge(Cli& c, const std::string& v) {
    try { (void)parse_bridge_spec(v); }          // reject malformed specs before anything runs
    catch (const Error& e) { throw UsageError(e.what()); }
    c.run.bridges.push_back(v);
}

void set_ssh_key(Cli& c, const std::string& v) {
    if (v.empty()) throw UsageError("--ssh-key expects a key name from HOLDFAST_SSH_KEYS, or a path");
    std::string k = v;
    // A path relative to where you typed it (../keys/k, ./k) is made absolute here, once; a bare name still means
    // "look it up in $HOLDFAST_SSH_KEYS", and rule files never get this (they must not depend on the cwd).
#ifndef HOLDFAST_PARANOID_SSH
    if (k.find('/') != std::string::npos && k[0] != '/' && k.rfind("~/", 0) != 0)
        k = (fs::current_path() / k).lexically_normal().string();
#endif
    c.run.ssh_key = k;
}

void set_open(Cli& c, const std::string& v) {
    // `--open=` alone is what a desktop entry's `--open=%f` becomes when no file was opened: nothing to mount.
    if (v.empty()) return;
    if (c.run.opens.size() == 8) throw UsageError("--open: at most 8 paths");
    c.run.opens.push_back((fs::current_path() / v).lexically_normal().string());   // made absolute here, once
}

void set_instance(Cli& c, const std::string& v) {
    if (c.run.instance) throw UsageError("give the instance once: PROFILE@INSTANCE or --instance=NAME");
    if (v.empty()) throw UsageError("--instance expects a name, e.g. --instance=work");
    c.run.instance = v;
}

constexpr const char* kRunLike = "run print check";

// Only these commands take a PROFILE that may carry an instance; `holdfast libs OS` and `net-cleanup NAME` words are
// never split on '@'.
bool takes_instance(const std::string& cmd) {
    const CommandSpec* c = find_command(cmd);
    return c && !c->words.empty() && c->words[0] == Word::Profile;
}

}  // namespace

const std::vector<OptionSpec>& option_specs() {
    static const std::vector<OptionSpec> specs = {
        {"--cwd", 0, Takes::Value, "DIR", kRunLike, "FILES", "mount DIR as the working tree, without asking", Word::Dir,
         [](Cli& c, const std::string& v) { if (v.empty()) throw UsageError("--cwd expects a directory"); c.run.cwd = v; }},
        {"--no-cwd", 0, Takes::Nothing, "", kRunLike, "FILES", "mount no working tree", Word::None, [](Cli& c, const std::string&) { c.run.no_cwd = true; }},
        {"--yes", 'y', Takes::Nothing, "", kRunLike, "FILES", "mount the current directory without asking", Word::None,
         [](Cli& c, const std::string&) { c.run.yes = c.yes = true; }},
        {"--open", 0, Takes::Value, "PATH", "run print", "FILES", "mount that file or directory read-write and pass its path to the command", Word::File, set_open},
        {"--instance", 0, Takes::Value, "NAME", "run print check net-test path", "FILES", "use the state directory NAME (same as PROFILE@NAME)", Word::Instance, set_instance},

        {"--net", 0, Takes::Value, "none|pasta|host|wireguard", kRunLike, "NETWORK", "override the profile's network mode", Word::Net,
         [](Cli& c, const std::string& v) { c.run.net = parse_net(v); }},
        {"--allow", 0, Takes::Value, "HOST,...", kRunLike, "NETWORK", "pasta: reach only these hosts", Word::None, set_allow},
        {"--lan", 0, Takes::Nothing, "", kRunLike, "NETWORK", "pasta: also reach your local network", Word::None, [](Cli& c, const std::string&) { c.run.lan = true; }},
        {"--bridge", 0, Takes::Value, "TARGET[@INSTANCE]:PORT", kRunLike, "NETWORK", "pasta: reach a port that a running sandbox exposes", Word::Bridge, set_bridge},
        {"--wg", 0, Takes::Value, "FILE", "run print check net-test", "NETWORK", "wireguard: use this config file", Word::File,
         [](Cli& c, const std::string& v) { if (v.empty()) throw UsageError("--wg expects a file"); c.run.wg_conf = v; }},

        {"--gpu", 0, Takes::OptionalValue, "default|all|INDEX,...", kRunLike, "DEVICES AND KEYS", "share AMD GPU(s) for this run (alone: the top one)", Word::Gpu, set_gpu},
        {"--ssh-key", 0, Takes::Value, "NAME|PATH", kRunLike, "DEVICES AND KEYS", "sign in with that key through an agent on the host", Word::SshKey, set_ssh_key},
        {"--no-ssh-key", 0, Takes::Nothing, "", kRunLike, "DEVICES AND KEYS", "ignore the rules in ~/.config/holdfast/ssh-keys", Word::None,
         [](Cli& c, const std::string&) { c.run.no_ssh_key = true; }},

        {"--debug", 0, Takes::Nothing, "", "run print", "GENERAL", "open bash (or sh) in the sandbox instead of its command", Word::None,
         [](Cli& c, const std::string&) { c.run.debug = true; }},
        {"--refresh", 0, Takes::Nothing, "", "run print libs", "GENERAL", "run: redo changed userland and recipes; libs: rewrite the list", Word::None,
         [](Cli& c, const std::string&) { c.refresh = c.run.refresh = true; }},
        {"--check", 0, Takes::Nothing, "", "libs", "GENERAL", "exit 1 if the saved list is out of date", Word::None, [](Cli& c, const std::string&) { c.check = true; }},
        {"--dry-run", 'n', Takes::Nothing, "", "run print", "GENERAL", "show what would run and change nothing (same as `print`)", Word::None,
         [](Cli& c, const std::string&) { c.run.dry = true; }},
        {"--verbose", 'v', Takes::Nothing, "", "*", "GENERAL", "more detail", Word::None, [](Cli& c, const std::string&) { c.verbose = true; }},
    };
    return specs;
}

const std::vector<CommandSpec>& command_specs() {
    static const std::vector<CommandSpec> specs = {
        {"run", "PROFILE[@INSTANCE] [-- CMD...]", "SANDBOXES", "run a sandbox", {Word::Profile}, 1, 1,
         "CMD replaces the profile's command; it runs exactly as given, without a shell.\n"
         "PROFILE is a name (`holdfast list`) or a path to a .profile file. PROFILE@INSTANCE keeps a separate home.\n"
         "\n"
         "  holdfast run opencode                     in the current directory\n"
         "  holdfast run claude@work --cwd ~/src/app  another identity, another directory\n"
         "  holdfast run opencode -- opencode --help  a different command\n"
         "  holdfast run --gpu opencode               share the top AMD GPU this once"},
        {"print", "PROFILE[@INSTANCE] [-- CMD...]", "SANDBOXES", "show the exact bwrap command, change nothing", {Word::Profile}, 1, 1, ""},
        {"check", "PROFILE[@INSTANCE]", "SANDBOXES", "validate a profile", {Word::Profile}, 1, 1, ""},
        {"path", "PROFILE[@INSTANCE]", "SANDBOXES", "print its persistent home directory", {Word::Profile}, 1, 1, "  cd \"$(holdfast path claude@work)\""},
        {"instances", "PROFILE", "SANDBOXES", "list the instances that exist (-v: with their homes)", {Word::ProfileName}, 1, 1, ""},

        {"list", "[KIND]", "PROFILES AND DATA", "list profiles, or data files of one KIND", {Word::ListKind}, 0, 1,
         "KIND is host or bundle (profiles of that sort), or libs, os, recipes, displays. -v shows which file each comes from.\n"
         "Your own directories are searched before the data that ships with holdfast."},
        {"artifact", "adopt|rebuild NAME", "PROFILES AND DATA", "manage what a shared recipe built", {Word::ArtifactVerb, Word::Artifact}, 2, 2,
         "adopt NAME    accept the existing <data>/artifacts/NAME as built by the current recipe\n"
         "rebuild NAME  run the recipe again now"},
        {"libs", "[OS]", "PROFILES AND DATA", "scan this host and print its library file list", {Word::Os}, 0, 1, ""},
        {"desktop", "[install|remove]", "PROFILES AND DATA", "menu entries for profiles with [desktop] launcher = yes", {Word::DesktopVerb}, 0, 1, ""},

        {"config", "[gpu [INDEX|ID...|all|default]]", "HOST", "show or save host preferences (which GPU to share)", {Word::ConfigKey, Word::GpuConfig}, 0, 64, ""},
        {"doctor", "", "HOST", "check prerequisites, show where state lives", {}, 0, 0, ""},
        {"net-test", "PROFILE", "HOST", "wireguard: test the kill switch", {Word::Profile}, 1, 1, ""},
        {"net-cleanup", "NAME", "HOST", "wireguard: remove a stale namespace", {Word::None}, 1, 1, ""},

        {"help", "[COMMAND]", "HELP", "this overview, or one command and its options", {Word::Command}, 0, 1, ""},
        {"version", "", "HELP", "print the version", {}, 0, 0, ""},
    };
    return specs;
}

const CommandSpec* find_command(const std::string& name) {
    for (const auto& c : command_specs()) if (name == c.name) return &c;
    return nullptr;
}

bool option_applies(const OptionSpec& o, const std::string& cmd) {
    if (std::strcmp(o.commands, "*") == 0) return true;
    const Strings cmds = split_ws(o.commands);
    return std::find(cmds.begin(), cmds.end(), cmd) != cmds.end();
}

std::string option_label(const OptionSpec& o) {
    std::string s = o.letter ? cat("-", o.letter, ", ", o.name) : o.name;
    if (o.takes == Takes::Value) s += cat("=", o.value);
    if (o.takes == Takes::OptionalValue) s += cat("[=", o.value, "]");
    return s;
}

std::optional<std::string> closest(const std::string& word, const Strings& candidates) {
    std::optional<std::string> best;
    size_t best_d = std::max<size_t>(1, word.size() / 3) + 1;          // about one slip per three letters
    for (const auto& c : candidates) {
        std::vector<size_t> row(c.size() + 1);
        std::iota(row.begin(), row.end(), size_t{0});
        for (size_t i = 1; i <= word.size(); ++i) {
            size_t diag = row[0];
            row[0] = i;
            for (size_t j = 1; j <= c.size(); ++j) {
                const size_t sub = diag + (word[i - 1] == c[j - 1] ? 0 : 1);
                diag = row[j];
                row[j] = std::min({row[j] + 1, row[j - 1] + 1, sub});
            }
        }
        if (row[c.size()] < best_d) { best_d = row[c.size()]; best = c; }
    }
    return best;
}

namespace {

// The name column is padded as plain text: the escape codes are separate arguments outside the padded field. A name too
// wide for its column gets a line of its own.
void help_row(FILE* f, const Style& a, const std::string& name, const char* desc) {
    constexpr int kWidth = 34;
    if (name.size() > static_cast<size_t>(kWidth)) std::fprintf(f, "  %s%s%s\n  %-*s %s\n", a.c, name.c_str(), a.r, kWidth, "", desc);
    else std::fprintf(f, "  %s%-*s%s %s\n", a.c, kWidth, name.c_str(), a.r, desc);
}

void help_options(FILE* f, const Style& a, const std::string& cmd) {
    std::string group;
    for (const auto& o : option_specs()) {
        if (!option_applies(o, cmd)) continue;
        if (group != o.group) { group = o.group; std::fprintf(f, "\n%s%s%s\n", a.b, o.group, a.r); }
        help_row(f, a, option_label(o), o.help);
    }
}

}  // namespace

void print_usage(FILE* f) {
    const Style a = style_for(f);
    std::fprintf(f, "%sholdfast%s %s: declarative bubblewrap sandboxes\n\n", a.b, a.r, HOLDFAST_VERSION);
    std::fprintf(f, "%sUSAGE%s\n  holdfast %sCOMMAND%s [OPTIONS] [PROFILE] [-- CMD...]\n", a.b, a.r, a.c, a.r);
    std::string group;
    for (const auto& c : command_specs()) {
        if (group != c.group) { group = c.group; std::fprintf(f, "\n%s%s%s\n", a.b, c.group, a.r); }
        help_row(f, a, *c.args ? cat(c.name, " ", c.args) : std::string(c.name), c.help);
    }
    std::fprintf(f, "\n%sEXAMPLES%s\n"
                    "  holdfast list                     what can I run?\n"
                    "  holdfast run opencode             run it in the current directory\n"
                    "  holdfast run claude@work          the same program with a separate home\n"
                    "\n`holdfast help run` lists the run options. Full manual: man holdfast.\n", a.b, a.r);
}

void print_command_help(FILE* f, const CommandSpec& c) {
    const Style a = style_for(f);
    std::fprintf(f, "%sholdfast %s%s: %s\n\n%sUSAGE%s\n  holdfast %s%s%s [OPTIONS]%s%s\n", a.b, c.name, a.r, c.help, a.b, a.r, a.c, c.name, a.r,
                 *c.args ? " " : "", c.args);
    if (*c.detail) std::fprintf(f, "\n%s\n", c.detail);
    help_options(f, a, c.name);
    std::fprintf(f, "\nA value may follow its option as --name=VALUE or --name VALUE%s.\n", option_applies(option_specs().front(), c.name) ? " (--gpu takes only the first form)" : "");
}

std::optional<int> handle_meta(const Strings& args) {
    if (args.empty()) { print_usage(stderr); return 2; }          // a bare `holdfast` is a usage error
    const std::string& a = args[0];
    if (a == "--version" || a == "-V" || a == "version") { std::printf("holdfast %s\n", HOLDFAST_VERSION); return 0; }
    std::string topic;
    bool help = a == "-h" || a == "--help" || a == "help";
    if (help && args.size() > 1) topic = args[1];
    for (size_t i = 1; !help && i < args.size() && args[i] != "--"; ++i)
        if (args[i] == "-h" || args[i] == "--help") { help = true; topic = a; }
    if (!help) return std::nullopt;
    if (topic.empty() || topic[0] == '-') { print_usage(stdout); return 0; }   // explicit help: stdout, pipeable
    if (const CommandSpec* c = find_command(topic)) { print_command_help(stdout, *c); return 0; }
    std::fprintf(stderr, "holdfast: no command '%s'; `holdfast help` lists them\n", topic.c_str());
    return 2;
}

Cli parse_args(const std::string& cmd, const Strings& rest) {
    Cli c;
    c.cmd = cmd;
    auto apply = [&](const OptionSpec& o, const std::string& value) {
        if (!option_applies(o, cmd))
            throw UsageError(cat(o.name, " does not apply to `", cmd, "` (it belongs to: ", join(split_ws(o.commands), ", "), ")"));
        o.apply(c, value);
    };
    // `run opencode ls -la`: the flag belongs to a command that was meant to come after `--`.
    const auto after_dashes = [&]() -> std::string {
        if ((cmd != "run" && cmd != "print") || c.pos.size() < 2) return "";
        return cat("; to run a command in the sandbox put it after --: holdfast ", cmd, " ", c.pos[0], " -- ", c.pos[1], " ...");
    };
    size_t i = 0;
    for (; i < rest.size(); ++i) {
        const std::string& a = rest[i];
        if (a == "--") { ++i; break; }
        if (a.size() > 2 && a[0] == '-' && a[1] == '-') {
            const auto eq = a.find('=');
            const std::string name = a.substr(0, eq);
            const OptionSpec* o = nullptr;
            for (const auto& s : option_specs()) if (name == s.name) o = &s;
            if (!o) {
                Strings names;
                for (const auto& s : option_specs()) if (option_applies(s, cmd)) names.push_back(s.name);
                const auto near = closest(name, names);
                throw UsageError(cat("unknown option ", name, near ? cat("; did you mean ", *near, "?") : after_dashes()));
            }
            if (o->takes == Takes::Nothing) {
                if (eq != std::string::npos) throw UsageError(cat(name, " takes no value"));
                apply(*o, "");
            } else if (eq != std::string::npos) {
                apply(*o, a.substr(eq + 1));
            } else if (o->takes == Takes::OptionalValue) {
                // Never takes the next word: `--gpu opencode` must stay "default GPU, profile opencode".
                apply(*o, "default");
            } else {
                // An option in the value's place is a forgotten value, not a value.
                if (i + 1 >= rest.size() || (!rest[i + 1].empty() && rest[i + 1][0] == '-'))
                    throw UsageError(cat(name, " expects a value: ", option_label(*o)));
                apply(*o, rest[++i]);
            }
        } else if (a.size() > 1 && a[0] == '-') {
            for (const char letter : a.substr(1)) {                     // -yv is -y -v; no short option takes a value
                const OptionSpec* o = nullptr;
                for (const auto& s : option_specs()) if (s.letter == letter) o = &s;
                if (!o) throw UsageError(cat("unknown option -", letter, a.size() > 2 ? cat(" in ", a) : "", after_dashes()));
                apply(*o, "");
            }
        } else if (takes_instance(cmd) && c.pos.empty() && a.find('/') == std::string::npos && a.find('@') != std::string::npos) {
            // `claude@work`: the same profile with a different instance (state dir). A path may contain '@', a name may not.
            const auto at = a.rfind('@');
            if (at == 0 || at + 1 >= a.size()) throw UsageError("expected PROFILE@INSTANCE, e.g. claude@work");
            set_instance(c, a.substr(at + 1));
            c.pos.push_back(a.substr(0, at));
        } else {
            c.pos.push_back(a);
        }
    }
    for (; i < rest.size(); ++i) c.run.command.push_back(rest[i]);
    return c;
}

void check_positionals(const Cli& c) {
    const CommandSpec* s = find_command(c.cmd);
    if (!s) return;
    const bool runs = c.cmd == "run" || c.cmd == "print";
    if (!c.run.command.empty() && !runs && c.cmd != "check") throw UsageError(cat("`", c.cmd, "` takes no command after --"));
    if (c.pos.size() < s->min_args)
        throw UsageError(cat("`", c.cmd, "` needs ", s->args, s->words[0] == Word::Profile || s->words[0] == Word::ProfileName ? "; `holdfast list` shows the profiles" : ""));
    if (c.pos.size() > s->max_args) {
        if (runs) {
            const Strings extra(c.pos.begin() + 1, c.pos.end());
            throw UsageError(cat("unexpected '", extra[0], "'; to run a command in the sandbox put it after --: holdfast ", c.cmd, " ", c.pos[0], " -- ", join(extra, " ")));
        }
        throw UsageError(cat("unexpected '", c.pos[s->max_args], "'; usage: holdfast ", c.cmd, *s->args ? " " : "", s->args));
    }
}

}  // namespace hf

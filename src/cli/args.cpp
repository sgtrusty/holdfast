#include "cli/args.hpp"

#include <algorithm>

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
    throw Error("--net expects none|pasta|host|wireguard");
}

// --allow=host,host
Strings parse_allow(std::string v) {
    std::replace(v.begin(), v.end(), ',', ' ');
    const Strings hosts = split_ws(v);
    for (const auto& h : hosts)
        if (!valid_allow_host(h)) throw Error("--allow expects host names separated by commas: " + h);
    if (hosts.empty()) throw Error("--allow expects host names separated by commas");
    return hosts;
}

// Only these commands take a PROFILE; `holdfast libs OS` and `net-cleanup NAME` arguments are never split on '@'.
bool takes_profile(const std::string& cmd) {
    return cmd == "run" || cmd == "print" || cmd == "check" || cmd == "net-test" || cmd == "path";
}

}  // namespace

void print_usage(FILE* f) {
    const Style a = style_for(f);
    auto head = [&](const char* t) { std::fprintf(f, "\n%s%s%s\n", a.b, t, a.r); };
    // The name column is padded as plain text: the escape codes are separate arguments outside the padded field.
    auto row = [&](const char* name, const char* desc) { std::fprintf(f, "  %s%-34s%s %s\n", a.c, name, a.r, desc); };

    std::fprintf(f, "%sholdfast%s %s: declarative bubblewrap sandboxes\n", a.b, a.r, HOLDFAST_VERSION);
    head("USAGE");
    std::fprintf(f, "  holdfast %s<command>%s [options] [PROFILE] [-- CMD...]\n", a.c, a.r);

    head("RUN");
    row("run PROFILE[@INSTANCE] [-- CMD...]", "run a sandbox (CMD overrides the profile)");
    row("run --refresh PROFILE", "bundle profiles: rebuild the userland first");
    row("print PROFILE", "show the exact bwrap argv, change nothing");
    row("check PROFILE", "validate a profile");

    head("PROFILES AND DATA");
    row("list [host|bundle|libs|os|recipes|displays]", "list profiles (optionally only host or bundle ones) or data files");
    row("artifact adopt NAME", "mark an existing <data>/artifacts/NAME as built by its current shared recipe");
    row("artifact rebuild NAME", "force-run one shared recipe now (overrides an adopt)");
    row("instances PROFILE", "list the profile's existing instances (default, work, ...)");
    row("path PROFILE[@INSTANCE]", "print its persistent home directory");
    row("libs [OS]", "scan this host, print its library file list");
    row("desktop [install|remove]", "menu entries for profiles with [desktop] launcher = yes");

    head("NETWORK (wireguard)");
    row("net-test PROFILE", "test the kill switch");
    row("net-cleanup NAME", "remove a stale namespace");

    head("OTHER");
    row("config [gpu [INDEX|ID...|all|default]]", "show/save host preferences (GPU selection)");
    row("doctor", "check prerequisites; show where state lives");
    row("help, version", "this text / the version");

    head("OPTIONS");
    row("-y, --yes", "don't ask before mounting the working tree");
    row("--cwd=DIR, --no-cwd", "mount DIR / mount no working tree");
    row("--open=PATH", "run: mount that file (or directory) read-write, pass its path to the command");
    row("--instance=NAME", "use this profile's NAME state dir, e.g. claude@work");
    row("--net=none|pasta|host|wireguard", "override the profile's network mode");
    row("--gpu=default|all|INDEX[,ID...]", "gpu=amdgpu: choose GPU(s) for this run only");
    row("--allow=HOST,...", "pasta: reach only these hosts");
    row("--lan", "pasta: also reach your local network");
    row("--bridge=TARGET[@INSTANCE]:PORT", "pasta: reach a running sandbox's exposed port");
    row("--ssh-key=NAME|PATH", "use that private key via an agent on the host");
    row("--no-ssh-key", "ignore ~/.config/holdfast/ssh-keys rules");
    row("--wg=FILE", "WireGuard config (mode = wireguard)");
    row("--debug", "run: open bash (or sh) in the sandbox, not the command");
    row("-n, --dry-run", "same as print");
    row("--refresh", "run: redo changed userland / recipes; libs: rewrite list");
    row("--check", "libs: exit 1 if the saved list is stale");
    row("-v, --verbose", "debug output (list: show file paths)");

    std::fprintf(f, "\n%sPROFILE%s is a name or a path to a .profile file. Names are looked up in your own profile dirs, then in the\n"
                    "data that ships with holdfast (next to the binary, e.g. /opt/holdfast/data/profile); `list -v` shows where.\n"
                    "PROFILE@INSTANCE (or --instance=NAME) picks one named state dir of a profile: `claude` and `claude@work`\n"
                    "share the profile, never credentials or history: a new instance starts with empty state and the\n"
                    "recipe-installed tool is packed once into a shared read-only squashfs image by the first run of any\n"
                    "instance, from the recipe's declared `[recipe] tool` dirs (a compile-time option, on by default). `claude`\n"
                    "alone is instance 'default'.\n"
                    "Docs: README.md and docs/. Colour is off when not a terminal, NO_COLOR is set, or TERM=dumb.\n", a.b, a.r);
}

std::optional<int> handle_meta(const Strings& args) {
    if (args.empty()) { print_usage(stderr); return 2; }          // a bare `holdfast` is a usage error
    const std::string& a = args[0];
    if (a == "-h" || a == "--help" || a == "help") { print_usage(stdout); return 0; }   // explicit help: stdout, pipeable
    if (a == "--version" || a == "version") { std::printf("holdfast %s\n", HOLDFAST_VERSION); return 0; }
    return std::nullopt;
}

Cli parse_args(const std::string& cmd, const Strings& rest) {
    Cli c;
    c.cmd = cmd;
    size_t i = 0;
    for (; i < rest.size(); ++i) {
        const std::string& a = rest[i];
        if (a == "--") { ++i; break; }
        if (a == "-v" || a == "--verbose") c.verbose = true;
        else if (a == "-y" || a == "--yes") { c.run.yes = true; c.yes = true; }
        else if (a == "-n" || a == "--dry-run") c.run.dry = true;
        else if (a == "--no-cwd") c.run.no_cwd = true;
        else if (a == "--refresh") { c.refresh = true; c.run.refresh = true; }
        else if (a == "--check") c.check = true;
        else if (a == "--debug") c.run.debug = true;
        else if (a.rfind("--net=", 0) == 0) c.run.net = parse_net(a.substr(6));
        else if (a.rfind("--allow=", 0) == 0) c.run.allow = parse_allow(a.substr(8));
        else if (a == "--lan") c.run.lan = true;
        else if (a == "--bridge" || a.rfind("--bridge=", 0) == 0) {
            std::string spec;
            if (a == "--bridge") {
                if (i + 1 >= rest.size()) throw Error("--bridge expects TARGET[@INSTANCE]:PORT");
                spec = rest[++i];
            } else {
                spec = a.substr(9);
            }
            (void)parse_bridge_spec(spec);          // reject malformed specs before anything runs
            c.run.bridges.push_back(spec);
        }
        else if (a == "--no-ssh-key") c.run.no_ssh_key = true;
        else if (a.rfind("--ssh-key=", 0) == 0) {
            c.run.ssh_key = a.substr(10);
            if (c.run.ssh_key->empty()) throw Error("--ssh-key expects a key name from HOLDFAST_SSH_KEYS, or a path");
            // A path relative to where you typed it (../keys/k, ./k) is made absolute here, once; a bare name still means
            // "look it up in $HOLDFAST_SSH_KEYS", and rule files never get this (they must not depend on the cwd).
#ifndef HOLDFAST_PARANOID_SSH
            std::string& k = *c.run.ssh_key;
            if (k.find('/') != std::string::npos && k[0] != '/' && k.rfind("~/", 0) != 0)
                k = (fs::current_path() / k).lexically_normal().string();
#endif
        }
        else if (a.rfind("--wg=", 0) == 0) c.run.wg_conf = a.substr(5);
        else if (a.rfind("--gpu=", 0) == 0) {
            if (c.run.gpu) throw Error("give --gpu once");
            std::string v = a.substr(6);
            std::replace(v.begin(), v.end(), ',', ' ');
            Strings words = split_ws(v);
            for (const auto& w : words) {
                const std::string x = lower(w);
                if (x == "default" || x == "all") {
                    if (words.size() != 1) throw Error("--gpu: default|all cannot be combined with other selections");
                } else if (w.empty()) {
                    throw Error("--gpu expects default|all, GPU indices, or ids");
                }
            }
            if (words.empty()) throw Error("--gpu expects default|all, GPU indices, or ids");
            c.run.gpu = words;
        }
        else if (a.rfind("--cwd=", 0) == 0) c.run.cwd = a.substr(6);
        else if (a.rfind("--open=", 0) == 0) {
            // `--open=` alone is what a desktop entry's `--open=%f` becomes when no file was opened: nothing to mount.
            if (a.size() > 7) c.run.opens.push_back((fs::current_path() / a.substr(7)).lexically_normal().string());   // made absolute here, once
        }
        else if (a.rfind("--instance=", 0) == 0) {
            if (c.run.instance) throw Error("give the instance once: PROFILE@INSTANCE or --instance=NAME");
            c.run.instance = a.substr(11);
            if (c.run.instance->empty()) throw Error("--instance expects a name, e.g. --instance=work");
        }
        else if (!a.empty() && a[0] == '-') throw Error("unknown option: " + a + " (see holdfast help)");
        else if (takes_profile(cmd) && c.pos.empty() && a.find('/') == std::string::npos && a.find('@') != std::string::npos) {
            // `claude@work`: the same profile with a different instance (state dir). A path may contain '@', a name may not.
            const auto at = a.rfind('@');
            if (at == 0 || at + 1 >= a.size()) throw Error("expected PROFILE@INSTANCE, e.g. claude@work");
            if (c.run.instance) throw Error("give the instance once: PROFILE@INSTANCE or --instance=NAME");
            c.run.instance = a.substr(at + 1);
            c.pos.push_back(a.substr(0, at));
        }
        else c.pos.push_back(a);
    }
    for (; i < rest.size(); ++i) c.run.command.push_back(rest[i]);
    return c;
}

}  // namespace hf

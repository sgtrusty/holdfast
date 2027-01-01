// holdfast - sandbox launcher built on bubblewrap
#include <algorithm>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <set>

#include "cli/args.hpp"
#include "cli/doctor.hpp"
#include "core/artifact.hpp"
#include "core/bundle.hpp"
#include "core/config.hpp"
#include "core/datadefs.hpp"
#include "core/gpu.hpp"
#include "core/desktop.hpp"
#include "core/limits.hpp"
#include "core/libs_cmd.hpp"
#include "core/session.hpp"
#include "util/log.hpp"
#include "util/style.hpp"

using namespace hf;

static std::string user_home() {
    std::string home;
    try { home = resolve_user().home.string(); } catch (...) { if (const char* h = std::getenv("HOME")) home = h; }
    return home;
}

// The profile itself, without resolving the os/lib data it refers to: enough for commands that only need its name and
// instance (instances, path), and they still fail closed on an invalid profile file.
static Profile load_profile(const std::string& name) {
    return load_profile_file(find_profile(name, user_home()));
}

static Profile load(const std::string& name) {
    const std::string home = user_home();
    Profile p = load_profile_file(find_profile(name, home));
    resolve_profile_data(p, data_roots(home));       // os file / library file lists the profile refers to (fails closed)
    return p;
}

// `list` shows what `run NAME` / profiles' `use` and `os` would find, in the same search order (first match wins, so a
// user copy hides a shipped one). -v adds the file each entry came from.
static int cmd_list(const Strings& a, bool verbose) {
    namespace fs = std::filesystem;
    std::string home;
    try { home = resolve_user().home.string(); } catch (...) {}
    const Strings roots = data_roots(home);
    if (a.size() > 1) throw Error("usage: holdfast list [host|bundle|libs|os|recipes|displays] [-v]");
    // Piped output stays plain, headerless and one entry per line; on a terminal there is a header and colour.
    const Style st = style_for(stdout);
    bool header_done = false;
    auto line = [&](const std::string& name, const char* kind, const std::string& desc, const fs::path& file) {
        if (st.tty && !header_done) {
            header_done = true;
            std::printf("%s%-20s %-7s %s%s\n", st.b, "NAME", "KIND", "DESCRIPTION", st.r);
        }
        const bool invalid = std::string(kind) == "INVALID";
        std::printf("%-20s %s%-7s%s %s", name.c_str(), invalid ? st.x : "", kind, invalid ? st.r : "", desc.c_str());
        if (verbose) std::printf("  %s[%s]%s", st.c, file.c_str(), st.r);
        std::printf("\n");
    };
    if (!a.empty() && (a[0] == "libs" || a[0] == "os" || a[0] == "recipes" || a[0] == "displays")) {
        const std::string which = a[0];
        const std::string kind = which == "libs" ? "lib" : which == "displays" ? "display" : which == "recipes" ? "recipe" : "os";
        for (const auto& n : list_data(roots, kind)) {
            try {
                if (which == "libs") { LibDef d = load_lib(n, roots); line(n, "lib", d.description, d.file); }
                else if (which == "recipes") { Recipe r = load_recipe(n, roots); line(n, r.shared ? "shared" : "local", r.description, find_data(roots, "recipe", n).value_or("")); }
                else if (which == "displays") { DisplayDef d = load_display(n, roots); line(n, d.mode == DisplayMode::Nested ? "xephyr" : d.mode == DisplayMode::Host ? "host" : "auto", d.description, find_data(roots, "display", n).value_or("")); }
                else { OsDef o = load_os(n, roots); line(n, o.kind == OsKind::Host ? "host" : "bundle", o.description, o.file); }
            } catch (const Error& ex) { line(n, "INVALID", ex.what(), ""); }
        }
        return 0;
    }
    // `list host` / `list bundle` narrows the profile list by userland. A plain `list` shows both, plus invalid files.
    bool filter = false;
    RootMode only = RootMode::Host;
    if (!a.empty()) {
        if (a[0] == "host") only = RootMode::Host;
        else if (a[0] == "bundle") only = RootMode::Bundle;
        else throw Error("usage: holdfast list [host|bundle|libs|os|recipes|displays] [-v]");
        filter = true;
    }
    const Strings dirs = profile_dirs(home);
    std::set<std::string> seen;
    for (auto& d : dirs) {
        std::error_code ec;
        if (!fs::is_directory(d, ec)) continue;
        std::vector<fs::path> files;
        for (auto& e : fs::directory_iterator(d, ec)) if (e.path().extension() == ".profile") files.push_back(e.path());
        std::sort(files.begin(), files.end());
        for (const auto& f : files) {
            if (!seen.insert(f.stem().string()).second) continue;          // shadowed by an earlier directory
            try {
                Profile p = load_profile_file(f);
                if (filter && p.root != only) continue;
                line(state_label(p), p.root == RootMode::Host ? "host" : "bundle", p.description, f);
            } catch (const Error& ex) {
                if (!filter) line(f.stem().string(), "INVALID", ex.what(), f);   // a filter output stays clean
            }
        }
    }
    return 0;
}

// Existing identities of one profile (`default` plus every named state dir). Names only when piped; -v adds each home.
static int cmd_instances(const Strings& a, bool verbose) {
    if (a.size() != 1) throw Error("usage: holdfast instances PROFILE [-v]");
    const User u = resolve_user();
    const Profile p = load_profile(a[0]);
    const Strings names = list_instances(make_paths(u, p.name).data, p.name);
    for (const auto& n : names) {
        if (verbose) std::printf("%-20s %s\n", n.c_str(), make_paths(u, p.name, "", n).home.c_str());
        else std::printf("%s\n", n.c_str());
    }
    return 0;
}

// The persistent home of one profile/instance, for scripts and `cd "$(holdfast path claude@work)"`.
static int cmd_path(const std::string& name, const RunOptions& o) {
    const User u = resolve_user();
    Profile p = load_profile(name);
    apply_instance(p, o);
    std::printf("%s\n", make_paths(u, p.name, "", p.instance).home.c_str());
    return 0;
}

// `adopt` marks an existing artifact directory current; `rebuild` force-runs one recipe (and replaces an adopted or
// stale directory). Deliberately no extra status/remove state: the stamp is the state.
static int cmd_artifact(const Strings& a) {
    if (a.size() != 2 || (a[0] != "adopt" && a[0] != "rebuild"))
        throw Error("usage: holdfast artifact adopt|rebuild NAME");
    const User u = resolve_user();
    const Paths paths = make_paths(u, "artifact");
    const Strings roots = data_roots(u.home.string());
    if (a[0] == "adopt") {
        const fs::path dir = artifact_adopt(a[1], u, paths, roots);
        log::info(cat("artifact '", a[1], "' marked as built for the current recipe at ", dir.string()));
    } else {
        const fs::path dir = artifact_rebuild(a[1], u, paths, roots);
        log::info(cat("artifact '", a[1], "' rebuilt at ", dir.string()));
    }
    return 0;
}

// Host preferences in ~/.config/holdfast/config (never inside a sandbox home). Currently: the GPU preference.
static int cmd_config(const Strings& a, bool verbose) {
    if (!a.empty() && a[0] != "gpu") throw Error("usage: holdfast config [gpu [INDEX|ID...|all|default]]");
    const User u = resolve_user();
    const fs::path file = host_config_path(u.home);
    HostConfig cfg = load_host_config(u.home);
    const std::vector<GpuInfo> all = rank_amd_gpus(discover_amd_gpus());
    const Strings set = a.size() > 1 ? Strings(a.begin() + 1, a.end()) : Strings{};
    bool changed = false;
    if (!set.empty()) {
        HostConfig next = cfg;
        next.gpu_preferred.clear();
        const std::string first = lower(set[0]);
        if (set.size() == 1 && (first == "default" || first == "reset" || first == "clear")) {
            // clear the preference
        } else if (set.size() == 1 && first == "all") {
            next.gpu_preferred = {"all"};
        } else {
            GpuSelection sel;
            std::string err;
            if (!select_amd_gpus(all, set, {}, sel, err))
                throw Error(cat("config gpu: ", err));
            for (const auto& g : sel.gpus)
                if (std::find(next.gpu_preferred.begin(), next.gpu_preferred.end(), g.id) == next.gpu_preferred.end())
                    next.gpu_preferred.push_back(g.id);
        }
        save_host_config(u, next);
        cfg = next;
        changed = true;
    }
    for (size_t i = 0; i < all.size(); ++i) {
        const GpuInfo& g = all[i];
        const double gib = static_cast<double>(g.vram_bytes) / (1024.0 * 1024.0 * 1024.0);
        std::printf("%zu\t%s\t%s\t%.1f GiB%s\n", i, g.render.c_str(), g.id.c_str(), gib,
                    verbose ? cat("\t", g.node.string()).c_str() : "");
    }
    if (all.empty()) std::printf("(no AMD render nodes found)\n");
    std::printf("# config: %s\n", file.c_str());
    std::printf("# preferred: %s\n", cfg.gpu_preferred.empty() ? "default (highest single GPU)" : join(cfg.gpu_preferred, " ").c_str());
    std::printf("# memlock: %s\n", cfg.memlock_bytes ? format_limit_bytes(cfg.memlock_bytes).c_str() : "unset (no RLIMIT_MEMLOCK requirement)");
    if (changed) std::printf("# saved\n");
    return 0;
}

int main(int argc, char** argv) {
    std::signal(SIGPIPE, SIG_IGN);
    Strings args(argv + 1, argv + argc);
    if (auto rc = handle_meta(args)) return *rc;       // no arguments, help, version (src/cli/args.cpp)

    const std::string cmd = args[0];
    args.erase(args.begin());

    try {
        if (cmd == "doctor") return doctor();

        Cli cli = parse_args(cmd, args);                // options, positionals, and everything after `--`
        if (cli.verbose) log::set_verbose(true);
        RunOptions& o = cli.run;
        const Strings& pos = cli.pos;

        if (!o.opens.empty() && cmd != "run" && cmd != "print") throw Error("--open applies to `run` and `print`");
        if (o.opens.size() > 8) throw Error("--open: at most 8 paths");
        if (!o.bridges.empty() && cmd != "run" && cmd != "print" && cmd != "check")
            throw Error("--bridge applies to `run`, `print` and `check`");
        if (o.debug && cmd != "run" && cmd != "print") throw Error("--debug applies to `run` (open a shell in the sandbox) and `print` (show how)");

        if (cmd == "list") return cmd_list(pos, cli.verbose);
        if (cmd == "artifact") return cmd_artifact(pos);
        if (cmd == "instances") return cmd_instances(pos, cli.verbose);
        if (cmd == "desktop") return cmd_desktop(pos);
        if (cmd == "config") return cmd_config(pos, cli.verbose);

        if (cmd == "libs") {
            if (pos.size() > 1 || (cli.check && cli.refresh)) throw Error("usage: holdfast libs [--check|--refresh] [OS]");
            return cmd_libs(pos.empty() ? "" : pos[0], cli.check, cli.refresh);
        }
        if (cmd == "net-cleanup") {
            if (pos.size() != 1) throw Error("usage: holdfast net-cleanup NAME");
            net_cleanup(pos[0]);
            return 0;
        }
        if (cmd == "path") {
            if (pos.size() != 1) throw Error("usage: holdfast path PROFILE[@INSTANCE]");
            return cmd_path(pos[0], o);
        }
        if (pos.size() != 1) throw Error("expected exactly one PROFILE (see --help)");
        Profile p = load(pos[0]);

        if (cmd == "run") return run_profile(p, o);
        if (cmd == "print") { o.dry = true; return run_profile(p, o); }
        if (cmd == "check") {
            apply_instance(p, o);
            validate_profile(p, true);
            o.dry = true; o.yes = true; o.command = o.command.empty() ? Strings{} : o.command;
            if (p.command.empty()) o.command = {"true"};
            if (p.root == RootMode::Bundle && !fs::exists(make_paths(resolve_user(), p.name, p.bundle_id, p.instance).rootfs))
                std::fprintf(stderr, "note: the userland is not set up yet; it is created the first time you run this profile\n");
            else
                run_profile(p, o);
            const Style st = style_for(stderr);
            std::fprintf(stderr, "profile '%s' %sOK%s\n", state_label(p).c_str(), st.g, st.r);
            return 0;
        }
        if (cmd == "net-test") return net_test(p, o);
        throw Error("unknown command: " + cmd + " (see holdfast help)");
    } catch (const PolicyError& e) {
        log::error(std::string("policy: ") + e.what());
        return 3;
    } catch (const Error& e) {
        log::error(e.what());
        return 1;
    } catch (const std::exception& e) {
        log::error(std::string("internal error: ") + e.what());
        return 70;
    }
}

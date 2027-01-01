#include "core/plan.hpp"

#include <sys/stat.h>
#include <sys/sysmacros.h>

#include <algorithm>
#include <regex>
#include <set>
#include <vector>

#include "core/artifact.hpp"
#include "core/gpu.hpp"
#include "core/launch.hpp"
#include "core/seccomp.hpp"
#include "ui/clipboard.hpp"
#include "util/log.hpp"
#include "util/sys.hpp"

namespace hf {

// ---------------------------------------------------------------------------------
// helpers
// ---------------------------------------------------------------------------------

std::vector<fs::path> find_git_entries(const fs::path& root, size_t cap) {
    std::vector<fs::path> out;
    std::error_code ec;
    fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
    for (; !ec && it != end; it.increment(ec)) {
        const fs::directory_entry& e = *it;
        if (e.path().filename() != ".git") continue;
        std::error_code e2;
        // bwrap resolves a bind *source* through symlinks, so `.git -> ~/.ssh` would mount the target
        // without ever passing Policy. A symlinked .git is never legitimate: refuse the tree.
        if (e.is_symlink(e2))
            throw PolicyError(cat("'", e.path().string(), "' is a symlink; refusing to mount a working tree with a symlinked .git"));
        // Fail closed: a truncated scan would leave later repos writable.
        if (out.size() >= cap)
            throw Error(cat("more than ", cap, " .git entries under ", root.string(), "; mount a smaller subdirectory"));
        out.push_back(e.path());
        if (e.is_directory(e2)) it.disable_recursion_pending();   // never descend into a .git directory
    }
    if (ec) throw Error(cat("cannot scan ", root.string(), " for .git entries (", ec.message(), "); refusing to mount it"));
    return out;
}

std::vector<fs::path> find_cameras(const fs::path& dev) {
    static const std::regex node("^video[0-9]{1,3}$");
    constexpr unsigned kVideo4Linux = 81;                      // the kernel's character major for V4L2
    std::vector<fs::path> out;
    std::error_code ec;
    for (fs::directory_iterator it(dev, ec), end; !ec && it != end; it.increment(ec)) {
        if (!std::regex_match(it->path().filename().string(), node)) continue;
        struct stat st{};
        // A device bind hands over real hardware, so the name is not enough: no symlinks, and the right driver.
        if (::lstat(it->path().c_str(), &st) != 0 || !S_ISCHR(st.st_mode) || major(st.st_rdev) != kVideo4Linux) continue;
        out.push_back(it->path());
    }
    std::sort(out.begin(), out.end());
    return out;
}

Strings match_font_files(const fs::path& root, const Strings& families, size_t cap) {
    static const std::set<std::string> exts = {".ttf", ".otf", ".ttc", ".woff", ".woff2", ".pcf", ".gz"};
    Strings out;
    std::error_code ec;
    if (!fs::is_directory(root, ec)) return out;
    // Empty `families` means every font: the explicit fallback when none of a profile's allowed families exists.
    fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
    while (!ec && it != end) {
        std::error_code e2;
        if (it->is_regular_file(e2) && exts.count(lower(it->path().extension().string()))) {
            std::string lp = lower(it->path().string());
            if (families.empty()) {
                out.push_back(it->path().string());
            } else {
                for (auto& f : families) {
                    if (lp.find(lower(f)) != std::string::npos) { out.push_back(it->path().string()); break; }
                }
            }
            if (out.size() >= cap) break;
        }
        it.increment(ec);
    }
    std::sort(out.begin(), out.end());
    return out;
}

namespace {

const char* kXdgSub[] = {".config", ".cache", ".local/share", ".local/state", ".local/bin"};

// Identity files are generated, never the host's. There is deliberately NO /etc/machine-id: it is a stable per-install
// identifier (a fingerprinting handle, and it names the journal and the DBus machine). The cost: GLib/DBus cannot start a
// session bus or the accessibility bus ("Cannot spawn a message bus without a machine-id", org.a11y.Bus), so screen-reader
// support is off in sandboxed GUI apps. If an app genuinely needs one, bind a RANDOM file: [fs] ro = /path/to/fake => /etc/machine-id
void mount_identity(ArgBuilder& b, const Profile& p, const PlanCtx& c) {
    const std::string U = p.fake_user;
    const std::string uid = std::to_string(c.user.uid), gid = std::to_string(c.user.gid);
    write_file(c.session / "passwd",
               "root:x:0:0:root:/root:/bin/sh\n" + U + ":x:" + uid + ":" + gid + ":" + U + ":/home/" + U + ":/bin/sh\n"
               "nobody:x:65534:65534:nobody:/:/sbin/nologin\n", 0644);
    write_file(c.session / "group", "root:x:0:\n" + U + ":x:" + gid + ":\nnogroup:x:65534:\n", 0644);
    write_file(c.session / "nsswitch.conf", "passwd: files\ngroup: files\nshadow: files\nhosts: files dns\n", 0644);
    write_file(c.session / "hosts", "127.0.0.1 localhost " + p.hostname + "\n::1 localhost\n" + c.pinned_hosts, 0644);
    b.ro_bind(c.session / "passwd", "/etc/passwd");
    b.ro_bind(c.session / "group", "/etc/group");
    b.ro_bind(c.session / "nsswitch.conf", "/etc/nsswitch.conf");
    b.ro_bind(c.session / "hosts", "/etc/hosts");
}

// resolv.conf: the host's, or (pasta) one that points at pasta's DNS forwarder, because a host stub
// resolver on 127.0.0.x is not reachable from inside the private namespace.
void bind_resolv_conf(ArgBuilder& b, const PlanCtx& c) {
    if (c.pasta) {
        write_file(c.session / "resolv.conf", c.net_filtered ? "# holdfast: no DNS; [network] allow names are in /etc/hosts\n" : pasta_resolv_conf(), 0644);
        b.ro_bind(c.session / "resolv.conf", "/etc/resolv.conf");
    } else if (fs::exists("/etc/resolv.conf")) {
        b.ro_bind("/etc/resolv.conf", "/etc/resolv.conf");
    }
}

// `libs = minimal`: bind exactly the files resolve_profile_data() took from the OS's saved file list for the
// libs this profile `use`s. Nothing is analysed at run time; the list is created once per OS by
// `holdfast libs --refresh` and committed under data/os/.
// overlayfs's deletion marker, as write_delta creates it.
bool is_whiteout(const fs::path& p) {
    struct stat st{};
    return ::lstat(p.c_str(), &st) == 0 && S_ISCHR(st.st_mode) && st.st_rdev == 0;
}

// Mount `rel` as the shared userland plus the package layers on top of it (later deps win). Directories that more than
// one of them has are merged by a read-only overlayfs; otherwise the topmost entry is used alone. A symlink is
// recreated with --symlink and never used as a source: bwrap would resolve it on the HOST.
void mount_stacked(ArgBuilder& b, const PlanCtx& c, const std::vector<fs::path>& layers, const fs::path& rel) {
    struct Source { fs::path path; bool layer; };
    std::vector<Source> stack;                                       // bottom to top
    fs::file_type top = fs::file_type::not_found;
    const auto add = [&](const fs::path& root, bool layer) {
        const fs::path p = root / rel;
        std::error_code ec;
        const fs::file_type t = fs::symlink_status(p, ec).type();
        if (t == fs::file_type::not_found) return;
        const bool whiteout = layer && is_whiteout(p);
        if (!whiteout && t != fs::file_type::directory && t != fs::file_type::regular && t != fs::file_type::symlink)
            throw Error(cat("unexpected special file in the userland: ", p.string()));
        if (whiteout || t != fs::file_type::directory || top != fs::file_type::directory) stack.clear();
        top = whiteout ? fs::file_type::not_found : t;
        if (!whiteout) stack.push_back({p, layer});
    };
    add(c.paths.rootfs, false);
    for (const auto& l : layers) add(l, true);
    if (stack.empty()) return;

    const fs::path dest = fs::path("/") / rel;
    if (top == fs::file_type::symlink) {
        b.symlink(fs::read_symlink(stack.back().path).string(), dest);
        return;
    }
    for (const auto& s : stack)
        if (s.layer) c.policy->check_bind(s.path, false);
    if (stack.size() == 1) { b.ro_bind(stack.front().path, dest); return; }
    for (const auto& s : stack) b.overlay_src(s.path);
    b.ro_overlay(dest);
}

// Names inside <root>/<dir> over the userland and the layers. A symlinked <dir> is not listed: that would read the host.
std::set<std::string> stacked_names(const PlanCtx& c, const std::vector<fs::path>& layers, const char* dir, bool with_base) {
    std::set<std::string> names;
    const auto list = [&](const fs::path& root) {
        std::error_code ec;
        if (fs::symlink_status(root / dir, ec).type() != fs::file_type::directory) return;
        for (const auto& e : fs::directory_iterator(root / dir)) names.insert(e.path().filename().string());
    };
    if (with_base) list(c.paths.rootfs);
    for (const auto& l : layers) list(l);
    return names;
}

// The installed `packages` layers of this profile, in `[recipes] use` order.
std::vector<fs::path> package_layers(const Profile& p, const PlanCtx& c) {
    std::vector<fs::path> out;
    for (const auto& d : p.recipes) {
        if (d.shared || d.packages.empty()) continue;
        const fs::path dir = c.paths.state / "deps" / d.name;
        std::error_code ec;
        if (fs::exists(dir / "manifest", ec))
            throw Error(cat("the layer for recipe '", d.name, "' was built by an older holdfast; rebuild it with: holdfast run --refresh ",
                            state_label(p)));
        const fs::file_type t = fs::symlink_status(dir / "root", ec).type();
        if (t == fs::file_type::not_found) continue;                 // not installed yet: nothing to mount
        if (t != fs::file_type::directory) throw Error(cat("the layer for recipe '", d.name, "' is not a directory"));
        out.push_back(dir / "root");
    }
    return out;
}

// `libs = minimal`: bind exactly the files resolve_profile_data() took from the OS's saved file list for the
// libs this profile `use`s. Nothing is analysed at run time; the list is created once per OS by
// `holdfast libs --refresh` and committed under data/os/.
void mount_listed_libs(ArgBuilder& b, const Profile& p, const PlanCtx& c) {
    if (p.lib_binds.empty()) {
        if (!p.bins.empty())
            throw ProfileError(cat("libs = minimal resolved no library files for '", p.name, "': list the libs you need under [libs] use = ..., "
                                   "or set `libs = full` in [fs]"));
        return;
    }
    Strings sorted = p.lib_binds;
    std::sort(sorted.begin(), sorted.end());                  // parents before children
    for (const std::string& l : sorted) {
        std::error_code ec;
        if (!fs::exists(l, ec))
            throw Error(cat("library file listed for this OS no longer exists on this host: ", l, " (the saved file list is out of date, e.g. after an upgrade): "
                            "run `holdfast libs --check` to see what changed, `holdfast libs --refresh` to update it, or set `libs = full`"));
        c.policy->check_bind(l, false);
        b.ro_bind(canon(l), l);
    }
}

void mount_host_rootfs(ArgBuilder& b, const Profile& p, const PlanCtx& c, const VarCtx& vc) {
    b.dir("/usr/bin");
    b.symlink("usr/bin", "/bin").symlink("usr/bin", "/sbin").symlink("usr/bin", "/usr/sbin");

    // usr-merge symlinks are needed in both modes (the dynamic loader path in every ELF goes through them);
    // whole library directories only in `libs = full`.
    bind_host_library_dirs(b, p.libs == LibsMode::Full);

    std::set<std::string> seen;
    for (const std::string& tok : p.bins) {
        std::string name = tok;
        std::optional<fs::path> host;
        if (auto eq = tok.find('='); eq != std::string::npos) {
            name = tok.substr(0, eq);
            host = fs::path(expand(tok.substr(eq + 1), vc));
            if (!fs::exists(*host)) host.reset();
        } else {
            host = which(name);
        }
        if (name.empty() || name.find('/') != std::string::npos) throw ProfileError("[bin] invalid name: " + tok);
        if (!seen.insert(name).second) continue;
        if (!host) { log::warn("allowed binary not found on host, skipped: " + name); continue; }
        std::error_code ec;
        fs::path real = fs::canonical(*host, ec);
        if (ec) { log::warn("cannot resolve " + host->string()); continue; }
        try { c.policy->check_bind(real, false); }
        catch (const PolicyError& e) { log::warn(std::string("binary skipped: ") + e.what()); continue; }
        b.ro_bind(real, fs::path("/usr/bin") / name);
        // Multi-call/alternatives targets sometimes locate resources relative to their real path.
        if (real != *host && !path_under(real, c.user.home) && real != fs::path("/usr/bin") / name)
            b.ro_bind_try(real, real);
    }

    if (p.libs == LibsMode::Minimal) mount_listed_libs(b, p, c);

    if (p.fs_defaults) {
        // CA trust: /etc/ssl and /etc/ca-certificates are often only pointers. The roots themselves live under
        // /usr/share/ca-certificates (Debian, Arch trust-source), /etc/pki (Fedora/RHEL) or via p11-kit's module config;
        // without them a browser or curl using the system store trusts nothing and every HTTPS site fails.
        for (const char* d : {"/etc/ld.so.cache", "/usr/share/terminfo", "/usr/share/zoneinfo", "/etc/ssl",
                              "/etc/ca-certificates", "/usr/share/ca-certificates", "/etc/pki", "/usr/share/p11-kit",
                              "/etc/os-release", "/usr/lib/os-release"})
            if (fs::exists(d)) b.ro_bind_try(d, d);
        if (c.network) bind_resolv_conf(b, c);
    }
}

void mount_bundle_rootfs(ArgBuilder& b, const Profile& p, const PlanCtx& c) {
    const fs::path R = c.paths.rootfs;
    if (!fs::is_directory(R / "usr"))
        throw Error(cat("the userland for profile '", p.name, "' is not set up yet; run the profile once (holdfast run ", p.name, ") and it is created"));
    const std::vector<fs::path> layers = package_layers(p, c);
    for (const char* t : {"bin", "sbin", "lib", "lib64", "usr"}) mount_stacked(b, c, layers, t);
    // Not part of the shared userland's runtime view: only what a layer touches appears. /var is mounted per child so
    // the sandbox's own /var/tmp stays.
    for (const char* t : {"opt", "srv"}) {
        std::error_code ec;
        for (const auto& l : layers)
            if (fs::symlink_status(l / t, ec).type() == fs::file_type::directory) { mount_stacked(b, c, layers, t); break; }
    }
    for (const auto& n : stacked_names(c, layers, "var", false))
        if (n != "tmp" && n != "run") mount_stacked(b, c, layers, fs::path("var") / n);
    // /etc is rebuilt on a tmpfs: userland and layer files minus anything identity/network related, which neither the
    // bundle nor a package may decide.
    static const std::set<std::string> skip = {"passwd", "group", "shadow", "gshadow", "nsswitch.conf", "resolv.conf",
                                               "hosts", "hostname", "machine-id" /* see mount_identity: no stable host id */, "mtab", "passwd-", "group-", "shadow-"};
    b.tmpfs("/etc");
    for (const auto& n : stacked_names(c, layers, "etc", true))
        if (!skip.count(n)) mount_stacked(b, c, layers, fs::path("etc") / n);
    if (c.network) {
        // resolv.conf from host (or from the ip-netns overlay when running under wireguard).
        bind_resolv_conf(b, c);
    }
}

void mount_fonts(ArgBuilder& b, const Profile& p, const PlanCtx& c, const fs::path& fonts_root) {
    Strings files = match_font_files(fonts_root, p.font_families);
    if (files.empty() && p.font_fallback_any) {
        files = match_font_files(fonts_root, {}, 600);
        if (!files.empty())
            log::warn(cat("[fonts] none of '", join(p.font_families, ","), "' is installed under ", fonts_root.string(),
                          "; falling back to every available font (a larger fingerprinting surface)"));
    }
    if (files.empty())
        throw Error(p.font_fallback_any
                        ? cat("[fonts] no font files at all under ", fonts_root.string(), "; install a font package")
                        : cat("[fonts] no font files matching '", join(p.font_families, ","), "' under ", fonts_root.string()));
    b.tmpfs("/usr/share/fonts");
    for (auto& f : files) {
        fs::path rel = fs::relative(f, fonts_root);
        b.ro_bind(canon(f), fs::path("/usr/share/fonts") / rel);
    }
    std::string conf = "<?xml version=\"1.0\"?>\n<!DOCTYPE fontconfig SYSTEM \"fonts.dtd\">\n<fontconfig>\n"
                       "  <dir>/usr/share/fonts</dir>\n  <cachedir>/tmp/fontcache</cachedir>\n";
    const std::string first = lower(p.font_families.front());
    auto alias = [&](const char* generic, const char* fam) {
        conf += cat("  <alias><family>", generic, "</family><prefer><family>", fam, "</family></prefer></alias>\n");
    };
    if (first.find("liberation") != std::string::npos) { alias("sans-serif", "Liberation Sans"); alias("serif", "Liberation Serif"); alias("monospace", "Liberation Mono"); }
    else { alias("sans-serif", "DejaVu Sans"); alias("serif", "DejaVu Serif"); alias("monospace", "DejaVu Sans Mono"); }
    conf += "</fontconfig>\n";
    write_file(c.session / "fonts.conf", conf, 0644);
    b.ro_bind(c.session / "fonts.conf", "/etc/fonts/fonts.conf");
}

}  // namespace

// ---------------------------------------------------------------------------------
// the plan
// ---------------------------------------------------------------------------------

void bind_host_library_dirs(ArgBuilder& b, bool whole) {
    for (const char* l : {"/lib", "/lib64"}) {
        std::error_code ec;
        if (fs::is_symlink(l, ec)) { if (fs::exists(l, ec)) b.symlink(fs::read_symlink(l).string(), l); }
        else if (fs::is_directory(l, ec) && whole) b.ro_bind_try(l, l);
    }
    if (whole)
        for (const char* d : {"/usr/lib", "/usr/lib64"})
            if (fs::is_directory(d)) b.ro_bind(d, d);
}

Plan build_plan(const Profile& p, const PlanCtx& c) {
    if (!c.policy) throw Error("internal: policy missing");
    Plan plan;
    ArgBuilder& b = plan.b;
    VarCtx vc;
    vc.user = &c.user; vc.paths = &c.paths; vc.cwd = c.cwd;
    const std::string U = p.fake_user;
    const fs::path fhome = fs::path("/home") / U;
    const std::string uid = std::to_string(c.user.uid);

    // -- isolation core ---------------------------------------------------------
    b.flag("--unshare-all").flag("--unshare-user").flag("--unshare-ipc").flag("--unshare-pid")
     .flag("--unshare-uts").flag("--unshare-cgroup");
    if (c.network) b.flag("--share-net");          // else --unshare-all already isolates it
    if (p.net == NetMode::Host)
        log::warn("net=host shares the host network namespace, which also exposes host *abstract* unix sockets "
                  "(e.g. the X11 server's @/tmp/.X11-unix/X0, some D-Bus) regardless of display=none. "
                  "Use net=wireguard for a private namespace.");
    b.flag("--die-with-parent");
    if (p.new_session && !c.pty_proxy) b.flag("--new-session");   // blocks TIOCSTI keystroke injection; with a pty proxy the sandbox's tty IS the proxy
    b.raw({"--cap-drop", "ALL"});
    // bwrap applies --clearenv/--setenv strictly in order: --clearenv must come BEFORE every --setenv (DISPLAY, XAUTHORITY,
    // PULSE_SERVER, HOME, ...) or it wipes them. Keep it here, ahead of the display/audio/environment sections below.
    b.flag("--clearenv");
    // Inside pasta's user namespace we may be mapped to uid 0; pin the identity the fake passwd describes.
    if (c.pasta) b.raw({"--uid", uid, "--gid", std::to_string(c.user.gid)});
    if (p.disable_userns && c.userns_disable_supported) b.flag("--disable-userns");
    b.raw({"--hostname", p.hostname});
    b.raw({"--proc", "/proc"}).raw({"--dev", "/dev"});
    b.tmpfs("/tmp").tmpfs("/run").dir(fs::path("/run/user") / uid).dir("/var/tmp");
    b.raw({"--chmod", "0700", (fs::path("/run/user") / uid).string()});

    // -- userland ---------------------------------------------------------------
    fs::path fonts_root;
    if (p.root == RootMode::Host) {
        mount_host_rootfs(b, p, c, vc);
        fonts_root = "/usr/share/fonts";
    } else {
        mount_bundle_rootfs(b, p, c);
        fonts_root = c.paths.rootfs / "usr/share/fonts";
    }
    mount_identity(b, p, c);
    if (c.display && !p.font_families.empty()) mount_fonts(b, p, c, fonts_root);

    for (const auto& t : p.tmpfs) b.tmpfs(expand(t, vc));

    // -- persistent fake $HOME --------------------------------------------------
    // print/check build the same plan but must not create state (an empty directory would also change what a first
    // real run does).
    if (!c.dry) {
        make_private_dir(c.paths.home);
        for (auto s : kXdgSub) make_private_dir_beneath(c.paths.home, s);      // the sandbox owns what is in there: never
        for (auto& d : p.home_dirs) make_private_dir_beneath(c.paths.home, d);  // follow a symlink it left behind
    }
    b.bind(c.paths.home, fhome);
    // bwrap creates missing mount points, and $HOME is the sandbox's own tree: a symlink on the way would move the mount.
    const auto mount_point = [&](const fs::path& dst) {
        const fs::path d = norm(dst);
        if (d != fhome && path_under(d, fhome)) refuse_symlinks_beneath(c.paths.home, d.lexically_relative(fhome));
        return dst;
    };

    // A named instance's tool comes from the shared squashfs image (read-only), mounted at the declared $HOME-relative
    // tool dirs; the writable config/history state of $HOME (.local/share, .config, ...) stays in the instance home.
    // The default instance owns a writable tool copy.
    for (const auto& d : c.tool_dirs)
        if (!c.tool_mnt.empty()) b.ro_bind(c.tool_mnt / d, mount_point(fhome / d));

    for (const auto& m : p.home_binds) {
        fs::path src = c.user.home / expand(m.src, vc);
        if (!fs::exists(src)) {
            if (m.optional) continue;
            throw Error("[home] bind source does not exist: " + src.string());
        }
        const fs::path dst = mount_point(fhome / (m.dst.empty() ? expand(m.src, vc) : expand(m.dst, vc)));
        c.policy->check_bind(src, m.rw);
        if (m.rw) b.bind(canon(src), dst); else b.ro_bind(canon(src), dst);
    }

    // -- user-declared mounts (whitelist) --------------------------------------
    for (const auto& m : p.mounts) {
        Strings srcs = expand_glob(m.src, vc);
        if (srcs.size() > 1 && !m.dst.empty()) throw ProfileError("glob with explicit destination is ambiguous: " + m.src);
        bool any = false;
        for (const auto& s : srcs) {
            if (!fs::exists(s)) continue;
            any = true;
            const fs::path dst = mount_point(m.dst.empty() ? fs::path(s) : fs::path(expand(m.dst, vc)));
            c.policy->check_bind(s, m.rw);
            if (m.rw) b.bind(canon(s), dst); else b.ro_bind(canon(s), dst);
        }
        if (!any && !m.optional) throw Error("[fs] source does not exist: " + m.src);
    }

    // -- working tree + .git guard ---------------------------------------------
    if (c.mount_cwd) {
        c.policy->check_cwd(c.cwd);
        b.bind(c.cwd, mount_point(p.cwd_dest));
        if (p.git_protect) {
            size_t n = 0;
            for (const auto& g : find_git_entries(c.cwd)) {
                // `--ro-bind` over a bind: the mountpoint cannot be renamed/unlinked from inside.
                b.ro_bind(g, fs::path(p.cwd_dest) / fs::relative(g, c.cwd));
                ++n;
            }
            log::info(cat("working tree mounted at ", p.cwd_dest, " (", n, " .git entr", n == 1 ? "y" : "ies", " read-only)"));
        }
    }

    // -- --open files (single-file mode): after the working tree, so one inside it is bound over that bind ------------
    // (A directory you open is not here: resolve_opens made it the working tree above.)
    for (const auto& f : c.open_files) {
        c.policy->check_file(f);
        // A .git entry is read-only when the tree is mounted; this bind would silently make one writable again.
        if (p.git_protect && std::any_of(f.begin(), f.end(), [](const fs::path& part) { return part == ".git"; }))
            throw PolicyError(cat("--open: '", f.string(), "' is inside a .git directory, which this profile protects"));
        b.bind(f, f);
    }

    // -- display / audio / clipboard -------------------------------------------
    if (c.display) {                                   // protocol-neutral: binds and variables, whatever X11 or Wayland needs
        for (const auto& d : c.display->binds) {
            if (d.rw) b.bind(d.host, d.sandbox); else b.ro_bind(d.host, d.sandbox);
        }
        for (const auto& [k, v] : c.display->env) b.setenv(k, v);
    }
    if (p.audio != AudioMode::None) {
        const bool pipewire = p.audio == AudioMode::Pipewire;
        const fs::path sock = c.user.runtime_dir / (pipewire ? "pipewire-0" : "pulse/native");
        const fs::path in_box = fs::path("/run/user") / uid / (pipewire ? "pipewire-0" : "pulse/native");
        if (fs::exists(sock)) {
            b.ro_bind(sock, in_box);
            if (pipewire) {
                b.setenv("PIPEWIRE_RUNTIME_DIR", (fs::path("/run/user") / uid).string());
                b.setenv("PIPEWIRE_REMOTE", "pipewire-0");
            } else {
                b.setenv("PULSE_SERVER", "unix:" + in_box.string());
            }
            log::warn(std::string("audio=") + (pipewire ? "pipewire" : "pulse") +
                      " also grants MICROPHONE access to every process in the sandbox "
                      "(the browser's permission prompt does not protect you from a compromised process).");
        } else {
            log::warn(std::string("audio=") + (pipewire ? "pipewire" : "pulse") + " requested but " + sock.string() +
                      " does not exist");
        }
    }
    // -- shared recipes (read-only /artifacts/NAME) ------------------------------
    // Generated under the data dir, so policy lets only that directory through (never the rest of the data dir /
    // another profile's state).
    bool have_shared = false;
    for (const auto& r : p.recipes) if (r.shared) { have_shared = true; break; }
    if (have_shared) {
        b.dir("/artifacts");
        for (const auto& a : p.recipes) {
            if (!a.shared) continue;
            const fs::path dir = artifact_dir(c.paths, a.name);
            if (fs::symlink_status(dir).type() != fs::file_type::directory)
                throw Error(cat("shared recipe '", a.name, "' is not built yet: ", dir.string(),
                                "\n  Run the profile once (it is built in a sandbox) or use a profile that builds it."));
            c.policy->check_bind(dir, false);
            b.ro_bind(canon(dir), fs::path("/artifacts") / a.name);
        }
    }

    // -- camera / GPU / screen sharing ------------------------------------------
    if (p.camera == CameraMode::V4l2) {
        Strings bound;
        for (const auto& dev : c.cameras) {
            // Checked as a read: the node is not a writable tree, but `[fs] deny` must be able to hold back one camera.
            try { c.policy->check_bind(dev, false); }
            catch (const PolicyError& e) { log::warn(std::string("camera skipped: ") + e.what()); continue; }
            b.dev_bind(dev, dev);
            bound.push_back(dev.string());
        }
        if (bound.empty())
            log::warn("camera=v4l2 requested but there is no usable /dev/video* device (one plugged in later is not seen)");
        else
            log::warn(cat("camera=v4l2: every process in the sandbox can switch on ", join(bound, " "),
                          " (the browser's permission prompt does not protect you from a compromised process)."));
    }
    if (p.gpu == GpuMode::Amdgpu) {
        if (c.display && display::effective_mode(*p.display) == DisplayMode::Host)
            log::warn("gpu=amdgpu with a host display: the trusted-code GPU workload can also see and drive your desktop session");
        std::vector<fs::path> allowed;
        std::set<fs::path> dirs;
        for (const auto& dev : c.gpu_devices) {
            try { c.policy->check_bind(dev, false); }
            catch (const PolicyError& e) { log::warn(std::string("GPU device skipped: ") + e.what()); continue; }
            if (dev.parent_path() != "/dev") dirs.insert(dev.parent_path());
            allowed.push_back(dev);
        }
        // Create parent dirs (e.g. /dev/dri) before binding nodes into them.
        for (const auto& d : dirs) b.dir(d);
        for (const auto& dev : allowed) b.dev_bind(dev, dev);
        // libhsakmt/HIP enumerate GPUs via the KFD sysfs topology and modern libdrm verifies each DRM render node through
        // /sys/dev/char/226:<minor>/device/drm + its PCI uevent/vendor/device files. Bind only those read-only subtrees
        // (never all of /sys): the KFD topology, the /sys/class/kfd/kfd alias, and the selected GPUs' PCI device dirs.
        // Without them hipInit fails with no ROCm device or amdgpu_get_auth (-1) even when /dev/kfd and renderD exist.
        std::set<fs::path> sys_dirs;
        const auto need_dir = [&](const fs::path& d) {
            if (sys_dirs.insert(d).second) b.dir(d);
        };
        const fs::path kfd_sys = kfd_topology_sysfs();
        if (!kfd_sys.empty()) {
            try {
                c.policy->check_bind(kfd_sys, false);
                need_dir("/sys");
                need_dir("/sys/class");
                need_dir("/sys/class/kfd");
                need_dir("/sys/devices");
                need_dir("/sys/devices/virtual");
                need_dir("/sys/devices/virtual/kfd");
                need_dir("/sys/devices/virtual/kfd/kfd");
                b.ro_bind(kfd_sys, "/sys/devices/virtual/kfd/kfd/topology");
                b.symlink("/sys/devices/virtual/kfd/kfd", "/sys/class/kfd/kfd");
            } catch (const PolicyError& e) {
                log::warn(std::string("GPU sysfs KFD topology skipped: ") + e.what());
            }
        }
        for (const auto& dev : allowed) {
            const std::string rname = dev.filename().string();
            const fs::path pci_sys = drm_pci_sysfs(rname);
            if (pci_sys.empty()) continue;
            const std::string minor = rname.substr(7);
            const fs::path dst_parent = fs::path("/sys/dev/char") / ("226:" + minor);
            try {
                c.policy->check_bind(pci_sys, false);
                need_dir("/sys");
                need_dir("/sys/dev/char");
                need_dir(dst_parent);
                b.ro_bind(pci_sys, dst_parent / "device");
            } catch (const PolicyError& e) {
                log::warn(cat("GPU sysfs PCI device for ", rname, " skipped: ", e.what()));
            }
        }
        // libhsakmt also reads CPU/cache topology to describe the CPU agent; absent /sys devices are optional but
        // exposing only these two read-only host subtrees avoids spurious "no cache info"/topology fallbacks.
        for (const char* s : {"/sys/devices/system/cpu", "/sys/devices/system/node"}) {
            std::error_code ec;
            if (!fs::is_directory(s, ec)) continue;
            try {
                c.policy->check_bind(s, false);
                need_dir("/sys");
                need_dir("/sys/devices");
                need_dir("/sys/devices/system");
                b.ro_bind(fs::canonical(s, ec), s);
            } catch (const PolicyError& e) {
                log::warn(cat("GPU sysfs CPU topology ", s, " skipped: ", e.what()));
            }
        }
        Strings bound;
        for (const auto& dev : allowed) bound.push_back(dev.string());
        if (bound.empty())
            log::warn("gpu=amdgpu requested but there is no usable /dev/kfd or /dev/dri/renderD* device");
        else
            log::warn(cat("gpu=amdgpu: every process in the sandbox can use the AMD GPU(s) ", join(bound, " "),
                          " (GPU memory, compute queues and device-wide reset/state are shared; only opt in for trusted code)"));
    }
    if (p.screencast == ScreencastMode::Portal && !c.portal_bus.empty()) {
        const fs::path in_box = fs::path("/run/user") / uid / "bus";
        b.bind(c.portal_bus, in_box);                  // rw: connecting to a socket needs write access to its node
        b.setenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=" + in_box.string());
        log::warn("screencast=portal: programs in the sandbox can ask your desktop to share the screen; your portal's picker is "
                  "the only gate, and some portal setups share without asking");
    }
    if (!c.ssh_agent.empty()) {
        const fs::path in_box = fs::path("/run/user") / uid / "ssh-agent.sock";
        b.bind(c.ssh_agent, in_box);                   // rw: connecting to a socket needs write access to its node
        b.setenv("SSH_AUTH_SOCK", in_box.string());
        if (!c.ssh_known_hosts.empty()) b.ro_bind(c.ssh_known_hosts, "/etc/ssh/ssh_known_hosts");
        log::warn("ssh key: programs in the sandbox can sign in as you with it until it exits (they cannot read the key)");
    }
    if (p.clipboard_out) {
        write_file(c.session / "clip", "", 0600);
        b.bind(c.session / "clip", mount_point(p.clipboard_path));
        log::warn("clipboard=out: programs in the sandbox can replace your host clipboard at any time; check what you paste");
    }
    std::string path_prefix;                           // the clipboard stand-ins must win over any real xclip/wl-paste
    if (p.clipboard_image) {
        // Host -> sandbox, image/png only. `clipimg` is mounted READ-ONLY: only the host writes the answer there, so a
        // sandbox symlink cannot make the (possibly root) bridge write elsewhere. `clipreq` is read, never written, by the host.
        const fs::path box = fs::path("/run/user") / uid / "holdfast-clip";
        make_private_dir(c.session / "clipimg");
        make_private_dir(c.session / "clipbin");
        write_file(c.session / "clipreq", "", 0600);
        for (const char* tool : {"wl-paste", "xclip", "wl-copy"})
            write_file(c.session / "clipbin" / tool, clip_shim(tool, box.string(), p.clipboard_path), 0700);
        b.ro_bind(c.session / "clipbin", box / "bin");
        b.ro_bind(c.session / "clipimg", box / "img");
        b.bind(c.session / "clipreq", box / "req");
        path_prefix = (box / "bin").string() + ":";
        log::warn("clipboard=image: programs in the sandbox can read any IMAGE on your host clipboard whenever they ask "
                  "(text is never readable); don't leave a screenshot of secrets there");
    }

    // -- environment (--clearenv was emitted at the top: see the comment there) ----------------
    b.setenv("HOME", fhome.string()).setenv("USER", U).setenv("LOGNAME", U).setenv("SHELL", "/bin/sh");
    b.setenv("XDG_RUNTIME_DIR", (fs::path("/run/user") / uid).string());
    if (p.root == RootMode::Host) b.setenv("PATH", path_prefix + "/usr/bin:" + (fhome / ".local/bin").string());
    else b.setenv("PATH", path_prefix + "/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin:" + (fhome / ".local/bin").string() + ":" +
                          (fhome / ".cargo/bin").string() + ":" + (fhome / "go/bin").string());
    Strings pass = {"TERM", "LANG", "COLORTERM"};
    pass.insert(pass.end(), p.env_pass.begin(), p.env_pass.end());
    for (auto& k : pass) if (const char* v = std::getenv(k.c_str())) b.setenv(k, v);
    for (auto& [k, v] : p.env_set) b.setenv(k, expand(v, vc));
    for (auto& k : p.env_unset) b.raw({"--unsetenv", k});

    // -- command ----------------------------------------------------------------
    fs::path wd = c.mount_cwd ? fs::path(p.cwd_dest) : fhome;
    b.chdir(wd);
    Strings cmd = c.command_override.empty() ? p.command : c.command_override;
    if (cmd.empty()) throw ProfileError("no command: set [profile] command or pass one after --");
    // Command words are profile data, so $VAR/~/ is expanded here. A dep's `run` lines are a shell script (invariant 1):
    // its `$` belongs to that shell, and expand() would either reject `$ver` or substitute the HOST $HOME for the
    // sandbox's. install_dep() therefore turns this off for the whole script.
    if (c.expand_command)
        for (auto& w : cmd) w = expand(w, vc);
    for (const auto& a : c.open_args) cmd.push_back(a);   // after expansion: a name is data, never expanded; absolute, so never an option
    if (c.display && !c.display->background.empty()) {   // X11: the window manager; nothing for Wayland
        Strings wrapped = {"/bin/sh", "-c", c.display->background + " & exec \"$@\"", "holdfast"};
        wrapped.insert(wrapped.end(), cmd.begin(), cmd.end());
        cmd = wrapped;
    }
    b.command(cmd);
    if (p.seccomp == "none") {
        log::warn("seccomp = none: no syscall filter; the sandbox can reach the full kernel syscall surface");
    } else if (p.seccomp == "default") {
        plan.seccomp = c.session / "seccomp.bpf";
        write_default_seccomp(plan.seccomp);
    } else {
        plan.seccomp = expand(p.seccomp, vc);
    }
    return plan;
}

}  // namespace hf

#include "core/bundle.hpp"

#include <sys/stat.h>
#include <sys/sysmacros.h>

#include <cerrno>
#include <cstring>
#include <fstream>
#include <set>
#include <utility>
#include <vector>

#include "core/datadefs.hpp"
#include "core/plan.hpp"
#include "core/seccomp.hpp"
#include "core/session.hpp"
#include "core/toolimg.hpp"
#include "util/log.hpp"

namespace hf {

std::string alpine_arch() {
    std::string a = host_arch();
    if (a == "x86_64" || a == "aarch64") return a;
    throw Error("unsupported architecture for the Alpine bundle: " + a);
}

// A local recipe (shared = no) is installed into the profile's persistent $HOME, so its stamp depends on the recipe
// and on that home's path. A `packages` recipe is a diff over the userland, so its stamp also includes the os spec:
// the diff must be re-taken when the userland the packages were installed against changes.
std::string local_recipe_stamp(const Profile& p, const Recipe& d) {
    std::string s = cat(d.digest, "|", p.fake_user);
    // The layer FORMAT is part of it too: an older holdfast wrote a per-entry bind manifest that plan.cpp no longer
    // reads, so those layers must be re-taken.
    if (!d.packages.empty()) s += "|pkg-overlay-1|" + bundle_spec(p);
    return sha256_str(s);
}

// Everything the OS file declares (release or URL, pinned hash, packages). Deps are per profile and are not part of
// it. All profiles naming the same os read the same file, so a mismatch means the file changed after the bundle was
// built (or two data directories define the same os name differently).
std::string bundle_spec(const Profile& p) {
    // The Alpine text must stay exactly as it was before Debian existed, or every built userland would turn stale.
    const std::string source = p.distro == Distro::Debian ? cat("debian|", p.debian_url, "|", p.debian_sha256)
                                                          : cat(p.alpine_version, "|", p.alpine_mirror, "|", p.alpine_sha256);
    return sha256_str(cat(source, "|", join(p.os_packages, " ")));
}

std::string bundle_spec(const OsDef& o) {
    const std::string source = o.distro == Distro::Debian ? cat("debian|", o.debian_url, "|", o.debian_sha256)
                                                          : cat(o.alpine_version, "|", o.alpine_mirror, "|", o.alpine_sha256);
    return sha256_str(cat(source, "|", join(o.packages, " ")));
}

UserlandTarball userland_tarball(const Profile& p) {
    if (p.distro == Distro::Debian) {
        // A pinned tarball is one architecture's. Elsewhere the install would only fail later with "Exec format error".
        if (host_arch() != "x86_64")
            throw Error(cat("Debian userlands are x86_64 only so far (data/os/", p.os, ".profile); this host is ", host_arch()));
        if (p.debian_url.rfind("https://", 0) != 0) throw ProfileError("debian_url must be an https:// URL: " + p.debian_url);
        if (p.debian_sha256.empty()) throw ProfileError(cat("debian_sha256 is required (data/os/", p.os, ".profile)"));
        // The cache name carries the pin: every Debian build is called rootfs.tar.gz upstream.
        return {p.debian_url, cat("debian-rootfs-", p.debian_sha256, ".tar.gz"), p.debian_sha256, "debian"};
    }
    std::string branch;
    if (!is_exact_alpine_release(p.alpine_version, &branch))
        throw ProfileError(cat("alpine_version '", p.alpine_version, "' must be an exact release such as 3.24.3 (data/os/", p.os, ".profile)"));
    if (p.alpine_mirror.rfind("https://", 0) != 0) throw ProfileError("alpine_mirror must be an https:// URL: " + p.alpine_mirror);
    const std::string arch = alpine_arch();
    const std::string ver = p.alpine_version.front() == 'v' ? p.alpine_version.substr(1) : p.alpine_version;
    const std::string name = cat("alpine-minirootfs-", ver, "-", arch, ".tar.gz");
    return {cat(p.alpine_mirror, "/", branch, "/releases/", arch, "/", name), name, p.alpine_sha256, "alpine"};
}

const char* package_manager(const Profile& p) { return p.distro == Distro::Debian ? "apt" : "apk"; }

std::string package_install_script(const Profile& p, const Strings& packages) {
    std::string list;
    for (const auto& pk : packages) list += " " + shell_quote(pk);
    if (p.distro != Distro::Debian) return "apk update\napk add --no-cache" + list + "\n";
    // Sandbox::User: apt would drop to _apt to download, and with one mapped uid there is nobody to become.
    // Error-Mode: `apt-get update` otherwise exits 0 when it could not fetch the indexes.
    // Drop cached indexes first: a package-layer copy gets fresh mtimes, so apt's If-Modified-Since would get
    // 304 and keep an index whose Valid-Until has since expired instead of downloading the current one.
    return "export DEBIAN_FRONTEND=noninteractive\n"
           "rm -rf /var/lib/apt/lists/*\n"
           "apt-get -o APT::Sandbox::User=root -o APT::Update::Error-Mode=any update\n"
           "apt-get -o APT::Sandbox::User=root install -y --no-install-recommends --" + list + "\n"
           "apt-get clean\n";
}

void bundle_verify(const Profile& p, const Paths& paths) {
    std::string have, tar;
    try { have = trim(read_file(paths.bundle / "spec.stamp")); } catch (...) {}
    try { tar = trim(read_file(paths.bundle / "tarball.sha256")); } catch (...) {}
    const std::string id = paths.bundle.filename().string();
    const std::string fix = cat("re-run with --refresh to rebuild it (holdfast run --refresh ", state_label(p), "); changes made inside it are discarded");
    if (have.empty())
        throw Error(cat("the userland '", id, "' has no spec.stamp (not built by this holdfast?); ", fix));
    if (have != bundle_spec(p))
        throw Error(cat("the userland '", id, "' was built from a different data/os/", id, ".profile (release, URL, sha256 or packages) "
                        "than the one now in use; ", fix));
    const std::string& pin = p.distro == Distro::Debian ? p.debian_sha256 : p.alpine_sha256;
    if (!pin.empty() && tar != pin)
        throw Error(cat("the userland '", id, "' was built from tarball ", tar, " but data/os/", id, ".profile pins ", pin, "; ", fix));
}

bool bundle_installed(const Paths& paths) { return fs::exists(paths.rootfs / "bin/busybox") || fs::exists(paths.rootfs / "bin/sh"); }

namespace {

std::string read_stamp(const fs::path& f) {
    try { return trim(read_file(f)); } catch (...) { return ""; }
}
fs::path local_recipe_stamp_path(const Paths& paths, const Recipe& d) { return paths.state / "deps" / (d.name + ".stamp"); }

// Runs in the bootstrap sandbox. Constant text: all data arrives through HF_* environment variables, never by
// interpolation. /cache holds downloaded tarballs, /work is the bundle directory.
const char* kBootstrapScript = R"SH(
set -eu
umask 077
cd /cache
if [ -f "$HF_NAME" ] && [ -n "$HF_SHA" ] && echo "$HF_SHA  $HF_NAME" | sha256sum -c - >/dev/null 2>&1; then
  echo "using cached $HF_NAME" >&2
else
  rm -f "$HF_NAME"
  echo "downloading $HF_NAME" >&2
  curl -fsSL --proto =https --tlsv1.2 --retry 2 -o "$HF_NAME" "$HF_URL"
fi
want="$HF_SHA"
if [ -z "$want" ]; then
  echo "warning: no alpine_sha256 pinned; trusting the mirror's .sha256 (integrity only, not authenticity)" >&2
  want=$(curl -fsSL --proto =https --tlsv1.2 --retry 2 "$HF_URL.sha256" | cut -d' ' -f1)
fi
if ! echo "$want  $HF_NAME" | sha256sum -c - >&2; then
  rm -f "$HF_NAME"
  echo "sha256 mismatch for $HF_NAME" >&2
  exit 3
fi
cd /work
chmod -R u+rwX rootfs rootfs.tmp 2>/dev/null || true
rm -rf rootfs rootfs.tmp spec.stamp tarball.sha256
mkdir rootfs.tmp
tar -C rootfs.tmp --no-same-owner --exclude='./dev/*' --exclude='dev/*' -xzf "/cache/$HF_NAME"
[ -d rootfs.tmp/bin ] || { echo "tarball does not look like a rootfs" >&2; exit 4; }
mv rootfs.tmp rootfs
printf '%s\n' "$want" > tarball.sha256
echo "userland ready" >&2
)SH";

// Download, verify and extract the rootfs tarball INSIDE a throwaway sandbox: the host only supplies the
// curl/tar/sha256sum binaries, and the sandbox sees nothing of your files, only the two folders it writes.
void fetch_and_extract(const Profile& p, const User& u, const Paths& paths, const fs::path& session) {
    const UserlandTarball t = userland_tarball(p);

    ArgBuilder b;
    b.flag("--unshare-all").flag("--unshare-user").flag("--share-net").flag("--die-with-parent");
    b.raw({"--cap-drop", "ALL"}).raw({"--hostname", "holdfast-bootstrap"});
    b.raw({"--proc", "/proc"}).raw({"--dev", "/dev"}).tmpfs("/tmp");
    b.dir("/usr/bin");
    b.symlink("usr/bin", "/bin").symlink("usr/bin", "/sbin").symlink("usr/bin", "/usr/sbin");
    bind_host_library_dirs(b, true);
    for (const char* tool : {"sh", "curl", "tar", "gzip", "sha256sum", "cut", "chmod", "rm", "mkdir", "mv"}) {
        auto host = which(tool);
        std::error_code ec;
        const fs::path real = host ? fs::canonical(*host, ec) : fs::path();
        if (!host || ec)
            throw Error(cat("fetching the userland needs '", tool, "' installed on the host (it runs inside a sandbox, but the binary comes from the host)"));
        b.ro_bind(real, fs::path("/usr/bin") / tool);
        if (real != *host) b.ro_bind_try(real, real);              // multi-call/alternatives targets that look for themselves
    }
    for (const char* d : {"/etc/ld.so.cache", "/etc/ssl", "/etc/ca-certificates"})
        if (fs::exists(d)) b.ro_bind_try(d, d);                    // CA certificates for https
    write_file(session / "resolv.conf", pasta_resolv_conf(), 0644);   // network is pasta's private namespace
    b.ro_bind(session / "resolv.conf", "/etc/resolv.conf");
    const fs::path cache = paths.cache / t.cache_dir / host_arch();
    make_private_dir(cache);
    make_private_dir(paths.bundle);
    b.bind(cache, "/cache").bind(paths.bundle, "/work");
    b.flag("--clearenv").setenv("HOME", "/tmp").setenv("PATH", "/usr/bin");
    b.setenv("HF_URL", t.url).setenv("HF_NAME", t.name).setenv("HF_SHA", t.sha256);
    b.command({"/bin/sh", "-c", kBootstrapScript});

    fs::path seccomp;
    if (p.seccomp != "none") { seccomp = session / "seccomp.bpf"; write_default_seccomp(seccomp); }
    log::info(cat("fetching ", t.url, " inside a sandbox (network via pasta)"));
    const int rc = run_sandbox(as_user(u, pasta_argv(find_pasta(), launcher_argv(find_bwrap(), session, b, seccomp))),
                               p.terminal == TermMode::Filter);
    if (rc == 3) throw Error(cat("sha256 mismatch for ", t.url, ": the download does not match the hash in data/os/", p.os, ".profile; nothing was installed"));
    if (rc != 0) throw Error(cat("fetching the userland failed (exit ", rc, "); see the messages above"));
}

ArgBuilder writable_args(const Profile& p, const fs::path& root, const Paths& paths, const fs::path& session) {
    ArgBuilder b;
    b.flag("--unshare-all").flag("--unshare-user").flag("--share-net").flag("--die-with-parent");
    b.raw({"--uid", "0", "--gid", "0"});                          // apk/apt need to be "root" (userns-mapped to you)
    b.raw({"--hostname", "holdfast-provision"});
    b.bind(root, "/");
    b.raw({"--proc", "/proc"}).raw({"--dev", "/dev"}).tmpfs("/tmp");
    write_file(session / "resolv.conf", pasta_resolv_conf(), 0644);   // runs inside pasta; see launch.hpp
    b.ro_bind(session / "resolv.conf", "/etc/resolv.conf");
    make_private_dir(paths.home);
    const fs::path fh = fs::path("/home") / p.fake_user;
    b.bind(paths.home, fh);
    b.flag("--clearenv");
    b.setenv("HOME", fh.string()).setenv("USER", p.fake_user);
    b.setenv("PATH", "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin:" + (fh / ".cargo/bin").string() + ":" + (fh / "go/bin").string());
    if (const char* t = std::getenv("TERM")) b.setenv("TERM", t);
    return b;
}

// Debian maintainer scripts need the ownership-faking filter (see seccomp.hpp); apk needs none.
fs::path install_filter(const Profile& p, const fs::path& session) {
    if (p.distro != Distro::Debian) return {};
    const fs::path f = session / "install-seccomp.bpf";
    write_install_seccomp(f);
    return f;
}

// The ONE step that is not an ordinary profile run: installing the os packages. A package manager must own the whole
// userland, so this sandbox is deliberately different and says so: the rootfs is bound WRITABLE at /, `--uid 0` makes it
// userns-root (your uid mapped to 0, no real privilege), and the network is pasta's private namespace. Deps do not
// use this; they run as the profile itself (see local_recipe_profile).
void install_os_packages(const Profile& p, const User& u, const Paths& paths, const fs::path& session) {
    log::info(cat("installing the os packages with ", package_manager(p), ": writable rootfs, userns-root, network via pasta (data/os/", p.os, ".profile)"));
    ArgBuilder b = writable_args(p, paths.rootfs, paths, session);
    b.command({"/bin/sh", "-c", "set -e\n" + package_install_script(p, p.os_packages)});
    const int rc = run_sandbox(as_user(u, pasta_argv(find_pasta(), launcher_argv(find_bwrap(), session, b, install_filter(p, session)))),
                               p.terminal == TermMode::Filter);
    if (rc != 0) throw Error(cat("installing the os packages failed (exit ", rc, "); see the messages above and check data/os/", p.os, ".profile"));
}

// ---- userland package layers (data/recipe packages = ...) -----------------------
// Install into a throwaway copy of the shared rootfs, then keep ONLY what differs. The shared userland stays
// untouched and verified; plan.cpp stacks the result on top of it with a read-only overlayfs.
static void copy_tree(const fs::path& src, const fs::path& dst) {
    std::error_code ec;
    fs::create_directories(dst, ec);
    std::vector<std::pair<fs::path, fs::perms>> dirs;                // applied last: a read-only dir must be filled first
    fs::recursive_directory_iterator it(src, ec), end;
    for (; !ec && it != end; it.increment(ec)) {
        const fs::path out = dst / it->path().lexically_relative(src);
        std::error_code e2;
        const fs::file_status st = it->symlink_status(e2);
        if (fs::is_symlink(st)) fs::create_symlink(fs::read_symlink(it->path()), out, e2);
        else if (fs::is_directory(st)) { fs::create_directory(out, e2); dirs.emplace_back(out, st.permissions()); }
        else fs::copy_file(it->path(), out, fs::copy_options::overwrite_existing, e2);
        if (e2) throw Error(cat("copying the userland for a package dep failed at ", out.string(), ": ", e2.message()));
    }
    if (ec) throw Error(cat("copying the userland for a package dep failed: ", ec.message()));
    for (const auto& [d, perms] : dirs) fs::permissions(d, perms | fs::perms::owner_all);
}

// Chunked, because userland binaries are larger than read_file accepts.
static bool same_bytes(const fs::path& a, const fs::path& b) {
    std::ifstream fa(a, std::ios::binary), fb(b, std::ios::binary);
    if (!fa || !fb) throw Error(cat("cannot compare ", a.string(), " with ", b.string()));
    std::vector<char> ca(1 << 16), cb(1 << 16);
    const auto n = static_cast<std::streamsize>(ca.size());
    for (;;) {
        fa.read(ca.data(), n);
        fb.read(cb.data(), n);
        if (fa.bad() || fb.bad()) throw Error(cat("cannot compare ", a.string(), " with ", b.string()));
        if (fa.gcount() != fb.gcount() || !std::equal(ca.begin(), ca.begin() + fa.gcount(), cb.begin())) return false;
        if (!fa) return true;
    }
}

// Anything but a file, directory or symlink throws: a package that ships a device node could otherwise forge an
// overlayfs whiteout, and there is nothing sensible to layer for a fifo or socket.
static bool same_entry(const fs::path& a, const fs::path& b) {
    const fs::file_status sa = fs::symlink_status(a), sb = fs::symlink_status(b);
    if (sa.type() != sb.type()) return false;
    if (sa.type() == fs::file_type::symlink) return fs::read_symlink(a) == fs::read_symlink(b);
    if ((sa.permissions() & fs::perms::others_all) != (sb.permissions() & fs::perms::others_all) ||
        (sa.permissions() & fs::perms::owner_exec) != (sb.permissions() & fs::perms::owner_exec)) return false;
    if (sa.type() == fs::file_type::directory) return true;
    return fs::file_size(a) == fs::file_size(b) && same_bytes(a, b);
}

// Present, counting a dangling symlink.
static bool entry_exists(const fs::path& p) {
    std::error_code ec;
    return fs::symlink_status(p, ec).type() != fs::file_type::not_found;
}

}  // namespace

// The layer of installing into `installed` over `base`, in overlayfs upper-dir form: new and changed entries as they
// are (symlinks stay symlinks and resolve inside the sandbox), and a 0:0 character device (a "whiteout") for every
// entry the install removed. Parent directories exist only as far as needed to hold those.
// Bookkeeping dirs (the package manager's db/cache) and the places the install sandbox itself mounts are never part of a layer.
void write_delta(const fs::path& base, const fs::path& installed, const fs::path& delta_root) {
    static const std::set<std::string> kExclude = {"lib/apk", "usr/lib/apk", "var/lib/apk", "var/cache/apk", "var/log", "etc/apk",
                                                   "var/lib/dpkg", "var/lib/apt", "var/cache/apt", "var/cache/debconf", "etc/apt",
                                                   "dev", "proc", "sys", "tmp", "run", "home", "root", "var/tmp", "var/run"};
    // The only top-level directories plan.cpp mounts. A change anywhere else would be silently lost, so it is refused.
    static const std::set<std::string> kRoots = {"bin", "sbin", "lib", "lib64", "usr", "etc", "var", "opt", "srv"};
    fs::remove_all(delta_root);
    fs::create_directories(delta_root);

    std::set<fs::path> dirs;                                          // layer dirs whose mode comes from `installed`
    const auto need_dir = [&](const fs::path& rel) {
        fs::path acc;
        for (const auto& part : rel) {
            acc /= part;
            fs::create_directory(delta_root / acc);
            dirs.insert(acc);
        }
    };
    const auto top_level = [&](const fs::path& rel) {
        const std::string top = rel.begin()->string();
        const fs::file_type bt = fs::symlink_status(base / top).type();
        if (!kRoots.count(top) || fs::symlink_status(installed / top).type() != fs::file_type::directory ||
            (bt != fs::file_type::directory && bt != fs::file_type::not_found))
            throw Error(cat("package changed ", rel.string(), ", which a layer over the userland cannot express: "
                            "add its package to data/os/ instead"));
    };

    for (fs::recursive_directory_iterator it(installed), end; it != end; ++it) {
        const fs::path rel = it->path().lexically_relative(installed);
        const fs::file_type t = it->symlink_status().type();
        if (kExclude.count(rel.generic_string())) { if (t == fs::file_type::directory) it.disable_recursion_pending(); continue; }
        if (t != fs::file_type::directory && t != fs::file_type::regular && t != fs::file_type::symlink)
            throw Error(cat("package installed a special file, which is never layered: ", rel.string()));
        if (entry_exists(base / rel) && same_entry(base / rel, it->path())) continue;
        top_level(rel);
        if (t == fs::file_type::directory) { need_dir(rel); continue; }
        need_dir(rel.parent_path());
        if (t == fs::file_type::symlink) fs::create_symlink(fs::read_symlink(it->path()), delta_root / rel);
        else fs::copy_file(it->path(), delta_root / rel);
    }

    for (fs::recursive_directory_iterator it(base), end; it != end; ++it) {
        const fs::path rel = it->path().lexically_relative(base);
        const bool is_dir = it->symlink_status().type() == fs::file_type::directory;
        if (kExclude.count(rel.generic_string())) { if (is_dir) it.disable_recursion_pending(); continue; }
        if (entry_exists(installed / rel)) {
            if (is_dir && fs::symlink_status(installed / rel).type() != fs::file_type::directory) it.disable_recursion_pending();
            continue;
        }
        top_level(rel);
        need_dir(rel.parent_path());
        if (::mknod((delta_root / rel).c_str(), S_IFCHR, makedev(0, 0)) != 0)
            throw Error(cat("cannot create the overlay whiteout for ", rel.string(), ": ", std::strerror(errno),
                            " (needs Linux 5.8+ and a data directory on a filesystem that allows it)"));
        if (is_dir) it.disable_recursion_pending();                   // one whiteout covers the whole dir
    }

    // owner_all so that holdfast can delete the layer again; it is only ever mounted read-only.
    for (const auto& d : dirs)
        fs::permissions(delta_root / d, fs::symlink_status(installed / d).permissions() | fs::perms::owner_all);
}

void install_package_recipe(const Profile& p, const Recipe& d, const User& u, const Paths& paths, const fs::path& session) {
    const fs::path copy = session / "userland-copy";
    log::info(cat("recipe '", d.name, "': installing ", join(d.packages, " "), " into a COPY of the userland (", package_manager(p),
                  ", writable, userns-root, pasta); the shared userland stays untouched"));
    copy_tree(paths.rootfs, copy);
    std::string script = "set -e\n";
    for (const auto& n : d.needs)
        script += cat("command -v ", shell_quote(n), " >/dev/null 2>&1 || { echo ",
                      shell_quote(cat("recipe '", d.name, "' needs '", n, "' in the userland: add its package to data/os/", p.os, ".profile")),
                      " >&2; exit 5; }\n");
    script += package_install_script(p, d.packages);
    ArgBuilder b = writable_args(p, copy, paths, session);
    b.command({"/bin/sh", "-c", script});
    const int rc = run_sandbox(as_user(u, pasta_argv(find_pasta(), launcher_argv(find_bwrap(), session, b, install_filter(p, session)))),
                               p.terminal == TermMode::Filter);
    if (rc != 0)
        throw Error(cat("recipe '", d.name, "' failed (exit ", rc, "); see the messages above, fix data/recipe/", d.name, ".profile and run again"));
    const fs::path dep_dir = paths.state / "deps" / d.name;
    make_private_dir(paths.state / "deps");
    make_private_dir(dep_dir);
    // Built aside and renamed, so an interrupted run never leaves half a layer to be mounted.
    write_delta(paths.rootfs, copy, dep_dir / "root.tmp");
    fs::remove_all(dep_dir / "root");
    fs::remove(dep_dir / "manifest");                                // the pre-overlay layer format
    fs::rename(dep_dir / "root.tmp", dep_dir / "root");
}

namespace {

void install_local_recipe(const Profile& p, const Recipe& d, const User& u, const Paths& paths, const fs::path& session) {
    if (!d.packages.empty()) { install_package_recipe(p, d, u, paths, session); return; }
    // The recipe's own tools are checked first, so a missing `go` is one clear sentence instead of a half-run build.
    std::string script = "set -e\n";
    for (const auto& n : d.needs)
        script += cat("command -v ", shell_quote(n), " >/dev/null 2>&1 || { echo ",
                      shell_quote(cat("recipe '", d.name, "' needs '", n, "' in the userland: add its package to data/os/", p.os, ".profile")),
                      " >&2; exit 5; }\n");
    for (const auto& l : d.run) script += l + "\n";

    RunOptions ro;
    ro.no_cwd = true;
    ro.yes = true;
    ro.expand_command = false;                                     // the recipe is shell: $ver/$HOME belong to the shell, not expand()
    ro.userland_ready = true;                                      // the userland and its packages are already in place
    ro.skip_memlock = true;                                        // internal recipe install, not the profile's sandbox
    ro.command = {"/bin/sh", "-c", script};
    log::info(cat("recipe '", d.name, "': an ordinary run of '", p.name, "' with network=", d.net == NetMode::Pasta ? "pasta" : "none",
                  " and this recipe as the command"));
    const int rc = run_profile(local_recipe_profile(p, d), ro);
    if (rc != 0) throw Error(cat("recipe '", d.name, "' failed (exit ", rc, "); see the messages above, fix data/recipe/", d.name, ".profile and run again"));
}

}  // namespace

Profile local_recipe_profile(const Profile& p, const Recipe& d) {
    Profile r = p;
    r.net = d.net;
    r.net_allow.clear();      // install steps fetch from many places (mirrors, module proxies), but never from the LAN
    r.net_lan = false;
    r.net_internet = true;    // the recipe [network] mode controls internet; profiles may not make installs offline
    r.net_connect_ports.clear(); // nor from the host's loopback services
    r.net_publish_ports.clear(); // nor a published host port
    r.net_expose_ports.clear();  // nor can a recipe install become a bridge target
    r.cwd = CwdMode::None;
    r.display.reset();
    r.display_use.clear();
    r.allow_host_display = false;
    r.audio = AudioMode::None;
    r.camera = CameraMode::None;
    r.gpu = GpuMode::None;
    r.gpu_select.clear();
    r.gpu_allow_host_network = false;
    r.gpu_require_compaction_off = false;
    r.limits = {};
    r.screencast = ScreencastMode::None;
    r.clipboard_out = false;
    r.clipboard_image = false;
    r.ssh_allow_key = false;
    r.recipe_use.clear();
    r.recipes.clear();
    return r;
}

void bundle_ensure(const Profile& p, const User& u, const Paths& paths, bool refresh, bool dry) {
    const bool installed = bundle_installed(paths);
    if (dry) {                                                     // print / check never download or install anything
        if (!installed)
            throw Error(cat("the userland for '", state_label(p), "' is not set up yet; run the profile once (holdfast run ", state_label(p), ") and it is created"));
        bundle_verify(p, paths);
        return;
    }

    // Decide what is out of date before creating anything. A changed definition is an error unless --refresh.
    bool rebuild = !installed;
    if (installed) {
        try { bundle_verify(p, paths); }
        catch (const Error&) { if (!refresh) throw; rebuild = true; }
    }
    const bool packages_due = rebuild || read_stamp(paths.bundle / "packages.stamp") != bundle_spec(p);
    // The tool image is shared per profile. With it ready, run-deps (the tool) are already packed and a named
    // instance must not reinstall its own copy. With it missing, the FIRST run of ANY instance installs the tool
    // into its own home and packs the image, so `holdfast run claude@work` cold just works. `packages` layers stay
    // per instance as before.
    const bool has_tool = toolimg_enabled() && has_tool_recipes(p);
    bool image_ready = false;
    if (has_tool) {
        std::error_code ec;
        image_ready = fs::is_regular_file(tool_image_path(paths, p.name), ec);
    }
    const bool shared_tool = has_tool && p.instance != "default" && image_ready;
    const bool need_pack = has_tool && !image_ready;
    std::vector<const Recipe*> due;
    for (const auto& d : p.recipes) {
        if (d.shared) continue;                               // shared = yes recipes build in artifact_ensure()
        if (shared_tool && is_tool_recipe(d)) continue;       // the tool is shared via the image, not installed here
        const std::string have = read_stamp(local_recipe_stamp_path(paths, d));
        if (refresh || have.empty()) { due.push_back(&d); continue; }
        if (have != local_recipe_stamp(p, d))
            throw Error(cat("recipe '", d.name, "' changed since it was installed into '", state_label(p), "'; reinstall with: holdfast run --refresh ",
                            state_label(p), " (its commands run again)"));
    }
    // The common case (nothing to do) must still fire when the image is missing or was deleted: a run that is only
    // here to pack it must not early-return.
    if (!rebuild && !packages_due && due.empty() && !need_pack) return;

    make_private_dir(paths.state);
    struct Scratch { fs::path d; ~Scratch() { std::error_code ec; fs::remove_all(d, ec); } } sc{make_session_dir(u, paths, p.name + "-setup")};
    if (rebuild) {
        log::info(installed ? "rebuilding the userland (its definition changed)" : "first run: setting up the userland");
        fetch_and_extract(p, u, paths, sc.d);
        write_file(paths.bundle / "spec.stamp", bundle_spec(p) + "\n", 0600);
        std::error_code ec;
        fs::remove(paths.bundle / "packages.stamp", ec);           // a fresh rootfs has none of the packages
    }
    if (packages_due) {
        if (!p.os_packages.empty()) install_os_packages(p, u, paths, sc.d);
        write_file(paths.bundle / "packages.stamp", bundle_spec(p) + "\n", 0600);
    }
    bool installed_tool = false;
    for (const Recipe* d : due) {
        if (is_tool_recipe(*d)) installed_tool = true;
        install_local_recipe(p, *d, u, paths, sc.d);
        make_private_dir(paths.state / "deps");
        write_file(local_recipe_stamp_path(paths, *d), local_recipe_stamp(p, *d) + "\n", 0600);
    }
    // Pack the shared tool image: whoever installed the tool (the first run of any instance, or a refresh that added
    // or changed a tool dep) rebuilds it so every instance can share the result read-only.
    if (need_pack || installed_tool) build_tool_image(paths, p.name, paths.home, tool_dirs(p));
    log::info("userland ready: " + paths.rootfs.string());
}

}  // namespace hf

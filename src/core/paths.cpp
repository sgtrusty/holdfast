#include "core/paths.hpp"

#include <glob.h>
#include <unistd.h>

#include <cstdlib>
#include <regex>

namespace hf {

namespace {

// Everything that becomes a directory name is checked here as well as in the parser: `..` or a slash must never
// reach a path that holdfast later removes recursively.
bool safe_component(const std::string& v) {
    static const std::regex ok("^[a-z0-9][a-z0-9._-]{0,63}$");
    return std::regex_match(v, ok);
}

}  // namespace

Paths make_paths(const User& u, const std::string& name, const std::string& bundle_id, const std::string& instance) {
    const std::string id = bundle_id.empty() ? name : bundle_id;
    if (id.empty() || id.find('/') != std::string::npos || id == "." || id == "..")
        throw Error("invalid bundle id: " + id);
    if (!safe_component(name)) throw Error("invalid profile name for a state directory: '" + name + "'");
    const std::string inst = instance.empty() ? "default" : instance;
    if (inst != "default" && !safe_component(inst))
        throw Error("invalid instance name: '" + inst + "' (it names a directory and a network namespace)");
    Paths p;
    if (const char* e = std::getenv("HOLDFAST_HOME"); e && *e) p.data = e;
    else p.data = u.home / ".local/share/holdfast";
    p.cache = p.data / "cache";
    // "default" is the profile's own state dir, exactly where it lived before instances existed: no migration, and a
    // named instance can only ever be seeded from something that already exists.
    p.state = inst == "default" ? p.data / "profiles" / name : p.data / "profiles" / name / "instances" / inst;
    p.bundle = p.data / "bundles" / id;
    p.rootfs = p.bundle / "rootfs";
    p.home = p.state / "home";
    // Never a shared /tmp path: without a per-user runtime dir, stay inside the user's own data dir.
    p.run_root = fs::exists(u.runtime_dir) ? u.runtime_dir / "holdfast" : p.data / "run";
    return p;
}

fs::path make_session_dir(const User&, const Paths& p, const std::string& name) {
    make_secure_dir(p.run_root);
    fs::path d = p.run_root / cat(name, ".", getpid());
    std::error_code ec;
    fs::remove_all(d, ec);
    make_secure_dir(d);
    return d;
}

std::string expand(const std::string& s, const VarCtx& c) {
    std::string out;
    size_t i = 0;
    if (s.rfind("~/", 0) == 0 || s == "~") {
        if (!c.user) throw Error("internal: no user for ~ expansion");
        out = c.user->home.string();
        i = 1;
    }
    for (; i < s.size(); ++i) {
        if (s[i] != '$') { out.push_back(s[i]); continue; }
        size_t j = i + 1;
        std::string var;
        if (j < s.size() && s[j] == '{') {
            size_t e = s.find('}', j);
            if (e == std::string::npos) throw ProfileError("unterminated ${ in: " + s);
            var = s.substr(j + 1, e - j - 1);
            i = e;
        } else {
            while (j < s.size() && (std::isalnum(static_cast<unsigned char>(s[j])) || s[j] == '_')) var.push_back(s[j++]);
            if (var.empty()) { out.push_back('$'); continue; }
            i = j - 1;
        }
        std::string val;
        if (var == "HOME") val = c.user->home.string();
        else if (var == "USER") val = c.user->name;
        else if (var == "UID") val = std::to_string(c.user->uid);
        else if (var == "GID") val = std::to_string(c.user->gid);
        else if (var == "XDG_RUNTIME_DIR") val = c.user->runtime_dir.string();
        else if (var == "STATE" && c.paths) val = c.paths->state.string();
        else if (var == "CWD") val = c.cwd.string();
        else if (var == "ARCH") val = host_arch();
        else if (auto it = c.extra.find(var); it != c.extra.end()) val = it->second;
        else throw ProfileError("unknown variable $" + var + " in: " + s);
        out += val;
    }
    return out;
}

Strings expand_glob(const std::string& s, const VarCtx& c) {
    std::string e = expand(s, c);
    if (e.find_first_of("*?[") == std::string::npos) return {e};
    glob_t g{};
    Strings out;
    if (glob(e.c_str(), GLOB_NOSORT, nullptr, &g) == 0)
        for (size_t i = 0; i < g.gl_pathc; ++i) out.emplace_back(g.gl_pathv[i]);
    globfree(&g);
    return out;
}

std::optional<fs::path> ssh_keys_dir(const fs::path& home) {
    const char* e = std::getenv("HOLDFAST_SSH_KEYS");
    if (!e || !*e) return std::nullopt;
    std::string s = e;
    if (s.rfind("~/", 0) == 0) s = (home / s.substr(2)).string();
    if (!fs::path(s).is_absolute()) throw Error("HOLDFAST_SSH_KEYS must be an absolute path (or start with ~/): " + s);
    return fs::path(s);
}

// ---- Policy ---------------------------------------------------------------------

Policy::Policy(const User& u, const Strings& extra) : user_(u) {
    const fs::path h = u.home;
    const char* home_rel[] = {
        ".ssh", ".gnupg", ".aws", ".azure", ".kube", ".docker", ".netrc", ".git-credentials",
        ".password-store", ".pki", ".mozilla", ".librewolf", ".thunderbird",
        ".config/gcloud", ".config/gh", ".config/google-chrome", ".config/chromium",
        ".config/BraveSoftware", ".config/Signal", ".config/Bitwarden", ".config/rclone",
        ".local/share/keyrings", ".local/share/kwalletd", ".npmrc", ".pypirc",
        ".cargo/credentials.toml", ".terraform.d", ".config/holdfast",
        ".config/wssch", ".local/share/holdfast", ".vault-token", ".oci", ".config/op", ".config/1Password",
        ".config/keepassxc", ".config/doctl", ".bash_history", ".zsh_history",
    };
    for (auto r : home_rel) deny_.push_back(canon(h / r));
    const char* abs[] = {
        "/etc/shadow", "/etc/gshadow", "/etc/sudoers", "/etc/sudoers.d", "/etc/ssh",
        "/root", "/boot", "/var/run/docker.sock", "/run/docker.sock",
        "/var/lib/docker", "/var/run/libvirt", "/run/libvirt", "/sys", "/proc/kcore", "/tmp/.X11-unix",
    };
    for (auto a : abs) deny_.push_back(canon(a));
    for (const char* r : {"bus", "gnupg", "keyring", "ssh-agent.socket", "gcr", "wayland-0", "wayland-1", "systemd", "docker.sock",
                           "docker", "podman", "pipewire-0", "pulse"})
        deny_.push_back(canon(u.runtime_dir / r));
    VarCtx vc; vc.user = &u;
    for (auto& e : extra) for (auto& x : expand_glob(e, vc)) deny_.push_back(canon(x));
    if (const auto keys = ssh_keys_dir(h)) deny_.push_back(canon(*keys));   // private keys never enter a sandbox
}

bool Policy::is_sensitive_root(const fs::path& p) const {
    fs::path c = canon(p);
    if (c == "/" || c == "/home" || c == "/root" || c == user_.home.parent_path()) return true;
    if (c == canon(user_.home)) return true;
    // removable-media roots: /run/media/USER/<label>, /media/USER/<label>
    for (const char* base : {"/run/media", "/media"}) {
        fs::path b = fs::path(base) / user_.name;
        if (c == b || (c.parent_path() == b)) return true;
    }
    for (const char* top : {"/usr", "/etc", "/var", "/run", "/tmp", "/opt", "/mnt", "/media", "/srv", "/dev", "/proc", "/sys", "/boot", "/bin", "/sbin", "/lib", "/lib64"})
        if (c == top) return true;
    return false;
}

void Policy::check_bind(const fs::path& src, bool rw) const {
    fs::path c = canon(src);
    if (is_sensitive_root(c))
        throw PolicyError(cat("refusing to mount sensitive root '", c.string(), "' (pick a specific subdirectory)"));
    if (!rw)
        for (const auto& a : allow_)
            if (path_under(c, canon(a))) return;
    for (const auto& d : deny_) {
        if (path_under(c, d))
            throw PolicyError(cat("'", c.string(), "' is inside denied path '", d.string(), "'"));
        if (path_under(d, c) && fs::exists(d))
            throw PolicyError(cat("'", c.string(), "' would expose denied path '", d.string(), "'"));
    }
    if (rw) {
        for (const char* sys : {"/usr", "/etc", "/boot", "/bin", "/sbin", "/lib", "/lib64", "/proc", "/sys", "/dev", "/run/systemd", "/var/lib"})
            if (path_under(c, sys))
                throw PolicyError(cat("refusing read-write mount of system path '", c.string(), "'"));
    }
}

void Policy::allow_ro(const fs::path& root) { allow_.push_back(root); }

void Policy::check_cwd(const fs::path& dir) const {
    check_bind(dir, true);
}

}  // namespace hf

#include "core/limits.hpp"

#include <fcntl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cctype>
#include <climits>
#include <cstring>
#include <ctime>
#include <sstream>

#include "util/log.hpp"

namespace hf {

namespace {

Strings read_tokens(const fs::path& p) {
    try { return split_ws(read_file(p, 1u << 20)); }
    catch (...) { return {}; }
}

bool contains(const Strings& v, const std::string& x) {
    return std::find(v.begin(), v.end(), x) != v.end();
}

bool write_control(const fs::path& p, const std::string& data, std::string& err) {
    // Cgroup interface files already exist; O_CREAT is harmless there and lets the same helper work on a fake tree.
    int fd = ::open(p.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) {
        err = cat("cannot write ", p.string(), ": ", std::strerror(errno));
        return false;
    }
    size_t off = 0;
    while (off < data.size()) {
        ssize_t n = ::write(fd, data.data() + off, data.size() - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            err = cat("cannot write ", p.string(), ": ", std::strerror(errno));
            ::close(fd);
            return false;
        }
        off += static_cast<size_t>(n);
    }
    ::close(fd);
    return true;
}

fs::path current_cgroup_parent(const fs::path& root, const fs::path& proc_self_cgroup) {
    std::string text;
    try { text = read_file(proc_self_cgroup, 1u << 20); }
    catch (...) { return {}; }
    std::istringstream in(text);
    std::string line, rel;
    while (std::getline(in, line)) {
        // cgroup v2 has the single unified hierarchy "0::/path". A v1/hybrid host has no such line.
        if (line.rfind("0::", 0) == 0) { rel = trim(line.substr(3)); break; }
    }
    if (rel.empty() || rel[0] != '/') return {};
    const fs::path r(rel);
    for (const auto& part : r)
        if (part == "..") return {};                            // never escape the cgroup mount
    fs::path parent = norm(root / r.relative_path());
    std::error_code ec;
    if (!fs::is_directory(parent, ec)) return {};
    return parent;
}

}  // namespace

bool parse_memory_size(const std::string& text, unsigned long long& bytes, std::string& err) {
    bytes = 0;
    err.clear();
    const std::string s = lower(trim(text));
    if (s.empty()) { err = "expected a size such as 512M, 8G or plain bytes"; return false; }
    size_t i = 0;
    while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) ++i;
    if (i == 0) { err = "expected a size such as 512M, 8G or plain bytes"; return false; }
    const std::string num = s.substr(0, i);
    const std::string suffix = s.substr(i);
    unsigned long long mult = 1;
    if (suffix.empty() || suffix == "b") mult = 1;
    else if (suffix == "k" || suffix == "kb" || suffix == "kib") mult = 1024ull;
    else if (suffix == "m" || suffix == "mb" || suffix == "mib") mult = 1024ull * 1024;
    else if (suffix == "g" || suffix == "gb" || suffix == "gib") mult = 1024ull * 1024 * 1024;
    else if (suffix == "t" || suffix == "tb" || suffix == "tib") mult = 1024ull * 1024 * 1024 * 1024;
    else { err = "unknown size suffix '" + suffix + "' (use K, M, G, T or plain bytes)"; return false; }
    unsigned long long v = 0;
    for (char c : num) {
        const unsigned d = static_cast<unsigned>(c - '0');
        if (v > (ULLONG_MAX - d) / 10) { err = "size is too large"; return false; }
        v = v * 10 + d;
    }
    if (v == 0) { err = "size must be greater than zero"; return false; }
    if (v > ULLONG_MAX / mult) { err = "size is too large"; return false; }
    bytes = v * mult;
    return true;
}

std::string format_limit_bytes(unsigned long long bytes) {
    const unsigned long long inf = static_cast<unsigned long long>(RLIM_INFINITY);
    if (bytes == inf) return "unlimited";
    constexpr unsigned long long k = 1024, m = 1024 * 1024, g = 1024 * 1024 * 1024, t = g * 1024;
    if (bytes && bytes % t == 0) return std::to_string(bytes / t) + " TiB";
    if (bytes && bytes % g == 0) return std::to_string(bytes / g) + " GiB";
    if (bytes && bytes % m == 0) return std::to_string(bytes / m) + " MiB";
    if (bytes && bytes % k == 0) return std::to_string(bytes / k) + " KiB";
    return std::to_string(bytes) + " bytes";
}

std::string describe_limits(const ResourceLimits& l) {
    Strings parts;
    if (l.memory_bytes) parts.push_back(cat("memory=", l.memory_bytes / (1024 * 1024), "MiB"));
    if (l.cpus) parts.push_back(cat("cpus=", l.cpus));
    if (l.pids) parts.push_back(cat("pids=", l.pids));
    if (l.memlock_bytes) parts.push_back(cat("memlock=", format_limit_bytes(l.memlock_bytes)));
    return join(parts, " ");
}

unsigned long long select_memlock(unsigned long long host_default, unsigned long long profile_value) {
    if (profile_value && host_default && profile_value > host_default)
        throw Error(cat("[limits] memlock = ", format_limit_bytes(profile_value),
                        " exceeds the host config default ", format_limit_bytes(host_default),
                        " (~/.config/holdfast/config [limits] memlock)\n"
                        "  A profile may narrow the host default or declare a lower requirement, but never raise it: "
                        "lower [limits] memlock in the profile, or raise the host default in ~/.config/holdfast/config."));
    return profile_value ? profile_value : host_default;
}

std::string memlock_host_problem(unsigned long long required, unsigned long long soft, unsigned long long hard) {
    if (!required) return {};
    const unsigned long long inf = static_cast<unsigned long long>(RLIM_INFINITY);
    if (hard == inf || hard >= required) return {};
    const unsigned long long kib = required / 1024 + (required % 1024 != 0 ? 1 : 0);
    return cat("RLIMIT_MEMLOCK host hard limit is ", format_limit_bytes(hard), " (soft ", format_limit_bytes(soft),
               "), below the configured [limits] memlock requirement of ", format_limit_bytes(required),
               ". An unprivileged launcher cannot raise a hard limit: set a finite hard limit in PAM limits.d "
               "(value is in KiB, e.g. /etc/security/limits.d/90-holdfast-memlock.conf: `USER hard memlock ", kib, "`), "
               "or in your service manager (systemd: LimitMEMLOCK=", required,
               "), then log in again / restart the service. A shell builtin cannot raise a finite hard limit.");
}

Strings prlimit_memlock_prefix(unsigned long long bytes) {
    const std::string n = std::to_string(bytes);
    return {"prlimit", "--memlock=" + n + ":" + n, "--"};
}

Strings memlock_sudo_fallback_argv(const User& user, unsigned long long bytes, const Strings& inner) {
    // -k: ignore any cached credentials and do not write a timestamp, so this is a one-shot privilege use. The
    // sandbox is the inner argv after setpriv drops back to the invoking user; nothing stays root.
    Strings v = {"sudo", "-k"};
    const Strings pre = prlimit_memlock_prefix(bytes);
    v.insert(v.end(), pre.begin(), pre.end());
    v.insert(v.end(), {"setpriv", cat("--reuid=", user.uid), cat("--regid=", user.gid), "--init-groups", "--"});
    v.insert(v.end(), inner.begin(), inner.end());
    return v;
}

Strings required_controllers(const ResourceLimits& l) {
    Strings need;
    if (l.memory_bytes) need.push_back("memory");
    if (l.cpus) need.push_back("cpu");
    if (l.pids) need.push_back("pids");
    return need;
}

LimitHostInfo detect_limit_host(const fs::path& cgroup_root, const fs::path& proc_self_cgroup,
                                const fs::path& systemd_run_path, const fs::path& runtime_dir) {
    LimitHostInfo h;
    std::error_code ec;
    h.cgroup_v2 = fs::exists(cgroup_root / "cgroup.controllers", ec);
    if (h.cgroup_v2) {
        h.cgroup_parent = current_cgroup_parent(cgroup_root, proc_self_cgroup);
        if (!h.cgroup_parent.empty()) {
            h.controllers = read_tokens(h.cgroup_parent / "cgroup.controllers");
            Strings raw_enabled = read_tokens(h.cgroup_parent / "cgroup.subtree_control");
            for (auto& c : raw_enabled) {
                if (!c.empty() && (c[0] == '+' || c[0] == '-')) c.erase(c.begin());
                if (!c.empty()) h.enabled_controllers.push_back(c);
            }
        }
    }
    h.systemd_run = !systemd_run_path.empty();
    if (!runtime_dir.empty()) {
        const fs::path sock = runtime_dir / "systemd" / "private";
        h.user_systemd = fs::exists(sock, ec) && !ec;
    }
    return h;
}

Strings systemd_run_argv(const fs::path& systemd_run, const ResourceLimits& limits, const Strings& inner) {
    Strings v = {systemd_run.string(), "--user", "--scope", "--quiet"};
    if (limits.memory_bytes) v.push_back(cat("--property=MemoryMax=", limits.memory_bytes));
    if (limits.cpus) v.push_back(cat("--property=CPUQuota=", static_cast<unsigned long long>(limits.cpus) * 100ull, "%"));
    if (limits.pids) v.push_back(cat("--property=TasksMax=", limits.pids));
    v.push_back("--");
    v.insert(v.end(), inner.begin(), inner.end());
    return v;
}

CgroupScope::~CgroupScope() { cleanup(); }

bool CgroupScope::create(const fs::path& parent, const ResourceLimits& limits, std::string& err) {
    cleanup();
    err.clear();
    if (required_controllers(limits).empty()) return true;
    std::error_code ec;
    if (parent.empty() || !fs::is_directory(parent, ec)) {
        err = cat("no delegated cgroup v2 parent (", parent.empty() ? std::string("current cgroup not found") : parent.string(), ")");
        return false;
    }
    const Strings need = required_controllers(limits);
    const Strings have = read_tokens(parent / "cgroup.controllers");
    for (const auto& c : need)
        if (!contains(have, c)) {
            err = cat("cgroup v2 controller '", c, "' is not available under ", parent.string());
            return false;
        }
    const Strings enabled = read_tokens(parent / "cgroup.subtree_control");
    std::string add;
    for (const auto& c : need)
        if (!contains(enabled, c)) add += "+" + c + " ";
    if (!add.empty()) {
        std::string werr;
        if (!write_control(parent / "cgroup.subtree_control", trim(add), werr)) {
            err = cat("cannot enable cgroup v2 controller(s) ", trim(add), ": ", werr);
            return false;
        }
    }
    const std::string pid = std::to_string(static_cast<long long>(::getpid()));
    for (unsigned i = 0; i < 100; ++i) {
        const fs::path candidate = parent / ("holdfast." + pid + "." + std::to_string(i));
        if (::mkdir(candidate.c_str(), 0755) == 0) { dir_ = candidate; break; }
        if (errno != EEXIST) {
            err = cat("cannot create cgroup ", candidate.string(), ": ", std::strerror(errno));
            return false;
        }
    }
    if (dir_.empty()) {
        err = cat("cannot allocate a child cgroup under ", parent.string());
        return false;
    }
    auto fail = [&](const std::string& what, const std::string& werr) {
        err = cat(what, ": ", werr);
        cleanup();
        return false;
    };
    if (limits.memory_bytes) {
        std::string werr;
        if (!write_control(dir_ / "memory.max", std::to_string(limits.memory_bytes) + "\n", werr))
            return fail("cannot set memory.max", werr);
    }
    if (limits.cpus) {
        std::string werr;
        const unsigned long long quota = static_cast<unsigned long long>(limits.cpus) * 100000ull;
        if (!write_control(dir_ / "cpu.max", std::to_string(quota) + " 100000\n", werr))
            return fail("cannot set cpu.max", werr);
    }
    if (limits.pids) {
        std::string werr;
        if (!write_control(dir_ / "pids.max", std::to_string(limits.pids) + "\n", werr))
            return fail("cannot set pids.max", werr);
    }
    procs_ = dir_ / "cgroup.procs";
    return true;
}

void CgroupScope::cleanup() noexcept {
    if (dir_.empty()) return;
    try {
        bool nonempty = false;
        try { nonempty = !trim(read_file(dir_ / "cgroup.procs", 1u << 20)).empty(); } catch (...) {}
        if (nonempty) {
            std::string ignored;
            write_control(dir_ / "cgroup.kill", "1\n", ignored);   // kill anything that escaped the sandbox
            struct timespec ts {0, 20 * 1000 * 1000};
            ::nanosleep(&ts, nullptr);
        }
        if (::rmdir(dir_.c_str()) != 0 && errno != ENOENT)
            log::warn(cat("could not remove cgroup ", dir_.string(), ": ", std::strerror(errno)));
    } catch (...) {
    }
    dir_.clear();
    procs_.clear();
}

LimitLaunch apply_resource_limits(const ResourceLimits& limits, const User& user, const Strings& inner, bool dry) {
    LimitLaunch out;
    out.argv = inner;
    if (limits.memlock_bytes) {
        struct rlimit rl{};
        const bool have_rl = ::getrlimit(RLIMIT_MEMLOCK, &rl) == 0;
        const unsigned long long soft = have_rl ? static_cast<unsigned long long>(rl.rlim_cur) : 0;
        const unsigned long long hard = have_rl ? static_cast<unsigned long long>(rl.rlim_max) : 0;
        const std::string problem = memlock_host_problem(limits.memlock_bytes, soft, hard);
        if (!problem.empty()) throw Error(problem);
        out.memlock_bytes = limits.memlock_bytes;
        log::info(cat(dry ? "[dry-run] " : "", "limits: RLIMIT_MEMLOCK=", format_limit_bytes(limits.memlock_bytes)));
    }
    if (required_controllers(limits).empty()) return out;

    const auto sr = which("systemd-run");
    const LimitHostInfo host = detect_limit_host("/sys/fs/cgroup", "/proc/self/cgroup",
                                                 sr ? *sr : fs::path(), user.runtime_dir);
    const Strings need = required_controllers(limits);

    std::string direct_err = "no delegated cgroup v2 parent";
    bool direct_plausible = false;
    if (host.cgroup_v2 && !host.cgroup_parent.empty()) {
        direct_plausible = true;
        direct_err.clear();
        for (const auto& c : need) {
            if (!contains(host.controllers, c)) {
                direct_err = cat("controller '", c, "' is not available under ", host.cgroup_parent.string());
                direct_plausible = false;
                break;
            }
        }
        if (direct_plausible)
            for (const auto& c : need)
                if (!contains(host.enabled_controllers, c)) {
                    // A real run may still enable it in cgroup.subtree_control; a dry run must not write.
                    if (dry) {
                        direct_err = cat("controller '", c, "' is not enabled in ", (host.cgroup_parent / "cgroup.subtree_control").string());
                        direct_plausible = false;
                        break;
                    }
                }
    }
    const bool systemd_plausible = host.systemd_run && host.user_systemd && !is_root();

    if (!dry) {
        if (direct_plausible) {
            auto scope = std::make_unique<CgroupScope>();
            if (scope->create(host.cgroup_parent, limits, direct_err)) {
                log::info(cat("limits: cgroup v2 ", describe_limits(limits), " in ", scope->dir().string()));
                out.scope = std::move(scope);
                return out;
            }
        }
        if (systemd_plausible) {
            out.argv = systemd_run_argv(*sr, limits, inner);
            log::info(cat("limits: systemd-run --user --scope (", describe_limits(limits), ")"));
            return out;
        }
    } else {
        if (direct_plausible) {
            log::info(cat("[dry-run] limits: cgroup v2 ", describe_limits(limits), " under ", host.cgroup_parent.string()));
            return out;
        }
        if (systemd_plausible) {
            out.argv = systemd_run_argv(*sr, limits, inner);
            log::info(cat("[dry-run] limits: systemd-run --user --scope (", describe_limits(limits), ")"));
            return out;
        }
    }

    const std::string sys_why = !host.systemd_run ? "not installed"
        : is_root() ? "unavailable when holdfast runs as root (run as your normal user)"
        : !host.user_systemd ? "no user manager socket in " + (user.runtime_dir / "systemd" / "private").string()
        : "unavailable";
    throw Error(cat("cannot apply [limits] (", describe_limits(limits), "): ",
                    direct_err.empty() ? "no delegated cgroup v2 parent" : direct_err,
                    "; systemd-run --user is ", sys_why,
                    "\n  Run inside a systemd user session (systemd-run --user --scope) or delegate a writable cgroup v2 subtree."));
}

}  // namespace hf

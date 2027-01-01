#include "core/session.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cctype>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <regex>

#include "core/artifact.hpp"
#include "core/bridge.hpp"
#include "core/bundle.hpp"
#include "core/config.hpp"
#include "core/datadefs.hpp"
#include "core/gpu.hpp"
#include "core/launch.hpp"
#include "core/limits.hpp"
#include "core/seccomp.hpp"
#include "core/toolimg.hpp"
#include "net/allow.hpp"
#include "net/netns.hpp"
#include "protocol/display/display.hpp"
#include "protocol/portal/screencast.hpp"
#include "protocol/ssh/agent.hpp"
#include "ui/clipboard.hpp"
#include "util/log.hpp"

namespace hf {

namespace {

struct SessionDir {
    fs::path path;
    ~SessionDir() { std::error_code ec; if (!path.empty()) fs::remove_all(path, ec); }
};

bool confirm_tty(const std::string& q) {
    FILE* tty = std::fopen("/dev/tty", "r+");
    if (!tty) return false;
    std::fprintf(tty, "%s [y/N] ", q.c_str());
    std::fflush(tty);
    char buf[16] = {0};
    bool yes = std::fgets(buf, sizeof buf, tty) && (buf[0] == 'y' || buf[0] == 'Y');
    std::fclose(tty);
    return yes;
}

Strings expanded_denies(const Profile& p) { return p.extra_deny; }

struct Prepared {
    User user;
    Paths paths;
    std::unique_ptr<Policy> policy;
    fs::path bwrap;
    BwrapVersion ver;
};

}  // namespace

// One instance home: exclusive by default (config/sqlite state does not survive two concurrent writers), shared for a
// `concurrent` profile. Nothing reads another instance's live home, so there is no cross-instance copy to lock.
InstanceLock::InstanceLock(const fs::path& state, const std::string& label, bool shared) {
    make_private_dir(state);
    const fs::path f = state / "lock";
    fd_ = ::open(f.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd_ < 0) throw Error(cat("cannot create ", f.string(), ": ", std::strerror(errno)));
    if (::flock(fd_, (shared ? LOCK_SH : LOCK_EX) | LOCK_NB) != 0) {
        char buf[32] = {0};
        const ssize_t n = ::read(fd_, buf, sizeof buf - 1);
        ::close(fd_);
        fd_ = -1;
        // The pid is a hint only (a dep-install nested run does not write one): print it when that process still exists.
        const std::string pid = n > 0 ? trim(std::string(buf, static_cast<size_t>(n))) : "";
        const bool alive = !pid.empty() && std::all_of(pid.begin(), pid.end(), [](unsigned char c) { return std::isdigit(c) != 0; })
                           && ::kill(std::atoi(pid.c_str()), 0) == 0;
        throw Error(cat("instance '", label, "' is already in use", alive ? cat(" (pid ", pid, ")") : "",
                        "; one sandbox at a time per home. Wait for it to exit, run another instance (",
                        label.substr(0, label.find('@')), "@NAME), or set `concurrent = yes` in [profile] if several sandboxes may share this home (like several host processes)."));
    }
    if (!shared && ::ftruncate(fd_, 0) == 0) {
        const std::string me = std::to_string(::getpid()) + "\n";
        if (::write(fd_, me.data(), me.size()) < 0) log::warn("cannot record the pid in the instance lock file");
    }
}
InstanceLock::~InstanceLock() {
    if (fd_ < 0) return;
    ::flock(fd_, LOCK_UN);
    ::close(fd_);
}

namespace {


// Blocking exclusive lock around the one-time bundle/dep setup of a `concurrent` profile.
class SetupLock {
public:
    explicit SetupLock(const fs::path& state) {
        fd_ = ::open((state / "setup.lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
        if (fd_ < 0) throw Error(cat("cannot create the setup lock in ", state.string(), ": ", std::strerror(errno)));
        if (::flock(fd_, LOCK_EX) != 0) { ::close(fd_); throw Error("cannot take the setup lock"); }
    }
    ~SetupLock() { ::close(fd_); }   // closing releases the flock
    SetupLock(const SetupLock&) = delete;
    SetupLock& operator=(const SetupLock&) = delete;

private:
    int fd_ = -1;
};

// A new instance starts with empty writable state: its config/history belong to itself, never copied from another
// identity. The tool comes from the shared squashfs image when this build packs one (toolimg), otherwise each
// instance installs its own deps on its first run.
Prepared prepare(const Profile& p, const RunOptions& o) {
    Prepared r;
    r.user = resolve_user();
    r.paths = o.paths ? *o.paths : make_paths(r.user, p.name, p.bundle_id, p.instance);
    r.policy = std::make_unique<Policy>(r.user, expanded_denies(p));
    r.policy->allow_ro(r.paths.state / "deps");                    // the generated package layer (see Policy::allow_ro)
    r.policy->allow_ro(r.paths.data / "artifacts");               // shared read-only artifacts (data/recipes/<name>)
    if (!p.internal_cache_root.empty()) r.policy->allow_rw(p.internal_cache_root);   // artifact build cache, never a profile path
    if (p.gpu == GpuMode::Amdgpu) {
        const fs::path kfd_sys = kfd_topology_sysfs();
        if (!kfd_sys.empty()) r.policy->allow_ro(kfd_sys);        // ROCm/HSA needs KFD topology; never all of /sys
        for (const auto& g : discover_amd_gpus()) {
            const fs::path pci_sys = drm_pci_sysfs(g.render);
            if (!pci_sys.empty()) r.policy->allow_ro(pci_sys);    // libdrm checks render device sysfs; only these dirs
        }
        for (const char* s : {"/sys/devices/system/cpu", "/sys/devices/system/node"}) {
            std::error_code ec;
            if (fs::is_directory(s, ec)) r.policy->allow_ro(s);   // libhsakmt CPU/cache topology (read-only)
        }
    }
    r.bwrap = find_bwrap();
    r.ver = bwrap_version(r.bwrap);
    require_bwrap(r.ver);
    return r;
}

NetnsConfig netns_cfg(const Profile& p, const Prepared& pr, const fs::path& session, const VarCtx& vc) {
    NetnsConfig c;
    c.ns_name = p.ns_name.empty() ? derive_ns_name(p.name, p.instance) : p.ns_name;
    const std::string conf = expand(p.wg_conf, vc);
    std::error_code ec;
    if (!fs::is_regular_file(conf, ec))
        throw Error(cat("WireGuard config not found: ", conf, "\n  Download one from your VPN provider and save it there, "
                        "or point at it with --wg=FILE (or [network] wg_conf).\n  It needs exactly one Endpoint, as an IPv4 literal, and no PostUp/PreUp hooks."));
    c.wg_conf = conf;
    c.session_dir = session;
    c.lock_dir = pr.paths.run_root;
    c.octet = p.subnet_octet;
    c.verify = p.net_verify;
    return c;
}

}  // namespace

void apply_instance(Profile& p, const RunOptions& o) {
    if (o.instance) {
        // The name becomes a directory below <data>/profiles/<p.name>/instances/ and part of the netns name.
        // `default` is no exception: its state also lives at .../instances/default/.
        if (!valid_instance_name(*o.instance))
            throw Error(cat("invalid instance '", *o.instance, "': use [a-z0-9][a-z0-9_-]{0,31}, e.g. work or personal"));
        p.instance = *o.instance;
    }
    // Also without o.instance: `default` gets a restricted device only if it is listed.
    auto excluded = [&](const Strings& only) { return !only.empty() && std::find(only.begin(), only.end(), p.instance) == only.end(); };
    if (excluded(p.camera_instances)) p.camera = CameraMode::None;
    if (excluded(p.gpu_instances)) {       // the whole section goes, or validate_profile sees a `select` without a mode
        p.gpu = GpuMode::None;
        p.gpu_select.clear();
        p.gpu_allow_host_network = p.gpu_require_compaction_off = false;
    }
    if (excluded(p.screencast_instances)) p.screencast = ScreencastMode::None;
}

void apply_gpu_option(Profile& p, const RunOptions& o) {
    if (!o.gpu || p.gpu == GpuMode::Amdgpu) return;
    // `instances` is the profile saying who may have the GPU; a flag must not hand it to an identity left out on purpose.
    if (!p.gpu_instances.empty() && std::find(p.gpu_instances.begin(), p.gpu_instances.end(), p.instance) == p.gpu_instances.end())
        throw Error(cat("--gpu: profile '", p.name, "' limits its GPU to instance(s) ", join(p.gpu_instances, " "), ", not '", p.instance,
                        "'; run one of those, or add this one to [gpu] instances"));
    p.gpu = GpuMode::Amdgpu;
    log::warn(cat("--gpu: sharing a GPU with '", state_label(p), "' for this run only; its profile does not ask for one. Everything in "
                  "the sandbox, including code an agent downloads or writes, can reach the host GPU driver"));
}

void validate_profile(const Profile& p, bool has_cmd) {
    static const std::regex user_ok("^[a-z_][a-z0-9_-]{0,31}$"), host_ok("^[A-Za-z0-9][A-Za-z0-9.-]{0,62}$");
    if (!std::regex_match(p.fake_user, user_ok)) throw ProfileError("[home] user is not a valid unix name: " + p.fake_user);
    if (!std::regex_match(p.hostname, host_ok)) throw ProfileError("[profile] hostname invalid: " + p.hostname);
    if (p.command.empty() && !has_cmd) throw ProfileError("[profile] command is empty (or pass one after --)");
    fs::path cd = p.cwd_dest;
    if (!cd.is_absolute() || cd == "/" ) throw ProfileError("[profile] cwd_dest must be an absolute, non-root path");
    for (const char* sys : {"/usr", "/etc", "/bin", "/sbin", "/lib", "/lib64", "/proc", "/dev", "/sys", "/run", "/var"})
        if (path_under(cd, sys)) throw ProfileError("[profile] cwd_dest must not live under " + std::string(sys));
    if (p.clipboard_out && !fs::path(p.clipboard_path).is_absolute()) throw ProfileError("[clipboard] path must be absolute");
    if (p.root == RootMode::Host) {
        if (p.bins.empty()) log::warn("host mode with an empty [bin] allow list: nothing will be runnable");
    } else {
        if (!p.bins.empty()) log::warn("[bin] is ignored in bundle mode (the bundle is the whole userland)");
        if (p.bundle_id.empty()) throw ProfileError("bundle profile without a resolved os: set [profile] os = NAME (data/os/NAME.os, kind = bundle)");
    }
    if (p.gpu != GpuMode::Amdgpu && !p.gpu_select.empty())
        throw ProfileError("[gpu] select needs mode = amdgpu (selection never turns GPU access on by itself)");
    if (p.gpu != GpuMode::Amdgpu && p.gpu_allow_host_network)
        throw ProfileError("[gpu] allow_host_network needs mode = amdgpu");
    if (p.gpu == GpuMode::Amdgpu && p.net == NetMode::Host && !p.gpu_allow_host_network)
        throw ProfileError("[gpu] mode = amdgpu does not combine with network = host (host networking exposes host "
                           "abstract sockets such as X11/D-Bus beside the GPU); use mode = pasta (with publish = PORT), "
                           "or set [gpu] allow_host_network = yes for a trusted-code profile");
    if (p.net == NetMode::Wireguard && p.wg_conf.empty()) throw ProfileError("[network] mode=wireguard needs wg_conf = /path/to/wireguard.conf");
    display::validate(p);                              // consent for host displays, X11-only keys, unimplemented combinations
    // The portal shares your REAL screen: beside a nested (private) display, or none, that would defeat the isolation.
    if (p.screencast == ScreencastMode::Portal && (!p.display || display::effective_mode(*p.display) != DisplayMode::Host))
        throw ProfileError("[screencast] mode = portal needs your real session ([display] use = host and allow_host = yes)");
    if (!p.display && p.audio != AudioMode::None) log::warn("audio without display: allowed, but unusual");
}

static std::string join_ports(const std::vector<int>& ports) {
    Strings words;
    for (int p : ports) words.push_back(std::to_string(p));
    return join(words, ",");
}

OpenPlan resolve_opens(const Profile& p, const Strings& opens, const Policy& policy) {
    OpenPlan r;
    struct Item { fs::path real; bool in_tree; };
    std::vector<Item> items;
    for (const auto& arg : opens) {
        std::error_code ec;
        const fs::path real = fs::canonical(arg, ec);        // follows symlinks: the policy sees what would really be mounted
        if (ec) throw Error("--open: no such file or directory: " + arg);
        const bool is_dir = fs::is_directory(real);
        if (!is_dir && !fs::is_regular_file(real)) throw Error("--open: not a regular file or directory: " + real.string());
        if (is_dir && !p.desktop_open_dir)
            throw Error("--open: '" + real.string() + "' is a directory; profile '" + p.name + "' opens single files only (set [desktop] open_mount = dir to allow directories)");
        bool in_tree = false;
        if (p.desktop_open_dir) {
            const fs::path dir = is_dir ? real : real.parent_path();
            try {
                policy.check_dir(dir);
                if (r.tree && *r.tree != dir) throw Error("--open: with open_mount = dir every path must be in one directory ('" + r.tree->string() + "' and '" + dir.string() + "')");
                r.tree = dir;
                in_tree = true;
            } catch (const PolicyError& e) {
                if (is_dir) throw;                           // a directory you named and we refuse: say so
                log::warn(cat("--open: not mounting the directory (", e.what(), "); only the file itself is mounted"));
            }
        }
        if (!in_tree) r.files.push_back(real);
        items.push_back({real, in_tree});
    }
    for (const auto& it : items) {
        if (!it.in_tree) { r.args.push_back(it.real.string()); continue; }
        const fs::path rel = fs::relative(it.real, *r.tree);
        r.args.push_back(rel == "." ? p.cwd_dest : (fs::path(p.cwd_dest) / rel).string());   // as seen under the working tree
    }
    return r;
}

Strings debug_shell(const Profile& p) {
    if (p.root == RootMode::Bundle)   // constant script, nothing interpolated
        return {"/bin/sh", "-c", "if command -v bash >/dev/null 2>&1; then exec bash; else exec sh; fi"};
    auto allowed = [&](const std::string& n) {
        for (const auto& t : p.bins) if (t.substr(0, t.find('=')) == n) return true;
        return false;
    };
    if (allowed("bash")) return {"bash"};
    if (allowed("sh")) return {"sh"};
    throw Error(cat("--debug needs a shell inside the sandbox: add 'bash' (or 'sh') to [bin] allow of profile '", p.name,
                    "' (and, with libs = minimal, a [libs] use that provides it)"));
}

int run_profile(Profile p, RunOptions o) {
    apply_instance(p, o);
    if (o.net) p.net = *o.net;
    if (!p.net_publish_ports.empty() && p.net != NetMode::Pasta)
        throw Error("--net=... contradicts [network] publish = ... (publish only works with mode = pasta)");
    if (!p.net_expose_ports.empty() && p.net != NetMode::Pasta)
        throw Error("--net=... contradicts [network] expose = ... (expose only works with mode = pasta)");
    if (!o.bridges.empty() && p.net != NetMode::Pasta)
        throw Error("--bridge needs pasta networking: set [network] mode = pasta (or --net=pasta)");
    if (o.wg_conf) p.wg_conf = *o.wg_conf;
    if (o.lan) {
        if (p.net != NetMode::Pasta) throw Error("--lan needs pasta networking: add --net=pasta");
        p.net_lan = true;
    }
    if (o.allow) {
        if (p.net != NetMode::Pasta) throw Error("--allow needs pasta networking: add --net=pasta");
        p.net_allow = *o.allow;
    }
    if (o.net || o.lan || o.allow)
        check_network_rules(p, cat("profile '", p.name, "' with this run's --net/--lan/--allow (flags cannot lift a limit the profile sets; edit the profile or run a copy of it)"));
    if (o.debug) {
        if (!o.command.empty()) throw Error("--debug replaces the command with a shell; drop the words after `--`");
        o.command = debug_shell(p);
        p.env_set.emplace_back("PS1", cat("(holdfast:", state_label(p), ") \\w\\$ "));   // so you can tell which sandbox you are in
        log::info(cat("debug: running ", o.command[0] == "/bin/sh" ? "bash (or sh)" : o.command[0], " in the sandbox of '",
                      state_label(p), "' instead of its command; everything else is exactly what the profile gets"));
    }
    if (o.ssh_key && o.no_ssh_key) throw Error("--ssh-key and --no-ssh-key contradict each other");
    if (o.ssh_key && !p.ssh_allow_key)
        throw Error(cat("profile '", p.name, "' does not take an ssh key: add `[ssh] allow_key = yes` to it"));
    apply_gpu_option(p, o);
    validate_profile(p, !o.command.empty());
    Prepared pr = prepare(p, o);
    BridgeGuards bridge_guards(o.bridges, pr.user, p);
    const HostConfig host_cfg = load_host_config(pr.user.home);
    ResourceLimits effective_limits = p.limits;
    // Internal artifact/dep builds are not the profile's sandbox and must never prompt or require memlock.
    effective_limits.memlock_bytes = o.skip_memlock ? 0 : select_memlock(host_cfg.memlock_bytes, p.limits.memlock_bytes);

    // One writer per home. A new instance starts with empty writable state (its tool comes from the shared squashfs
    // image, or is installed per instance when built without it); nothing is ever copied from another identity.
    // `print`/dry-run must not create anything, so neither happens there. A dep install is a *nested* run of the same
    // profile (install_dep sets userland_ready): the outer run already holds the lock, and flock is per open file
    // description, so a second InstanceLock in the same process would refuse itself.
    // `concurrent = yes` takes the lock shared: several sandboxes of one instance run side by side on one home, like
    // several host processes would (what that means for the files is up to the tool). Otherwise it is exclusive.
    std::unique_ptr<InstanceLock> lock;
    if (!o.dry && !o.userland_ready)
        lock = std::make_unique<InstanceLock>(pr.paths.state, state_label(p), p.concurrent);
    // A real run installs a missing tool image itself (the first run of any instance packs it, in bundle_ensure
    // above). A dry run cannot install anything, so it fails closed on a missing image, like a missing userland.
    if (o.dry) require_tool_image(pr.paths, p.name, p.instance, has_tool_recipes(p));

    if (p.root == RootMode::Bundle && !o.userland_ready) {
        // Concurrent runs share one home, so the one-time build/dep install must not run twice at once: serialize it
        // (a second run waits, then finds everything ready). Held only for setup, not for the whole run.
        std::unique_ptr<SetupLock> setup;
        if (p.concurrent && !o.dry) setup = std::make_unique<SetupLock>(pr.paths.state);
        bundle_ensure(p, pr.user, pr.paths, o.refresh, o.dry);   // first run builds it, in sandboxes
    }
    // Shared artifacts are built once under <data>/artifacts and mounted read-only; a dry run fails closed when absent
    // or stale, a real run builds a missing one in a clean sandbox of the recipe's own OS.
    artifact_ensure(p, pr.user, pr.paths, o.refresh, o.dry);

    // Resolve the memlock policy only now, after any bundle/dep/artifact builds: the fallback prompt is for the real
    // sandbox launch, never for internal build processes. Use the inherited hard limit when it suffices, fail closed
    // on print/check or non-interactive runs, and on a real interactive run offer a one-launch sudo -k/prlimit fallback
    // (never a global PAM/session change, no cached sudo ticket, and the sandbox still drops back with setpriv).
    enum class MemlockMode { None, Child, Escalated };
    MemlockMode memlock_mode = MemlockMode::None;
    if (effective_limits.memlock_bytes) {
        struct rlimit rl{};
        const bool have_rl = ::getrlimit(RLIMIT_MEMLOCK, &rl) == 0;
        const unsigned long long soft = have_rl ? static_cast<unsigned long long>(rl.rlim_cur) : 0;
        const unsigned long long hard = have_rl ? static_cast<unsigned long long>(rl.rlim_max) : 0;
        const std::string mproblem = memlock_host_problem(effective_limits.memlock_bytes, soft, hard);
        if (mproblem.empty()) {
            memlock_mode = MemlockMode::Child;
        } else if (o.dry) {
            throw Error(mproblem);
        } else {
            log::warn(mproblem);
            log::warn(cat("For this run only, holdfast can ask sudo to set RLIMIT_MEMLOCK=",
                          format_limit_bytes(effective_limits.memlock_bytes),
                          " with prlimit and drop back to user '", pr.user.name, "' with setpriv before the sandbox starts."));
            if (!confirm_tty("Apply the memlock limit for this run only via sudo/prlimit?"))
                throw Error("memlock fallback declined; no sandbox started (configure the finite PAM/service-manager limit shown above for permanent setup)");
            if (!which("prlimit"))
                throw Error("prlimit not found; install util-linux for the per-run memlock fallback, or configure the PAM hard limit shown above");
            if (!which("setpriv"))
                throw Error("setpriv not found; install util-linux for the per-run memlock fallback, or configure the PAM hard limit shown above");
            if (!is_root() && !which("sudo"))
                throw Error("sudo not found; install sudo for the per-run memlock fallback, or configure the PAM hard limit shown above");
            memlock_mode = MemlockMode::Escalated;
        }
    }

    // -- working tree ------------------------------------------------------------
    const OpenPlan op = resolve_opens(p, o.opens, *pr.policy);
    if (op.tree && o.cwd) throw Error("--open of a directory and --cwd both choose the working tree; give one");
    CwdMode cm = o.no_cwd ? CwdMode::None : (o.yes || o.cwd ? CwdMode::Yes : p.cwd);
    fs::path cwd = o.cwd ? canon(*o.cwd) : canon(fs::current_path());
    // What you open is the working tree, and it beats --no-cwd and the prompt: you named it, and a launcher passes
    // --no-cwd only so that its own start directory ($HOME) is not offered.
    if (op.tree) { cwd = *op.tree; cm = CwdMode::Yes; }
    bool mount_cwd = false;
    if (cm != CwdMode::None) {
        pr.policy->check_cwd(cwd);   // throws PolicyError for $HOME, /, media roots, denied trees...
        if (cm == CwdMode::Yes || o.dry) mount_cwd = true;
        else if (confirm_tty(cat("Mount '", cwd.string(), "' read-write at ", p.cwd_dest, "?"))) mount_cwd = true;
        else log::info("working tree not mounted");
    }

    SessionDir sd;
    sd.path = make_session_dir(pr.user, pr.paths, state_label(p));
    VarCtx vc; vc.user = &pr.user; vc.paths = &pr.paths; vc.cwd = cwd;

    PlanCtx c;
    c.user = pr.user; c.paths = pr.paths; c.policy = pr.policy.get(); c.session = sd.path;
    c.cwd = cwd; c.mount_cwd = mount_cwd; c.command_override = o.command;
    c.open_files = op.files; c.open_args = op.args;
    c.expand_command = o.expand_command;
    c.dry = o.dry;
    c.userns_disable_supported = pr.ver.at_least(0, 8, 0);
    c.network = p.net != NetMode::None;
    c.pasta = p.net == NetMode::Pasta;
    c.pty_proxy = p.terminal == TermMode::Filter && terminal_proxy_possible();
    c.net_filtered = c.pasta && !p.net_allow.empty();
    fs::path pasta, nft, rules;
    if (c.pasta && !o.dry) pasta = find_pasta();
    if (c.pasta && p.net_lan) {
        if (!p.net_allow.empty())
            throw Error("lan access and an allow list do not combine: drop [network] allow (or --allow), or lan / --lan");
        log::warn("lan: programs in the sandbox can reach every machine on your local network");
    } else if (c.pasta) {
        if (!p.net_internet)
            log::info(cat("net: no internet or LAN", p.net_connect_ports.empty() ? "" : "; only connect_ports to host 127.0.0.1"));
        if (c.net_filtered) log::info(cat("net: only ", join(p.net_allow, " "), " (tcp ", join_ports(p.net_ports), ")"));
        if (!p.net_connect_ports.empty())
            log::info(cat("net: outbound to host loopback tcp ", join_ports(p.net_connect_ports)));
        if (!o.dry) {                                  // print / check look nothing up and write nothing
            nft = find_nft();
            std::string ruleset;
            if (!p.net_internet) {
                ruleset = nft_ruleset({}, {});        // policy drop, lo accept: only connect_ports (pasta -T) leave
            } else if (c.net_filtered) {
                auto addrs = resolve_allow(p.net_allow, pr.paths.cache / "pasta-iplist.toml", std::time(nullptr), o.refresh, system_resolve);
                if (!host_has_ipv6_route()) addrs = without_ipv6(addrs);   // narrows the allow list; never widens it
                c.pinned_hosts = pinned_hosts(addrs);
                ruleset = nft_ruleset(addrs, p.net_ports);
            } else {
                ruleset = nft_lan_block(local_prefixes());
            }
            rules = sd.path / "net.nft";
            write_file(rules, ruleset, 0600);
        }
    }

    std::unique_ptr<NetNs> ns;
    std::unique_ptr<display::Backend> disp;
    std::unique_ptr<ClipboardBridge> cb;
    std::unique_ptr<ToolMount> tool;

    if (p.net == NetMode::Wireguard) {
        NetnsConfig nc = netns_cfg(p, pr, sd.path, vc);
        if (o.dry) {
            WgInfo w = parse_wg_conf(read_file(nc.wg_conf));
            log::info(cat("[dry-run] wireguard: ns=", nc.ns_name, " endpoint=", w.endpoint_ip, ":", w.endpoint_port,
                          " dns=", join(w.dns, ",")));
        } else {
            ns = std::make_unique<NetNs>(pr.user, nc);
            ns->up();
        }
    }
    disp = display::open(p, pr.user, sd.path, o.dry);   // nullptr without a display; X11 and Wayland differ only inside protocol/display
    if (disp) c.display = disp->setup();

    if (p.camera == CameraMode::V4l2) c.cameras = find_cameras();
    if (p.gpu == GpuMode::Amdgpu) {
        const std::vector<GpuInfo> all = rank_amd_gpus(discover_amd_gpus());
        std::vector<GpuInfo> available;
        for (const auto& g : all) {
            if (!device_accessible_by(pr.user, g.node)) {
                log::warn(cat("GPU device skipped: user '", pr.user.name, "' cannot open ", g.node.string(),
                               " read-write (add the user to the device's group, usually `render`, then log in again)"));
                continue;
            }
            try { pr.policy->check_bind(g.node, false); }
            catch (const PolicyError& e) { log::warn(cat("GPU device skipped: ", e.what())); continue; }
            available.push_back(g);
        }
        const fs::path kfd = find_amd_kfd();
        bool kfd_ok = !kfd.empty() && device_accessible_by(pr.user, kfd);
        if (kfd_ok) {
            try { pr.policy->check_bind(kfd, false); }
            catch (const PolicyError&) { kfd_ok = false; }
        }
        if (!kfd.empty() && !kfd_ok)
            log::warn(cat("GPU device skipped: user '", pr.user.name, "' cannot open ", kfd.string(), " read-write or policy denies it"));
        const Strings spec = o.gpu ? *o.gpu : p.gpu_select;
        const Strings preferred = host_cfg.gpu_preferred;
        const bool default_spec = spec.empty() || (spec.size() == 1 && lower(spec[0]) == "default");
        GpuSelection sel;
        std::string serr;
        const bool ok = (default_spec && preferred.empty())
            ? select_amd_gpus(available, spec, {}, sel, serr)
            : select_amd_gpus(all, spec, preferred, sel, serr);
        if (!ok)
            throw Error(cat("GPU selection: ", serr, "\n  See `holdfast config gpu` for the available GPUs and the saved preference."));
        if (!default_spec || !preferred.empty()) {
            // Explicit choices (profile/--gpu/config) fail closed when the named GPU is missing, denied or inaccessible.
            for (const auto& g : sel.gpus) {
                const bool acc = device_accessible_by(pr.user, g.node);
                bool denied = false;
                std::string why;
                try { pr.policy->check_bind(g.node, false); }
                catch (const PolicyError& e) { denied = true; why = e.what(); }
                if (!acc || denied) {
                    Strings names;
                    for (const auto& a : all) names.push_back(a.render);
                    throw Error(cat("GPU selection names '", g.render, "' (", g.id, "), but it is ",
                                    denied ? std::string("denied by policy: ") + why : std::string("not accessible to user '") + pr.user.name + "'",
                                    "\n  Available GPUs: ", names.empty() ? "none" : join(names, " ")));
                }
            }
        }
        if (sel.gpus.empty()) {
            Strings found;
            for (const auto& g : all) found.push_back(g.render);
            if (!o.dry)
                throw Error(cat("[gpu] mode = amdgpu needs usable /dev/kfd and /dev/dri/renderD* device nodes",
                                "\n  Found: ", found.empty() ? "none" : join(found, " "),
                                "\n  Install the amdgpu/ROCm kernel driver and make sure user '", pr.user.name,
                                "' is in the render group (`sudo usermod -aG render ", pr.user.name, "`, then log in again)."));
            log::warn("[gpu] mode = amdgpu requested but there is no usable /dev/kfd or /dev/dri/renderD* device in this sandbox");
        } else if (!kfd_ok && !o.dry) {
            throw Error(cat("[gpu] mode = amdgpu needs usable ", kfd.empty() ? "/dev/kfd" : kfd.string(),
                            " (missing or not accessible to user '", pr.user.name,
                            "'); install the amdgpu/ROCm kernel driver and join the render group."));
        }
        if (sel.automatic)
            log::warn(cat("gpu=amdgpu: exposing only the highest-ranked GPU ", sel.gpus.front().render,
                          " of ", std::to_string(all.size()), " AMD GPU(s); the others are not shared. Choose with --gpu=... ",
                          "or [gpu] select = all|INDEX..., or save a host default with `holdfast config gpu`."));
        else if (!sel.gpus.empty() && sel.gpus.size() < all.size()) {
            Strings chosen;
            for (const auto& g : sel.gpus) chosen.push_back(g.render);
            log::info(cat("gpu=amdgpu: exposing ", std::to_string(sel.gpus.size()), " of ", std::to_string(all.size()),
                          " AMD GPU(s): ", join(chosen, " ")));
        }
        auto sysctl = [](const char* path) {
            try { return trim(read_file(path)); } catch (...) { return std::string(); }
        };
        // Memlock policy is validated above (including the optional per-run sudo/prlimit fallback). The compaction sysctls
        // are a need of particular workloads (Strata on RDNA3), so the profile states it.
        const std::string problem = !p.gpu_require_compaction_off ? std::string() : gpu_host_limit_problem(
            0, 0, 0,
            sysctl("/proc/sys/vm/compact_unevictable_allowed"),
            sysctl("/proc/sys/vm/compaction_proactiveness"));
        if (!problem.empty()) {
            if (!o.dry) throw Error(problem);
            log::warn(problem);
        }
        if (!sel.gpus.empty()) {
            if ((kfd_ok || o.dry) && !kfd.empty()) c.gpu_devices.push_back(kfd);
            for (const auto& g : sel.gpus) c.gpu_devices.push_back(g.node);
            if (effective_limits.memlock_bytes == 0)
                log::warn("gpu=amdgpu: no [limits] memlock is set (profile or host config); a ROCm workload that needs pinned "
                          "memory may fail; set [limits] memlock = SIZE to a finite value the host hard limit allows");
            if (required_controllers(p.limits).empty())
                log::warn("gpu=amdgpu: no [limits] memory/cpus/pids are set; a GPU workload can consume host RAM, CPU and processes without bound "
                          "(add [limits] memory = ..., cpus = ..., pids = ...)");
            else
                log::info(cat("limits: ", describe_limits(effective_limits)));
            log::warn("gpu=amdgpu: GPU VRAM and device reset cannot be bounded by cgroups on this kernel; a malicious "
                      "workload can exhaust VRAM or hang the selected GPU. Treat GPU workloads as trusted code only.");
        }   // otherwise leave empty: plan warns; print never falls back to "all GPUs"
    }
    std::unique_ptr<portal::ScreenCastProxy> cast;
    if (p.screencast == ScreencastMode::Portal) {
        if (display::effective_protocol(*p.display) == DisplayProtocol::X11) {
            log::info("screencast: on an X11 session programs capture the screen through X itself; the portal is not used");
        } else {
            c.portal_bus = sd.path / "bus";
            if (!o.dry) cast = std::make_unique<portal::ScreenCastProxy>(pr.user, c.portal_bus);
        }
    }

    std::unique_ptr<ssh::Agent> agent;
    std::optional<std::string> key_spec = o.ssh_key;
    // A folder rule is about the project, so it needs the project mounted; offline runs have nothing to sign in to.
    if (!key_spec && !o.no_ssh_key && p.ssh_allow_key && mount_cwd && p.net != NetMode::None) {
        if (const auto rule = match_ssh_rule(load_ssh_rules(pr.user.home), cwd)) {
            key_spec = rule->key;
            log::info(cat("ssh key '", rule->key, "': rule for ", rule->dir.string(), " in ", ssh_rules_file(pr.user.home).string(),
                          " (--no-ssh-key to skip)"));
        }
    }
    if (key_spec) {
        const fs::path key = ssh::find_key(*key_spec, pr.user.home);    // checked even for print / check
        pr.policy->deny_path(key);                                       // and it must not be inside what gets mounted
        if (mount_cwd) pr.policy->check_cwd(cwd);
        c.ssh_agent = sd.path / "ssh-agent.sock";
        c.ssh_known_hosts = sd.path / "known_hosts";
        ssh::HostSources src{ssh::system_lookup, ssh::system_scan, ssh::system_fingerprint, nullptr};
        if (!o.dry) src.ask = confirm_tty;                            // -y covers the mount prompt only, never host keys
        const ssh::Trusted trusted = ssh::trusted_hosts(p.ssh_hosts, ssh::trust_file(pr.user.home), pr.user.home / ".ssh/known_hosts", src);
        write_file(c.ssh_known_hosts, trusted.lines, 0644);
        if (!o.dry) agent = std::make_unique<ssh::Agent>(pr.user, c.ssh_agent, key, c.ssh_known_hosts, trusted.hosts);
    }

    // A named instance reads the tool from the shared squashfs image (the declared tool dirs ro-bound by the plan).
    // `print` shows the binds without mounting; a real run mounts it, and the RAII unmount happens before the session
    // dir is removed. The tool dirs the first run installed into its own home stay there, shadowed by the image bind:
    // they are the user's to delete, like any stale experiment state.
    if (toolimg_enabled() && has_tool_recipes(p) && p.instance != "default") {
        c.tool_mnt = sd.path / "tool";
        c.tool_dirs = tool_dirs(p);
        if (!o.dry) tool = std::make_unique<ToolMount>(tool_image_path(pr.paths, p.name), c.tool_mnt);
    }

    Plan plan = build_plan(p, c);

    if (o.dry) {
        // Validate [limits]/memlock policy and cgroup support without creating a cgroup (print/check still fail closed).
        (void)apply_resource_limits(effective_limits, pr.user, {}, true);
        std::printf("%s\n", plan.b.pretty().c_str());
        return 0;
    }
    // Target-side bridge exposure is live only while this run is: the RAII object holds the lock and removes
    // <state>/bridge.live on every exit path.
    std::unique_ptr<BridgeExpose> bridge_expose;
    std::vector<std::pair<int, int>> expose_map;
    if (!p.net_expose_ports.empty()) {
        bridge_expose = std::make_unique<BridgeExpose>(pr.paths, p, pr.user.uid);
        expose_map = bridge_expose->mappings();
        for (const auto& [host_port, target_port] : expose_map)
            log::info(cat("net: expose ", target_port, " for bridges at host 127.0.0.1:", host_port,
                          " (published once the sandbox listener is ready)"));
    }
    if (p.clipboard_out)
        cb = std::make_unique<ClipboardBridge>(pr.user, sd.path / "clip", p.clipboard_sanitize,
            p.clipboard_image ? std::optional<ImageServe>(ImageServe{sd.path / "clipreq", sd.path / "clipimg"}) : std::nullopt);

    Strings launch = launcher_argv(pr.bwrap, sd.path, plan.b, plan.seccomp, nft, rules);
    if (c.pasta) launch = pasta_argv(pasta, launch, p.net_connect_ports, p.net_publish_ports, bridge_guards.mappings(), expose_map);
    const bool escalated = memlock_mode == MemlockMode::Escalated;
    const bool sudo_escalated = escalated && !is_root();
    Strings full;
    if (ns) {
        full = ns->wrap(launch, c.pty_proxy, escalated ? effective_limits.memlock_bytes : 0);
    } else if (sudo_escalated) {
        // -k: one-shot sudo for prlimit, no cached ticket; setpriv drops back to the user before the sandbox starts.
        full = memlock_sudo_fallback_argv(pr.user, effective_limits.memlock_bytes, launch);
    } else {
        full = as_user(pr.user, launch);
        if (escalated) {
            Strings pre = prlimit_memlock_prefix(effective_limits.memlock_bytes);
            pre.insert(pre.end(), full.begin(), full.end());
            full = std::move(pre);
        }
    }
    ResourceLimits apply_limits = effective_limits;
    if (escalated) {
        apply_limits.memlock_bytes = 0;        // prlimit inside the wrapper sets the child limit instead
        log::info(cat("limits: RLIMIT_MEMLOCK=", format_limit_bytes(effective_limits.memlock_bytes),
                      is_root() ? " via prlimit for this run only" : " via sudo -k/prlimit for this run only",
                      " (sandbox still runs as user '", pr.user.name, "')"));
    }
    LimitLaunch limited = apply_resource_limits(apply_limits, pr.user, full, false);
    full = std::move(limited.argv);
    log::info(cat("starting '", state_label(p), "' (", p.root == RootMode::Host ? "host-whitelist" : "bundle", " userland, net=",
                  p.net == NetMode::None ? "none" : p.net == NetMode::Host ? "host" : p.net == NetMode::Pasta ? "pasta" : "wireguard", ")"));
    std::function<void(const std::string&)> on_copy;
    if (cb) on_copy = [&](const std::string& raw) { cb->offer(raw); };
    int rc = run_sandbox(full, p.terminal == TermMode::Filter, c.pty_proxy && ns != nullptr, on_copy,
                         limited.scope ? limited.scope->procs() : fs::path(), limited.memlock_bytes);
    if (rc != 0) log::info(cat("sandbox exited with code ", rc));
    return rc;    // destructors: screencast proxy -> clipboard -> display backend (e.g. Xephyr) -> netns -> session dir
}

int net_test(Profile p, const RunOptions& o) {
    apply_instance(p, o);
    p.net = NetMode::Wireguard;
    if (o.wg_conf) p.wg_conf = *o.wg_conf;
    Prepared pr = prepare(p, o);
    SessionDir sd; sd.path = make_session_dir(pr.user, pr.paths, state_label(p));
    VarCtx vc; vc.user = &pr.user; vc.paths = &pr.paths;
    NetNs ns(pr.user, netns_cfg(p, pr, sd.path, vc));
    ns.up();
    std::fprintf(stderr, "kill-switch self-test:\n");
    bool ok = ns.selftest();
    std::fprintf(stderr, ok ? "ALL CHECKS PASSED\n" : "SOME CHECKS FAILED\n");
    return ok ? 0 : 1;
}

void net_cleanup(const std::string& ns_name) {
    User u = resolve_user();
    Paths p = make_paths(u, "x");
    NetNs::cleanup_stale(u, ns_name, p.run_root);
}

}  // namespace hf

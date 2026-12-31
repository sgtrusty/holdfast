// holdfast - profile resource limits (cgroup v2 scope) and their host prerequisites
#pragma once
#include <memory>

#include "util/sys.hpp"

namespace hf {

// `[limits]` in a profile: caps applied to the sandbox. memory/cpus/pids go through a cgroup v2 scope around the
// whole process tree; memlock is a finite RLIMIT_MEMLOCK (soft and hard) applied to the sandbox child before exec.
// Zero means unset. No VRAM/GPU-memory key is provided: Linux has no standard enforced cgroup controller for it.
struct ResourceLimits {
    unsigned long long memory_bytes = 0;   // cgroup memory.max
    unsigned cpus = 0;                     // cgroup cpu.max / systemd CPUQuota (whole CPUs)
    unsigned pids = 0;                     // cgroup pids.max / systemd TasksMax
    unsigned long long memlock_bytes = 0;  // child RLIMIT_MEMLOCK (soft+hard), 0 = unset
    bool empty() const { return memory_bytes == 0 && cpus == 0 && pids == 0 && memlock_bytes == 0; }
};

// Parse a memory size: plain bytes or an integer with a binary K/M/G/T suffix (also KiB/MiB/GiB/TiB/GB/...).
bool parse_memory_size(const std::string& text, unsigned long long& bytes, std::string& err);

// Human-readable byte count for messages; RLIM_INFINITY prints as "unlimited".
std::string format_limit_bytes(unsigned long long bytes);

std::string describe_limits(const ResourceLimits& limits);

// Resolve the effective RLIMIT_MEMLOCK policy from the host config default and a profile value (0 = unset).
// A profile may narrow or declare a requirement, but never exceed a configured host default (throws Error).
unsigned long long select_memlock(unsigned long long host_default, unsigned long long profile_value);

// Empty when `required` is 0/unset or the current host RLIMIT_MEMLOCK hard limit can satisfy it. Otherwise an
// actionable message (PAM/limits.d/service manager; never suggests raising a finite hard limit via ulimit).
std::string memlock_host_problem(unsigned long long required, unsigned long long soft, unsigned long long hard);

// argv fragments for the per-run privileged fallback: set soft+hard RLIMIT_MEMLOCK for one sandbox only, then drop
// back to the target user before exec (the sandbox itself never runs as root). sudo is called with -k so it ignores
// and does not update any cached ticket: one password prompt, nothing left behind for other processes to reuse.
Strings prlimit_memlock_prefix(unsigned long long bytes);   // prlimit --memlock=BYTES:BYTES --
Strings memlock_sudo_fallback_argv(const User& user, unsigned long long bytes, const Strings& inner);

Strings required_controllers(const ResourceLimits& limits);

// Host discovery, with paths injectable for tests.
struct LimitHostInfo {
    bool cgroup_v2 = false;
    fs::path cgroup_parent;        // the caller's current cgroup directory, when writable/delegable
    Strings controllers;           // parent/cgroup.controllers
    Strings enabled_controllers;   // parent/cgroup.subtree_control
    bool systemd_run = false;      // systemd-run binary found
    bool user_systemd = false;     // target user's systemd manager socket exists
};
LimitHostInfo detect_limit_host(const fs::path& cgroup_root = "/sys/fs/cgroup",
                                const fs::path& proc_self_cgroup = "/proc/self/cgroup",
                                const fs::path& systemd_run_path = {}, const fs::path& runtime_dir = {});

// systemd-run --user --scope invocation for the limits (pure; tested without systemd).
Strings systemd_run_argv(const fs::path& systemd_run, const ResourceLimits& limits, const Strings& inner);

// A directly created child cgroup (delegated cgroup v2 tree). RAII: removes it after the sandbox exits; if a
// process escaped the sandbox and still sits in it, cgroup.kill is used before removal.
class CgroupScope {
public:
    CgroupScope() = default;
    CgroupScope(const CgroupScope&) = delete;
    CgroupScope& operator=(const CgroupScope&) = delete;
    ~CgroupScope();
    bool create(const fs::path& parent, const ResourceLimits& limits, std::string& err);
    const fs::path& dir() const { return dir_; }
    const fs::path& procs() const { return procs_; }
    void cleanup() noexcept;

private:
    fs::path dir_, procs_;
};

// Wrap `inner` so it runs under the profile's resource limits. memory/cpus/pids use a directly delegated cgroup v2
// tree when available, else systemd-run --user --scope; throws (fail closed) when those are requested and neither
// works. memlock is validated against the host hard limit and returned in `memlock_bytes` for the child pre-exec
// hook (it works even with no cgroup limits). In dry-run mode nothing is created, but the policy/backend is still
// checked and justified in the log.
struct LimitLaunch {
    Strings argv;
    std::unique_ptr<CgroupScope> scope;   // non-null when a direct cgroup must receive the child pid
    unsigned long long memlock_bytes = 0; // child RLIMIT_MEMLOCK soft+hard, 0 = leave unchanged
};
LimitLaunch apply_resource_limits(const ResourceLimits& limits, const User& user, const Strings& inner, bool dry);

}  // namespace hf

// holdfast - profile resource limits (cgroup v2 scope) and their host prerequisites
#pragma once
#include <memory>

#include "util/sys.hpp"

namespace hf {

// `[limits]` in a profile: caps applied to the whole sandbox process tree through a cgroup v2 scope.
// Zero means unset. No VRAM/GPU-memory key is provided: Linux has no standard enforced cgroup controller for it.
struct ResourceLimits {
    unsigned long long memory_bytes = 0;   // cgroup memory.max
    unsigned cpus = 0;                     // cgroup cpu.max / systemd CPUQuota (whole CPUs)
    unsigned pids = 0;                     // cgroup pids.max / systemd TasksMax
    bool empty() const { return memory_bytes == 0 && cpus == 0 && pids == 0; }
};

// Parse a memory size: plain bytes or an integer with a binary K/M/G/T suffix (also KiB/MiB/GiB/TiB/GB/...).
bool parse_memory_size(const std::string& text, unsigned long long& bytes, std::string& err);

std::string describe_limits(const ResourceLimits& limits);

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

// Wrap `inner` so it runs under the profile's resource limits. Uses a directly delegated cgroup v2 tree when
// available, else systemd-run --user --scope; throws (fail closed) when [limits] are requested and neither works.
// In dry-run mode nothing is created, but the backend is still checked and justified in the log.
struct LimitLaunch {
    Strings argv;
    std::unique_ptr<CgroupScope> scope;   // non-null when a direct cgroup must receive the child pid
};
LimitLaunch apply_resource_limits(const ResourceLimits& limits, const User& user, const Strings& inner, bool dry);

}  // namespace hf

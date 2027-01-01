// holdfast - orchestration of one sandbox run
#pragma once
#include "core/plan.hpp"
#include "core/profile.hpp"

namespace hf {

struct RunOptions {
    bool dry = false;                   // print the plan, change nothing
    bool yes = false;                   // answer "yes" to the cwd prompt
    bool no_cwd = false;
    bool refresh = false;               // bundle profiles: redo a changed userland / the dep recipes first
    bool userland_ready = false;        // the caller (bundle_ensure running a dep) already prepared the userland: do not recurse
    bool skip_memlock = false;          // internal artifact/dep builds: never request/prompt for the host memlock policy
    bool debug = false;                 // --debug: an interactive shell in this exact sandbox instead of the profile's command
    bool expand_command = true;         // expand $VAR/~/ in the command words; false when command is profile-author shell
    std::optional<fs::path> cwd;
    std::optional<NetMode> net;
    std::optional<std::string> ssh_key; // --ssh-key=NAME|PATH: a private key (a name is looked up in $HOLDFAST_SSH_KEYS)
    bool no_ssh_key = false;            // --no-ssh-key: ignore the folder rules
    std::optional<Strings> allow;       // --allow: replaces [network] allow for this run
    bool lan = false;                   // --lan: as [network] lan = yes
    std::optional<std::string> wg_conf;
    std::optional<Strings> gpu;         // --gpu[=default|all|INDEX[,INDEX...]|ID]: share these GPU(s) for this run only
    std::optional<std::string> instance;   // --instance=NAME / PROFILE@NAME: a named state dir ("default" when unset)
    Strings opens;                      // --open=PATH (file or directory): mounted read-write at its own path, its path appended to the command
    Strings bridges;                    // --bridge TARGET[@INSTANCE]:PORT: reach another running sandbox's [network] expose port
    Strings command;                    // overrides [profile] command
    std::optional<Paths> paths;         // internal: artifact builds use a scratch home/state instead of the profile's
};

// Profile sanity checks that don't need root or a display. Throws ProfileError.
void validate_profile(const Profile& p, bool has_command_override);


// What `--open PATH ...` asks for, decided against the profile. The directory case is not a second mount mechanism:
// it is the working tree (as `--cwd=DIR`), so it is mounted at [profile] cwd_dest with the same checks and `.git` rule.
struct OpenPlan {
    std::optional<fs::path> tree;   // [desktop] open_mount = dir: becomes the working tree
    std::vector<fs::path> files;    // bound one by one: open_mount = file (the default), or the directory was refused
    Strings args;                   // appended to the command, as the sandbox sees them (under cwd_dest for the tree)
};
// Canonical paths, policy-checked. Throws Error/PolicyError. `open_mount = file` refuses a directory; `dir` needs every
// path in one directory, and a directory the policy refuses falls back to the one file (narrower, never wider).
OpenPlan resolve_opens(const Profile& p, const Strings& opens, const Policy& policy);
// Apply --instance / PROFILE@INSTANCE (RunOptions::instance) to a loaded profile; throws on a name that cannot be a
// directory. run/print/net-test call it themselves; check calls it before validating.
void apply_instance(Profile& p, const RunOptions& o);
// Apply --gpu (RunOptions::gpu) after apply_instance: turns GPU access on for this run when the profile has none. Throws
// when the profile limits its GPU to other instances. Everything else (host network, nodes, sysctls) is checked as usual.
void apply_gpu_option(Profile& p, const RunOptions& o);

// The command `--debug` runs: bash if the profile can run it, else sh. It never adds a binary to the sandbox, because a
// debug shell that quietly changed what the profile gets would defeat the point. Host mode needs `bash` or `sh` in
// [bin] allow (Error otherwise); a bundle userland brings its own shell (Alpine: busybox sh, bash if installed; Debian: dash, bash).
Strings debug_shell(const Profile& p);

// Lock on one instance home (RAII). Exclusive by default, shared when the profile is `concurrent`. Throws Error when
// another sandbox holds a conflicting lock.
class InstanceLock {
public:
    InstanceLock(const fs::path& state, const std::string& label, bool shared);
    ~InstanceLock();
    InstanceLock(const InstanceLock&) = delete;
    InstanceLock& operator=(const InstanceLock&) = delete;

private:
    int fd_ = -1;
};

int run_profile(Profile p, RunOptions o);
int net_test(Profile p, const RunOptions& o);
void net_cleanup(const std::string& ns_name);

}  // namespace hf

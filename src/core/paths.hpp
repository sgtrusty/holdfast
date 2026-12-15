// holdfast - on-disk layout, variable expansion, policy
#pragma once
#include <map>
#include <optional>

#include "core/profile.hpp"
#include "util/sys.hpp"

namespace hf {

// Persistent layout (all under the target user's data dir, never system-wide):
//   <data>/cache/{alpine,debian}/<arch>/  downloaded rootfs tarballs
//   <data>/bundles/<id>/rootfs          bundle userland, shared by every profile with `[profile] os = <id>`
//   <data>/bundles/<id>/spec.stamp      hash of version|mirror|sha256 the rootfs was built from
//   <data>/bundles/<id>/tarball.sha256  sha256 of the verified minirootfs tarball
//   <data>/profiles/<name>/tool.squashfs      run-deps packed once by the default instance, shared read-only
//   <data>/profiles/<name>/instances/<instance>/home      that instance's own $HOME (state only; .local is the image)
//   <data>/profiles/<name>/instances/<instance>/deps/...  and its dep stamps (each instance installs its own)
// Ephemeral per-run:
//   <runtime>/holdfast/<name>.<pid>/    passwd, group, hosts, fonts.conf, args, xauth, clip
struct Paths {
    fs::path data, cache, state, bundle, rootfs, home, run_root;
};
// bundle_id empty => the profile name (an unshared bundle). instance empty or "default" => the profile's default
// instance; every instance lives at <data>/profiles/<name>/instances/<instance>.
Paths make_paths(const User& u, const std::string& profile_name, const std::string& bundle_id = "",
                 const std::string& instance = "");
fs::path make_session_dir(const User& u, const Paths& p, const std::string& profile_name);
// Instances that already have state under <data>/profiles/<name>/instances. Sorted; `holdfast instances` prints these
// so a run can use PROFILE@INSTANCE.
Strings list_instances(const fs::path& data, const std::string& profile_name);

// $VAR expansion. Unknown variables are an error (fail closed).
struct VarCtx {
    const User* user = nullptr;
    const Paths* paths = nullptr;
    fs::path cwd;
    std::map<std::string, std::string> extra;
};
std::string expand(const std::string& s, const VarCtx& c);
// Expand and glob (*, ?, [..]). Returns the pattern itself (expanded) if no glob chars.
Strings expand_glob(const std::string& s, const VarCtx& c);

// $HOLDFAST_SSH_KEYS (a leading ~/ is expanded), nullopt when unset. Throws Error if it is not absolute.
std::optional<fs::path> ssh_keys_dir(const fs::path& home);

// ~/.config/holdfast/ssh-keys: which key a project gets, by folder. Host-side only (the directory is denied to every
// sandbox), never read from the project itself, which sandboxed programs can write to.
//   ~/code/work/      = work               # a name in $HOLDFAST_SSH_KEYS
//   ~/code/work/acme/ = ~/keys/acme        # or a path
struct SshRule {
    fs::path dir;
    std::string key;
};
fs::path ssh_rules_file(const fs::path& home);
std::vector<SshRule> parse_ssh_rules(const std::string& text, const fs::path& home, const std::string& origin);
std::vector<SshRule> load_ssh_rules(const fs::path& home);      // no file = no rules
// The rule for `cwd`: the deepest folder that is or contains it.
std::optional<SshRule> match_ssh_rule(const std::vector<SshRule>& rules, const fs::path& cwd);
// "~/x" -> home/x; anything else unchanged.
std::string expand_home(const std::string& s, const fs::path& home);

// ---- policy: blacklist / sensitive-root guard ---------------------------------
class Policy {
public:
    Policy(const User& u, const Strings& extra_deny);
    // Throws PolicyError when binding `src` (read-only or read-write) is forbidden.
    void check_bind(const fs::path& src, bool rw) const;
    // Exempt a holdfast-generated artifact root (the dep layer) from the deny list for read-only binds. The data dir
    // is denied as a whole so a profile can never mount its own home or another profile's state; the dep delta is
    // the one thing under it that must be mounted, and generated manifests only ever point inside it.
    void allow_ro(const fs::path& root);
    // One more path no mount may reach, taken literally (no globs or variables).
    void deny_path(const fs::path& p);
    // Throws PolicyError when `dir` must never be mounted as the working tree.
    void check_cwd(const fs::path& dir) const;
    // Throws PolicyError when `file` (canonical) must not be mounted read-write because the caller named it with
    // `--open`. Stricter than check_bind: a writable file the host later EXECUTES (shell rc, autostart, ~/.local/bin,
    // user units, desktop entries, anything with an exec bit) is a way out of the sandbox, and so is a hard link to
    // a file somewhere else.
    void check_file(const fs::path& file) const;
    // Same idea for the directory `--open` makes the working tree (`[desktop] open_mount = dir`): check_cwd plus the places the host runs.
    void check_dir(const fs::path& dir) const;
    const std::vector<fs::path>& deny() const { return deny_; }
    bool is_sensitive_root(const fs::path& p) const;
private:
    User user_;
    std::vector<fs::path> deny_, allow_;
};

}  // namespace hf

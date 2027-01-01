// holdfast - bwrap discovery and launching
#pragma once
#include <functional>

#include "core/argbuilder.hpp"
#include "util/sys.hpp"

namespace hf {

fs::path find_bwrap();                       // throws if missing
struct BwrapVersion { int major = 0, minor = 0, patch = 0; bool at_least(int a, int b, int c) const; };
BwrapVersion bwrap_version(const fs::path& bwrap);
// 0.12.0 looks symlinks in mount points up inside the new sandbox (GHSA-pxhw-h44j-8pfx). Before it, a symlink that another
// run of the same instance put in the shared $HOME at the right moment could make bwrap create files on the host.
inline constexpr BwrapVersion kMinBwrap{0, 12, 0};
std::string to_string(const BwrapVersion& v);
bool bwrap_supported(const BwrapVersion& v);
void require_bwrap(const BwrapVersion& v);   // throws below kMinBwrap

// Writes the NUL-separated args file (0600, in the private session dir) and returns the
// argv of a tiny fixed trampoline that opens it as fd 3 (and seccomp as fd 4) and execs
// bwrap. A file is used instead of an inherited pipe because sudo/setpriv close
// unknown file descriptors. The trampoline script is constant: no user data is ever
// interpolated into shell text.
// `rules` (with `nft`) is an nftables file loaded first; only meaningful when run inside pasta's namespace.
Strings launcher_argv(const fs::path& bwrap, const fs::path& session, const ArgBuilder& b, const fs::path& seccomp,
                      const fs::path& nft = {}, const fs::path& rules = {});
fs::path find_nft();                         // throws if missing

// pasta (from the passt package) gives the sandbox a *private* network namespace with outbound
// connectivity. Unlike net=host this does not share the host's abstract unix sockets (X11, D-Bus), and
// by default the sandbox cannot reach host loopback services or forward ports in either direction.
// `connect_ports` opts into outbound connections to specific TCP ports on the host's 127.0.0.1 (pasta -T).
// `publish_ports` opts into host 127.0.0.1:PORT -> sandbox 127.0.0.1:PORT only (pasta -t with an explicit loopback
// address on both sides); nothing is ever bound on 0.0.0.0, and the host network namespace is not shared.
// `bridge_ports` are {sandbox local port, host loopback port} source-side forwards (pasta -T local:host); `expose_ports`
// are {host loopback port, sandbox local port} target-side forwards (pasta -t 127.0.0.1/host:local).
fs::path find_pasta();                       // throws if missing
inline constexpr const char* kPastaDns = "192.0.2.53";   // RFC 5737 TEST-NET-1: intercepted by pasta --dns-forward
std::string pasta_resolv_conf();             // /etc/resolv.conf for the sandbox
Strings pasta_argv(const fs::path& pasta, const Strings& inner, const std::vector<int>& connect_ports = {},
                   const std::vector<int>& publish_ports = {},
                   const std::vector<std::pair<int, int>>& bridge_ports = {},
                   const std::vector<std::pair<int, int>>& expose_ports = {});

// Runs argv in the foreground, forwarding SIGTERM/SIGHUP, returns the exit code.
// `cgroup_procs`: when set, the child enters that cgroup before exec (a failure exits 126, never runs unlimited).
// `memlock_bytes`: when non-zero, the child sets RLIMIT_MEMLOCK soft+hard to that value before exec.
int run_with_signals(const Strings& argv, const fs::path& cgroup_procs = {}, unsigned long long memlock_bytes = 0);

// Like run_with_signals, but when `filter` is set and stdin+stdout are terminals the program runs on a
// fresh pty that is its controlling terminal, and everything it prints passes through TermFilter before it
// reaches your real terminal (no clipboard writes, no fake titles/links, no reply-injection, modes restored
// on exit). Because the sandbox's tty is the pty, TIOCSTI can only type into the sandbox itself, so no
// `--new-session` (and none of its Ctrl-C/job-control/ /dev/tty side effects) is needed.
// `wrapper_makes_ctty`: argv starts with a privileged wrapper (sudo ...) that must keep seeing YOUR terminal session,
// because sudo's ticket is tied to it: a new session here would make sudo ask for the password a second time. The
// pty then becomes the controlling terminal further in (`setsid -w -c`, see NetNs::wrap) instead of in this child.
bool terminal_proxy_possible();
// `on_copy`: when set, the program's OSC 52 clipboard writes are handed to it (only with the filter active).
int run_sandbox(const Strings& argv, bool filter, bool wrapper_makes_ctty = false,
                const std::function<void(const std::string&)>& on_copy = {}, const fs::path& cgroup_procs = {},
                unsigned long long memlock_bytes = 0);

}  // namespace hf

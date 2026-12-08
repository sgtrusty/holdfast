// holdfast - --ssh-key: one key, held by a private ssh-agent on the host. Only the agent's socket enters the sandbox, so
// programs there can sign with the key while they run but cannot read or copy it.
#pragma once
#include <sys/types.h>

#include <functional>

#include "util/sys.hpp"

namespace hf::ssh {

// The private key file `name` in $HOLDFAST_SSH_KEYS. Throws Error when the variable is unset, the name is not a plain
// file name, or there is no such regular file: a key you ask for by name is never silently skipped.
fs::path find_key(const std::string& name, const fs::path& home);

// -P limits which libraries the agent may load for PKCS#11 / FIDO providers. It runs on the HOST and the sandbox can
// talk to it, so the list matches nothing.
Strings agent_argv(const fs::path& socket);

// ~/.config/holdfast/known_hosts: host keys you have approved. Standard known_hosts format.
fs::path trust_file(const fs::path& home);

// What `ssh-keygen -F HOST -f FILE` prints; it handles hashed names, so holdfast parses no known_hosts syntax itself.
using HostLookup = std::function<std::string(const std::string& host, const fs::path& file)>;
std::string system_lookup(const std::string& host, const fs::path& file);

struct HostSources {
    HostLookup lookup;
    std::function<std::string(const std::string& host)> scan;           // ssh-keyscan
    std::function<std::string(const std::string& lines)> fingerprint;   // ssh-keygen -l
    std::function<bool(const std::string& question)> ask;               // empty: never ask, never write (print / check)
};
std::string system_scan(const std::string& host);
std::string system_fingerprint(const std::string& lines);

// The listed hosts that have an entry in `trust`, with those entries and nothing else. A missing one is offered from
// `user_known` (your own known_hosts) or the network, and saved only if you say yes; declined hosts are left out.
// Throws Error when the list is empty or no host is trusted: a key is never usable against any server.
struct Trusted {
    Strings hosts;
    std::string lines;
};
Trusted trusted_hosts(const Strings& hosts, const fs::path& trust, const fs::path& user_known, const HostSources& src);

// ssh-add restricted (-h, OpenSSH 8.9+) so the agent signs only for sessions with these hosts.
Strings add_argv(const fs::path& socket, const fs::path& key, const fs::path& known_hosts, const Strings& hosts);

// A running agent on `socket` holding exactly `key`, usable only for `hosts` (ssh-add asks for the passphrase on your
// terminal). Killed by the destructor.
class Agent {
public:
    Agent(const User& u, const fs::path& socket, const fs::path& key, const fs::path& known_hosts, const Strings& hosts);
    ~Agent() { stop(); }
    Agent(const Agent&) = delete;
    Agent& operator=(const Agent&) = delete;

private:
    void stop();
    pid_t pid_ = -1;
};

}  // namespace hf::ssh

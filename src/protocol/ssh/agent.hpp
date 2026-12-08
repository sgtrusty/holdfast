// holdfast - --ssh-key: one key, held by a private ssh-agent on the host. Only the agent's socket enters the sandbox, so
// programs there can sign with the key while they run but cannot read or copy it.
#pragma once
#include <sys/types.h>

#include "util/sys.hpp"

namespace hf::ssh {

// The private key file `name` in $HOLDFAST_SSH_KEYS. Throws Error when the variable is unset, the name is not a plain
// file name, or there is no such regular file: a key you ask for by name is never silently skipped.
fs::path find_key(const std::string& name, const fs::path& home);

// -P limits which libraries the agent may load for PKCS#11 / FIDO providers. It runs on the HOST and the sandbox can
// talk to it, so the list matches nothing.
Strings agent_argv(const fs::path& socket);

// A running agent on `socket` holding exactly `key` (ssh-add asks for the passphrase on your terminal). Killed by the
// destructor.
class Agent {
public:
    Agent(const User& u, const fs::path& socket, const fs::path& key);
    ~Agent() { stop(); }
    Agent(const Agent&) = delete;
    Agent& operator=(const Agent&) = delete;

private:
    void stop();
    pid_t pid_ = -1;
};

}  // namespace hf::ssh

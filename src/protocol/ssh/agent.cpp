#include "protocol/ssh/agent.hpp"

#include <sys/prctl.h>
#include <unistd.h>

#include <chrono>
#include <csignal>
#include <regex>
#include <thread>

#include "core/paths.hpp"

namespace hf::ssh {

fs::path find_key(const std::string& spec, const fs::path& home) {
    fs::path key = expand_home(spec, home);
    if (!key.is_absolute()) {
        static const std::regex ok("^[A-Za-z0-9_][A-Za-z0-9._-]{0,63}$");
        if (!std::regex_match(spec, ok))
            throw Error("ssh key: expected a file name in HOLDFAST_SSH_KEYS, or an absolute (or ~/) path: " + spec);
        const auto dir = ssh_keys_dir(home);
        if (!dir) throw Error(cat("ssh key '", spec, "' needs HOLDFAST_SSH_KEYS (export HOLDFAST_SSH_KEYS=/path/to/your/key/dir), or give its full path"));
        key = *dir / spec;
    }
    if (key.extension() == ".pub") throw Error("ssh key: give the private key, not the .pub file: " + key.string());
    std::error_code ec;
    if (!fs::is_regular_file(fs::symlink_status(key, ec)))
        throw Error(cat("no ssh key '", spec, "': ", key.string(), " is not a regular file (symlinks are refused)"));
    return key;
}

Strings agent_argv(const fs::path& socket) {
    return {"ssh-agent", "-D", "-a", socket.string(), "-P", "/nonexistent/*"};
}

Agent::Agent(const User& u, const fs::path& socket, const fs::path& key) {
    for (const char* tool : {"ssh-agent", "ssh-add"})
        if (!which(tool)) throw Error(cat(tool, " not found; install OpenSSH on your host, or drop --ssh-key"));
    const Strings argv = as_user(u, agent_argv(socket));
    std::vector<char*> av;
    for (const auto& a : argv) av.push_back(const_cast<char*>(a.c_str()));
    av.push_back(nullptr);
    pid_ = fork();
    if (pid_ < 0) throw Error("fork failed");
    if (pid_ == 0) {
        setpgid(0, 0);                              // a Ctrl-C meant for the sandbox must not kill the agent
        prctl(PR_SET_PDEATHSIG, SIGTERM);           // nor may an unlocked key outlive a killed holdfast
        execvp(av[0], av.data());
        _exit(127);
    }
    try {
        std::error_code ec;
        for (int i = 0; i < 200 && child_alive(pid_) && !fs::exists(socket, ec); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        if (!fs::exists(socket, ec)) throw Error("ssh-agent did not start; see its message above");
        if (!run(as_user(u, {"env", "SSH_AUTH_SOCK=" + socket.string(), "ssh-add", "-q", "--", key.string()})).ok())
            throw Error(cat("ssh-add could not load ", key.string(), " (wrong passphrase, not a private key, or mode not 0600)"));
    } catch (...) {
        stop();
        throw;
    }
}

void Agent::stop() {
    if (pid_ <= 0) return;
    kill(pid_, SIGTERM);
    wait_child(pid_);
    pid_ = -1;
}

}  // namespace hf::ssh

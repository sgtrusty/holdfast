#include "protocol/ssh/agent.hpp"

#include <sys/prctl.h>
#include <unistd.h>

#include <chrono>
#include <csignal>
#include <regex>
#include <sstream>
#include <thread>

#include "core/paths.hpp"
#include "util/log.hpp"

namespace hf::ssh {

fs::path find_key(const std::string& spec, const fs::path& home) {
    static const std::regex ok("^[A-Za-z0-9_][A-Za-z0-9._-]{0,63}$");
#ifdef HOLDFAST_PARANOID_SSH
    // Paranoid build: a key is only ever a plain name inside $HOLDFAST_SSH_KEYS. No absolute, ~/ or relative paths,
    // so a typo or a ../ can never point the agent at some other key.
    if (!std::regex_match(spec, ok))
        throw Error("ssh key: this build (PARANOID_SSH) only takes a file name from HOLDFAST_SSH_KEYS, not a path: " + spec);
    fs::path key = expand_home(spec, home);   // a plain name has no ~/, so this stays relative
#else
    fs::path key = expand_home(spec, home);
#endif
    if (!key.is_absolute()) {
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

fs::path trust_file(const fs::path& home) { return home / ".config/holdfast/known_hosts"; }

std::string system_lookup(const std::string& host, const fs::path& file) {
    if (!which("ssh-keygen")) throw Error("ssh-keygen not found; install OpenSSH on your host, or drop --ssh-key");
    return capture({"ssh-keygen", "-F", host, "-f", file.string()}).out;
}

std::string system_scan(const std::string& host) {
    if (!which("ssh-keyscan")) return "";
    return capture({"ssh-keyscan", "-T", "5", "-t", "ed25519", host}).out;
}

std::string system_fingerprint(const std::string& lines) {
    RunOpts o;
    o.argv = {"ssh-keygen", "-l", "-f", "-"};
    o.stdin_data = lines;
    o.capture = true;
    return run(o).out;
}

namespace {

// known_hosts lines without the comments both ssh-keygen -F and ssh-keyscan add.
std::string entries(const std::string& text) {
    std::istringstream in(text);
    std::string line, out;
    while (std::getline(in, line))
        if (!line.empty() && line[0] != '#') out += line + "\n";
    return out;
}

std::string entries_in(const std::string& host, const fs::path& file, const HostLookup& lookup) {
    std::error_code ec;
    return fs::is_regular_file(file, ec) ? entries(lookup(host, file)) : "";
}

void append_entries(const fs::path& file, const std::string& lines) {
    std::error_code ec;
    std::string old = fs::exists(file, ec) ? read_file(file) : "";
    if (!old.empty() && old.back() != '\n') old += '\n';
    make_private_dir(file.parent_path());
    write_file(file, old + lines, 0600);
}

// Show a host key we found and save it only on an explicit yes. Returns the entries, or "" when declined or not found.
std::string offer_host(const std::string& host, const fs::path& trust, const fs::path& user_known, const HostSources& src) {
    std::string lines = entries_in(host, user_known, src.lookup);
    std::string from = "already in your " + user_known.string();
    if (lines.empty()) {
        lines = entries(src.scan(host));
        from = "fetched from the network just now: compare it with the fingerprint " + host + " publishes";
    }
    if (lines.empty()) {
        log::warn(cat("no host key found for ", host));
        return "";
    }
    if (!src.ask(cat("\nHost key for ", host, " (", from, ")\n", src.fingerprint(lines), "Trust it and save to ", trust.string(), "?")))
        return "";
    append_entries(trust, lines);
    return lines;
}

}  // namespace

Trusted trusted_hosts(const Strings& hosts, const fs::path& trust, const fs::path& user_known, const HostSources& src) {
    if (hosts.empty()) throw Error("an ssh key needs the hosts it may sign in to: add `[ssh] hosts = github.com ...` to the profile");
    Trusted t;
    for (const auto& host : hosts) {
        std::string lines = entries_in(host, trust, src.lookup);
        if (lines.empty() && src.ask) lines = offer_host(host, trust, user_known, src);
        if (lines.empty()) {
            log::warn(cat("ssh: the key will not work for ", host, " (no trusted host key; remove it from [ssh] hosts to stop being asked)"));
            continue;
        }
        t.hosts.push_back(host);
        t.lines += lines;
    }
    if (t.hosts.empty())
        throw Error(cat("no trusted host key for any of: ", join(hosts, " "), ". Run in a terminal to be asked, or add them to ", trust.string()));
    return t;
}

Strings add_argv(const fs::path& socket, const fs::path& key, const fs::path& known_hosts, const Strings& hosts) {
    Strings v = {"env", "SSH_AUTH_SOCK=" + socket.string(), "ssh-add", "-q", "-H", known_hosts.string()};
    for (const auto& h : hosts) v.insert(v.end(), {"-h", h});
    v.insert(v.end(), {"--", key.string()});
    return v;
}

Agent::Agent(const User& u, const fs::path& socket, const fs::path& key, const fs::path& known_hosts, const Strings& hosts) {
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
        if (!run(as_user(u, add_argv(socket, key, known_hosts, hosts))).ok())
            throw Error(cat("ssh-add could not load ", key.string(), " (wrong passphrase, not a private key, mode not 0600, or OpenSSH older than 8.9)"));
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

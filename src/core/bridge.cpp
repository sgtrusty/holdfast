#include "core/bridge.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fstream>
#include <list>
#include <set>
#include <sstream>
#include <string>

#include "util/log.hpp"
#include "util/sys.hpp"

namespace hf {

namespace {

constexpr const char* kLiveHeader = "holdfast-bridge-v2";
constexpr const char* kBridgeLock = "bridge.lock";
constexpr const char* kBridgeLive = "bridge.live";

struct ScopedFd {
    int fd = -1;
    ScopedFd() = default;
    explicit ScopedFd(int v) : fd(v) {}
    ~ScopedFd() { if (fd >= 0) ::close(fd); }
    ScopedFd(const ScopedFd&) = delete;
    ScopedFd& operator=(const ScopedFd&) = delete;
    int release() { const int v = fd; fd = -1; return v; }
};

bool parse_port(const std::string& s, int& port) {
    if (s.empty() || s.size() > 5 || s.find_first_not_of("0123456789") != std::string::npos) return false;
    int v = 0;
    for (char c : s) v = v * 10 + (c - '0');
    if (v < 1 || v > 65535) return false;
    port = v;
    return true;
}

bool parse_u64(const std::string& s, unsigned long long& out) {
    if (s.empty() || s.size() > 20 || s.find_first_not_of("0123456789") != std::string::npos) return false;
    unsigned long long v = 0;
    for (char c : s) {
        const unsigned digit = static_cast<unsigned>(c - '0');
        if (v > (18446744073709551615ULL - digit) / 10ULL) return false;
        v = v * 10ULL + digit;
    }
    out = v;
    return true;
}

bool parse_hex_port(const std::string& s, int& port) {
    if (s.empty() || s.size() > 4 || s.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) return false;
    int v = 0;
    for (char c : s) {
        int d = 0;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
        else d = c - 'A' + 10;
        v = v * 16 + d;
    }
    if (v < 1 || v > 65535) return false;
    port = v;
    return true;
}

bool valid_generation(const std::string& s) {
    if (s.empty() || s.size() > 64) return false;
    return std::all_of(s.begin(), s.end(), [](unsigned char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

std::string random_hex() {
    unsigned char buf[16];
    size_t off = 0;
    while (off < sizeof buf) {
        const ssize_t n = ::getrandom(buf + off, sizeof buf - off, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            throw Error(cat("cannot generate a bridge generation token: ", std::strerror(errno)));
        }
        if (n == 0) continue;
        off += static_cast<size_t>(n);
    }
    static const char* hx = "0123456789abcdef";
    std::string out;
    out.reserve(32);
    for (unsigned char c : buf) {
        out.push_back(hx[c >> 4]);
        out.push_back(hx[c & 0x0f]);
    }
    return out;
}

std::string lease_file_name(const std::string& generation) { return cat("bridge.", generation, ".lock"); }

int open_state_dir(const fs::path& state) {
    return ::open(state.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
}

void check_regular_fd(int fd, const fs::path& path) {
    struct stat st{};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode))
        throw Error(cat("bridge file ", path.string(), " is not a regular file"));
}

int pick_free_loopback_port(std::set<int>& exclude) {
    for (int attempt = 0; attempt < 64; ++attempt) {
        const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0) throw Error(cat("cannot create a socket to choose a bridge endpoint: ", std::strerror(errno)));
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        a.sin_port = 0;
        if (::bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
            const int e = errno;
            ::close(fd);
            throw Error(cat("cannot choose a free host loopback port for [network] expose: ", std::strerror(e)));
        }
        socklen_t len = sizeof a;
        if (::getsockname(fd, reinterpret_cast<sockaddr*>(&a), &len) != 0) {
            const int e = errno;
            ::close(fd);
            throw Error(cat("cannot read the chosen bridge endpoint port: ", std::strerror(e)));
        }
        ::close(fd);
        const int port = static_cast<int>(ntohs(a.sin_port));
        if (port >= 1 && exclude.find(port) == exclude.end()) {
            exclude.insert(port);
            return port;
        }
    }
    throw Error("could not find a free host loopback port for [network] expose");
}

int pick_guard_listener(std::set<int>& exclude) {
    for (int attempt = 0; attempt < 64; ++attempt) {
        const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0) throw Error(cat("cannot create a bridge guard socket: ", std::strerror(errno)));
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        a.sin_port = 0;
        if (::bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
            const int e = errno;
            ::close(fd);
            throw Error(cat("cannot bind a bridge guard endpoint: ", std::strerror(e)));
        }
        socklen_t len = sizeof a;
        if (::getsockname(fd, reinterpret_cast<sockaddr*>(&a), &len) != 0) {
            const int e = errno;
            ::close(fd);
            throw Error(cat("cannot read the bridge guard endpoint: ", std::strerror(e)));
        }
        const int port = static_cast<int>(ntohs(a.sin_port));
        if (port >= 1 && exclude.find(port) == exclude.end()) {
            if (::listen(fd, 16) != 0) {
                const int e = errno;
                ::close(fd);
                throw Error(cat("cannot listen on the bridge guard endpoint: ", std::strerror(e)));
            }
            exclude.insert(port);
            return fd;
        }
        ::close(fd);
    }
    throw Error("could not find a free host loopback port for a bridge guard");
}

void write_all_fd(int fd, const std::string& data, const char* what) {
    size_t off = 0;
    while (off < data.size()) {
        const ssize_t n = ::write(fd, data.data() + off, data.size() - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            throw Error(cat("cannot write ", what, ": ", std::strerror(errno)));
        }
        off += static_cast<size_t>(n);
    }
}

std::string read_fd_text(int fd, const fs::path& path) {
    std::string text;
    char buf[4096];
    for (;;) {
        const ssize_t n = ::read(fd, buf, sizeof buf);
        if (n < 0) {
            if (errno == EINTR) continue;
            throw Error(cat("cannot read ", path.string(), ": ", std::strerror(errno)));
        }
        if (n == 0) break;
        text.append(buf, static_cast<size_t>(n));
        if (text.size() > 65536) throw Error(cat(path.string(), " is too large"));
    }
    return text;
}

struct LivePort {
    int target = 0;
    int host = 0;
    unsigned long long inode = 0;
};
struct LiveState {
    std::string profile, instance, generation;
    long pid = 0;
    std::vector<LivePort> ports;
};

LiveState parse_live_state(const std::string& text, const fs::path& path) {
    auto bad = [&](const std::string& why) -> Error {
        return Error(cat("bridge live state ", path.string(), " is invalid (", why, "); stop the target and restart it"));
    };
    std::istringstream in(text);
    std::string line;
    if (!std::getline(in, line) || trim(line) != kLiveHeader) throw bad("missing header");
    LiveState st;
    bool have_profile = false, have_instance = false, have_pid = false, have_gen = false;
    for (int no = 2; std::getline(in, line); ++no) {
        line = trim(line);
        if (line.empty()) continue;
        const auto eq = line.find('=');
        if (eq == std::string::npos) throw bad(cat("line ", no, " has no '='"));
        const std::string key = trim(line.substr(0, eq)), val = trim(line.substr(eq + 1));
        if (key == "profile") {
            if (have_profile || val.empty()) throw bad("bad profile line");
            st.profile = val;
            have_profile = true;
        } else if (key == "instance") {
            if (have_instance || val.empty()) throw bad("bad instance line");
            st.instance = val;
            have_instance = true;
        } else if (key == "pid") {
            unsigned long long v = 0;
            if (have_pid || !parse_u64(val, v) || v == 0 || v > 2147483647ULL) throw bad("bad pid line");
            st.pid = static_cast<long>(v);
            have_pid = true;
        } else if (key == "generation") {
            if (have_gen || !valid_generation(val)) throw bad("bad generation line");
            st.generation = val;
            have_gen = true;
        } else if (key == "port") {
            const Strings w = split_ws(val);
            LivePort p;
            if (w.size() != 3 || !parse_port(w[0], p.target) || !parse_port(w[1], p.host) || !parse_u64(w[2], p.inode) || p.inode == 0)
                throw bad("bad port line");
            for (const auto& q : st.ports)
                if (q.target == p.target || q.host == p.host) throw bad("duplicate port");
            st.ports.push_back(p);
        } else {
            throw bad("unknown key '" + key + "'");
        }
    }
    if (!have_profile || !have_instance || !have_pid || !have_gen || st.ports.empty())
        throw bad("incomplete state");
    return st;
}

LiveState read_live_state(int fd, const fs::path& path) {
    return parse_live_state(read_fd_text(fd, path), path);
}

// Whether this specific target generation still holds its exclusive lease. The lease file is generation-unique, so
// a later restart of the same profile/instance can never make an old source guard look live again.
bool lease_is_live(int lease_fd) {
    if (::flock(lease_fd, LOCK_SH | LOCK_NB) == 0) {
        ::flock(lease_fd, LOCK_UN);
        return false;
    }
    return errno == EWOULDBLOCK;
}

// Inodes of the sockets listening on 127.0.0.1:want_port, optionally only those of one user.
std::set<unsigned long long> loopback_listener_inodes(int want_port, std::optional<uid_t> owner = std::nullopt) {
    std::set<unsigned long long> out;
    std::ifstream in("/proc/net/tcp");
    std::string line;
    if (!std::getline(in, line)) return out;
    while (std::getline(in, line)) {
        const Strings f = split_ws(line);
        if (f.size() < 10 || f[3] != "0A") continue;
        const auto colon = f[1].rfind(':');
        if (colon == std::string::npos || f[1].substr(0, colon) != "0100007F") continue;
        int port = 0;
        if (!parse_hex_port(f[1].substr(colon + 1), port) || port != want_port) continue;
        unsigned long long inode = 0, uid = 0;
        if (owner && (!parse_u64(f[7], uid) || uid != *owner)) continue;
        if (parse_u64(f[9], inode) && inode != 0) out.insert(inode);
    }
    return out;
}

bool listener_inode_present(int port, unsigned long long expected) {
    const auto inodes = loopback_listener_inodes(port);
    return inodes.find(expected) != inodes.end();
}

// pasta's listener on `port`, or 0. The user is the check, not the process: pasta makes itself non-dumpable right after it
// starts, so /proc/<pasta>/fd cannot be read (a check on it only ever passed when it ran within that first moment). Another
// user's socket is still refused, and if anything else holds the port pasta fails to bind it and the whole target ends. A
// process of the same user is not an opponent here: it could write bridge.live itself. Two listeners is ambiguous: refuse.
unsigned long long find_user_listener(int port, uid_t uid) {
    const auto inodes = loopback_listener_inodes(port, uid);
    return inodes.size() == 1 ? *inodes.begin() : 0;
}

struct TargetLease {
    int target_port = 0;
    int host_port = 0;
    unsigned long long inode = 0;
};

TargetLease lookup_live_bridge(const BridgeSpec& spec, const User& user, const Profile& target_profile, int& lease_out) {
    const std::string target_label = spec.instance == "default" ? target_profile.name : cat(target_profile.name, "@", spec.instance);
    Paths paths = make_paths(user, target_profile.name, "", spec.instance);
    const fs::path dir_path = paths.state;
    const fs::path live_path = bridge_live_path(paths);
    ScopedFd dir(open_state_dir(dir_path));
    if (dir.fd < 0) {
        if (errno == ENOENT)
            throw Error(cat("--bridge ", spec.target, ":", spec.port, ": target '", target_label,
                            "' is not running with [network] expose = ", spec.port, " (start it first)"));
        throw Error(cat("--bridge: cannot open ", dir_path.string(), ": ", std::strerror(errno)));
    }
    ScopedFd lock(::openat(dir.fd, kBridgeLock, O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
    if (lock.fd < 0) {
        if (errno == ENOENT)
            throw Error(cat("--bridge ", spec.target, ":", spec.port, ": target '", target_label,
                            "' is not running with [network] expose = ", spec.port, " (start it first)"));
        throw Error(cat("--bridge: cannot open ", (dir_path / kBridgeLock).string(), ": ", std::strerror(errno)));
    }
    check_regular_fd(lock.fd, dir_path / kBridgeLock);
    if (::flock(lock.fd, LOCK_SH | LOCK_NB) == 0) {
        ::flock(lock.fd, LOCK_UN);
        throw Error(cat("--bridge ", spec.target, ":", spec.port, ": target '", target_label,
                        "' is not running (stale bridge state at ", live_path.string(), "); start it first"));
    }
    if (errno != EWOULDBLOCK)
        throw Error(cat("--bridge: cannot verify target bridge lock on ", (dir_path / kBridgeLock).string(), ": ",
                        std::strerror(errno)));
    ScopedFd live(::openat(dir.fd, kBridgeLive, O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
    // The target holds its lock but pasta may still be starting (both sandboxes launched together): give it a moment.
    for (int i = 0; live.fd < 0 && errno == ENOENT && i < 50; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        live.fd = ::openat(dir.fd, kBridgeLive, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    }
    if (live.fd < 0) {
        if (errno == ENOENT)
            throw Error(cat("--bridge ", spec.target, ":", spec.port, ": target '", target_label,
                            "' is running but has not published an exposed port yet (wait until it is ready or restart it)"));
        throw Error(cat("--bridge: cannot open ", live_path.string(), ": ", std::strerror(errno)));
    }
    check_regular_fd(live.fd, live_path);
    const LiveState st = read_live_state(live.fd, live_path);
    if (st.profile != target_profile.name || st.instance != spec.instance)
        throw Error(cat("--bridge: live bridge state at ", live_path.string(), " belongs to '", st.profile, "@",
                        st.instance, "', not '", target_profile.name, "@", spec.instance, "'"));
    const LivePort* match = nullptr;
    for (const auto& p : st.ports)
        if (p.target == spec.port) { match = &p; break; }
    if (!match)
        throw Error(cat("--bridge ", spec.target, ":", spec.port, ": target '", target_label,
                        "' is running but does not expose port ", spec.port,
                        " for bridges; add `expose = ", spec.port, "` under [network] and restart it (publish = ... only grants host access)"));
    const std::string lease_name = lease_file_name(st.generation);
    ScopedFd lease(::openat(dir.fd, lease_name.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
    if (lease.fd < 0) {
        if (errno == ENOENT)
            throw Error(cat("--bridge ", spec.target, ":", spec.port, ": target '", target_label,
                            "' is not running (stale bridge generation); start it first"));
        throw Error(cat("--bridge: cannot open ", (dir_path / lease_name).string(), ": ", std::strerror(errno)));
    }
    check_regular_fd(lease.fd, dir_path / lease_name);
    if (!lease_is_live(lease.fd)) {
        throw Error(cat("--bridge ", spec.target, ":", spec.port, ": target '", target_label,
                        "' is not running (stale bridge state at ", live_path.string(), "); start it first"));
    }
    TargetLease out;
    out.target_port = match->target;
    out.host_port = match->host;
    out.inode = match->inode;
    lease_out = lease.release();
    return out;
}

void set_nonblocking(int fd) {
    const int fl = ::fcntl(fd, F_GETFL, 0);
    if (fl >= 0) (void)::fcntl(fd, F_SETFL, fl | O_NONBLOCK);
}

// Forwarding threads run on the host, outside the sandbox's [limits] pids, and the sandbox decides how many connections it
// opens. More than this at once are closed right away.
constexpr size_t kMaxGuardConnections = 128;

class GuardEndpoint {
public:
    GuardEndpoint(int lease_fd, int target_host_port, unsigned long long target_inode, std::set<int>& exclude)
        : lease_fd_(lease_fd), target_host_port_(target_host_port), target_inode_(target_inode) {
        std::set<int> local_exclude = exclude;
        listen_fd_ = pick_guard_listener(local_exclude);
        for (int p : local_exclude) exclude.insert(p);
        int pfd[2] = {-1, -1};
        if (::pipe2(pfd, O_CLOEXEC | O_NONBLOCK) != 0) {
            const int e = errno;
            ::close(listen_fd_);
            listen_fd_ = -1;
            throw Error(cat("cannot create the bridge guard wake pipe: ", std::strerror(e)));
        }
        wake_r_ = pfd[0];
        wake_w_ = pfd[1];
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        a.sin_port = 0;
        socklen_t len = sizeof a;
        if (::getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&a), &len) != 0) {
            cleanup();
            throw Error(cat("cannot read the bridge guard port: ", std::strerror(errno)));
        }
        port_ = static_cast<int>(ntohs(a.sin_port));
        try {
            accept_thread_ = std::thread([this] { accept_loop(); });
        } catch (...) {
            cleanup();
            throw;
        }
    }

    ~GuardEndpoint() {
        stop_.store(true);
        if (wake_w_ >= 0) {
            const char byte = 1;
            (void)::write(wake_w_, &byte, 1);
        }
        if (accept_thread_.joinable()) accept_thread_.join();
        for (auto& w : workers_) if (w.thread.joinable()) w.thread.join();
        for (int fd : {listen_fd_, wake_r_, wake_w_, lease_fd_})
            if (fd >= 0) ::close(fd);
    }

    GuardEndpoint(const GuardEndpoint&) = delete;
    GuardEndpoint& operator=(const GuardEndpoint&) = delete;
    int port() const { return port_; }

private:
    void cleanup() {
        // The lease fd stays with the caller until construction succeeds; it owns and closes it on failure.
        for (int fd : {listen_fd_, wake_r_, wake_w_})
            if (fd >= 0) ::close(fd);
        listen_fd_ = wake_r_ = wake_w_ = -1;
        port_ = 0;
    }

    bool lease_live() {
        std::lock_guard<std::mutex> lk(lease_mu_);
        if (lease_fd_ < 0) return false;
        return lease_is_live(lease_fd_);
    }

    struct Worker {
        std::atomic<bool> done{false};
        std::thread thread;
    };

    // A finished thread keeps its stack until it is joined; only the accept thread touches the list while it runs.
    void reap() {
        for (auto it = workers_.begin(); it != workers_.end();) {
            if (!it->done.load()) { ++it; continue; }
            it->thread.join();
            it = workers_.erase(it);
        }
    }

    // Connect without blocking for good: a target whose backlog is full must not hold up the end of the run.
    bool connect_target(int up) {
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        a.sin_port = htons(static_cast<uint16_t>(target_host_port_));
        set_nonblocking(up);
        if (::connect(up, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0) return true;
        if (errno != EINPROGRESS) return false;
        for (int i = 0; i < 50 && !stop_.load(); ++i) {
            pollfd pf{up, POLLOUT, 0};
            const int n = ::poll(&pf, 1, 100);
            if (n < 0 && errno != EINTR) return false;
            if (n <= 0) continue;
            int err = 0;
            socklen_t len = sizeof err;
            return ::getsockopt(up, SOL_SOCKET, SO_ERROR, &err, &len) == 0 && err == 0;
        }
        return false;
    }

    void accept_loop() {
        while (!stop_.load()) {
            pollfd fds[2] = {{listen_fd_, POLLIN, 0}, {wake_r_, POLLIN, 0}};
            const int n = ::poll(fds, 2, -1);
            if (n < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (fds[1].revents & (POLLIN | POLLHUP | POLLERR)) break;
            if (fds[0].revents & (POLLIN | POLLERR | POLLHUP)) {
                const int cfd = ::accept4(listen_fd_, nullptr, nullptr, SOCK_CLOEXEC);
                if (cfd < 0) {
                    if (errno == EMFILE || errno == ENFILE) std::this_thread::sleep_for(std::chrono::milliseconds(50));   // it stays pending: no busy loop
                    continue;
                }
                reap();
                if (workers_.size() >= kMaxGuardConnections) { ::close(cfd); continue; }
                Worker& w = workers_.emplace_back();
                try {
                    w.thread = std::thread([this, cfd, &w] { handle(cfd); w.done.store(true); });
                } catch (...) {
                    workers_.pop_back();
                    ::close(cfd);
                }
            }
        }
    }

    void handle(int cfd) {
        auto finish = [&](int up) {
            if (up >= 0) ::close(up);
            ::close(cfd);
        };
        if (stop_.load() || !lease_live()) { finish(-1); return; }
        const int up = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (up < 0) { finish(-1); return; }
        if (!connect_target(up)) { finish(up); return; }
        // Check both the generation lease and the exact listener inode after connect: if the target exited and the
        // port was reused, the connected socket is closed without forwarding a single byte.
        if (!lease_live() || !listener_inode_present(target_host_port_, target_inode_)) { finish(up); return; }
        set_nonblocking(cfd);
        std::string c2u, u2c;
        bool c_eof = false, u_eof = false, c_wr_shut = false, u_wr_shut = false;
        while (!stop_.load()) {
            if (c_eof && c2u.empty() && !u_wr_shut) {
                ::shutdown(up, SHUT_WR);
                u_wr_shut = true;
            }
            if (u_eof && u2c.empty() && !c_wr_shut) {
                ::shutdown(cfd, SHUT_WR);
                c_wr_shut = true;
            }
            if (c_eof && u_eof && c2u.empty() && u2c.empty()) break;
            pollfd fds[2] = {{cfd, 0, 0}, {up, 0, 0}};
            if (!c_eof && c2u.size() < 65536) fds[0].events |= POLLIN;
            if (!u2c.empty()) fds[0].events |= POLLOUT;
            if (!u_eof && u2c.size() < 65536) fds[1].events |= POLLIN;
            if (!c2u.empty()) fds[1].events |= POLLOUT;
            const int n = ::poll(fds, 2, 200);
            if (n < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (n == 0) continue;
            bool bad = false;
            auto read_into = [&](int fd, std::string& dst, bool& eof, short revents) {
                if (!(revents & (POLLIN | POLLHUP | POLLERR))) return;
                char buf[16384];
                for (;;) {
                    const ssize_t r = ::read(fd, buf, sizeof buf);
                    if (r > 0) {
                        dst.append(buf, static_cast<size_t>(r));
                        if (dst.size() >= 65536) break;
                    } else if (r == 0) {
                        eof = true;
                        break;
                    } else if (errno == EINTR) {
                        continue;
                    } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                        break;
                    } else {
                        bad = true;
                        break;
                    }
                }
            };
            read_into(cfd, c2u, c_eof, fds[0].revents);
            read_into(up, u2c, u_eof, fds[1].revents);
            auto write_from = [&](int fd, std::string& src, short revents) {
                if (bad || src.empty() || !(revents & POLLOUT)) return;
                const ssize_t w = ::write(fd, src.data(), src.size());
                if (w > 0) src.erase(0, static_cast<size_t>(w));
                else if (w < 0 && errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) bad = true;
            };
            write_from(cfd, u2c, fds[0].revents);
            write_from(up, c2u, fds[1].revents);
            if (bad || ((fds[0].revents | fds[1].revents) & POLLNVAL)) break;
        }
        finish(up);
    }

    int lease_fd_ = -1;
    int target_host_port_ = 0;
    unsigned long long target_inode_ = 0;
    int listen_fd_ = -1;
    int wake_r_ = -1;
    int wake_w_ = -1;
    int port_ = 0;
    std::atomic<bool> stop_{false};
    std::mutex lease_mu_;
    std::thread accept_thread_;
    std::list<Worker> workers_;             // a list: a running thread holds a reference to its entry
};

}  // namespace

BridgeSpec parse_bridge_spec(const std::string& s) {
    auto bad = [&](const std::string& why) -> Error {
        return Error(cat("--bridge expects TARGET[@INSTANCE]:PORT (e.g. pyroclast:8083), got '", s, "'", why.empty() ? "" : ": " + why));
    };
    if (s.empty()) throw bad("empty");
    const auto colon = s.rfind(':');
    if (colon == std::string::npos) throw bad("no ':' before the port");
    const std::string port_text = s.substr(colon + 1);
    if (port_text.empty() || port_text.size() > 5 || port_text.find_first_not_of("0123456789") != std::string::npos)
        throw bad("port must be 1..65535");
    const int port = std::stoi(port_text);
    if (port < 1 || port > 65535) throw bad("port must be 1..65535");
    std::string t = s.substr(0, colon);
    if (t.empty()) throw bad("no target profile");
    if (t.find(':') != std::string::npos) throw bad("too many ':'");
    for (unsigned char c : t)
        if (c <= 0x20 || c == 0x7f) throw bad("target must not contain whitespace");
    BridgeSpec out;
    out.port = port;
    if (t.find('/') == std::string::npos && t.find('@') != std::string::npos) {
        const auto at = t.rfind('@');
        if (at == 0 || at + 1 >= t.size()) throw bad("expected TARGET[@INSTANCE]:PORT");
        out.target = t.substr(0, at);
        out.instance = t.substr(at + 1);
        if (!valid_instance_name(out.instance)) throw bad("invalid instance name '" + out.instance + "'");
    } else {
        out.target = t;
    }
    return out;
}

fs::path bridge_live_path(const Paths& paths) { return paths.state / kBridgeLive; }

BridgeExpose::BridgeExpose(const Paths& paths, const Profile& p, uid_t listener_uid, const std::vector<int>& exclude_host_ports)
    : listener_uid_(listener_uid) {
    make_private_dir(paths.state);
    make_secure_dir(paths.state);
    dirfd_ = open_state_dir(paths.state);
    if (dirfd_ < 0) throw Error(cat("cannot open bridge state directory ", paths.state.string(), ": ", std::strerror(errno)));
    profile_name_ = p.name;
    instance_ = p.instance;
    try {
        const fs::path lock_path = paths.state / kBridgeLock;
        const int lock_fd = ::openat(dirfd_, kBridgeLock, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (lock_fd < 0) throw Error(cat("cannot create bridge owner lock ", lock_path.string(), ": ", std::strerror(errno)));
        check_regular_fd(lock_fd, lock_path);
        if (::fchmod(lock_fd, 0600) != 0) {
            const int e = errno;
            ::close(lock_fd);
            throw Error(cat("cannot chmod ", lock_path.string(), ": ", std::strerror(e)));
        }
        try { own_fd(lock_fd); } catch (...) { ::close(lock_fd); throw; }
        if (::flock(lock_fd, LOCK_EX | LOCK_NB) != 0) {
            const int e = errno;
            ::close(lock_fd);
            if (e == EWOULDBLOCK)
                throw Error(cat("another run of '", state_label(p), "' is already exposing bridge ports; only one live bridge target per instance is supported"));
            throw Error(cat("cannot lock bridge owner lock ", lock_path.string(), ": ", std::strerror(e)));
        }
        lock_fd_ = lock_fd;

        // Under the persistent owner lock, invalidate any state left by a crashed target before doing anything else.
        // The publisher thread later atomically renames a complete new generation into place.
        if (::unlinkat(dirfd_, kBridgeLive, 0) != 0 && errno != ENOENT)
            throw Error(cat("cannot remove stale bridge live state ", bridge_live_path(paths).string(), ": ", std::strerror(errno)));

        generation_ = random_hex();
        lease_name_ = lease_file_name(generation_);
        const int lease_fd = ::openat(dirfd_, lease_name_.c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (lease_fd < 0)
            throw Error(cat("cannot create bridge lease ", (paths.state / lease_name_).string(), ": ", std::strerror(errno)));
        lease_fd_ = lease_fd;
        if (::fchmod(lease_fd_, 0600) != 0) throw Error(cat("cannot chmod bridge lease: ", std::strerror(errno)));
        own_fd(lease_fd_);
        if (::flock(lease_fd_, LOCK_EX | LOCK_NB) != 0)
            throw Error(cat("cannot lock bridge lease ", (paths.state / lease_name_).string(), ": ", std::strerror(errno)));

        std::set<int> exclude(exclude_host_ports.begin(), exclude_host_ports.end());
        exclude.insert(p.net_publish_ports.begin(), p.net_publish_ports.end());
        exclude.insert(p.net_connect_ports.begin(), p.net_connect_ports.end());
        for (int target_port : p.net_expose_ports) {
            const int host_port = pick_free_loopback_port(exclude);
            mappings_.emplace_back(host_port, target_port);
        }
        if (mappings_.empty()) throw Error("no [network] expose ports to publish");
        publisher_ = std::thread([this] { publish_loop(); });
    } catch (...) {
        if (lease_fd_ >= 0) {
            ::close(lease_fd_);
            lease_fd_ = -1;
            if (!lease_name_.empty()) (void)::unlinkat(dirfd_, lease_name_.c_str(), 0);
        }
        if (lock_fd_ >= 0) {
            (void)::unlinkat(dirfd_, kBridgeLive, 0);
            ::close(lock_fd_);
            lock_fd_ = -1;
        }
        if (dirfd_ >= 0) {
            ::close(dirfd_);
            dirfd_ = -1;
        }
        throw;
    }
}

void BridgeExpose::publish_loop() {
    for (;;) {
        {
            std::unique_lock<std::mutex> lk(publish_mu_);
            if (stop_publish_) return;
        }
        std::vector<unsigned long long> inodes;
        for (const auto& mapping : mappings_) {
            const unsigned long long inode = find_user_listener(mapping.first, listener_uid_);
            if (inode == 0) break;
            inodes.push_back(inode);
        }
        if (inodes.size() == mappings_.size()) {
            try {
                write_live_state(inodes);
            } catch (const std::exception& e) {
                log::warn(cat("cannot publish bridge live state: ", e.what()));
            }
            return;
        }
        std::unique_lock<std::mutex> lk(publish_mu_);
        if (publish_cv_.wait_for(lk, std::chrono::milliseconds(100), [this] { return stop_publish_; })) return;
    }
}

void BridgeExpose::write_live_state(const std::vector<unsigned long long>& inodes) {
    if (inodes.size() != mappings_.size()) throw Error("internal: bridge inode count mismatch");
    std::string data = cat(kLiveHeader, "\nprofile=", profile_name_, "\ninstance=", instance_, "\npid=", ::getpid(),
                           "\ngeneration=", generation_, "\n");
    for (size_t i = 0; i < mappings_.size(); ++i)
        data += cat("port=", mappings_[i].second, " ", mappings_[i].first, " ", inodes[i], "\n");
    const std::string tmp = cat(kBridgeLive, ".", generation_, ".tmp");
    int fd = ::openat(dirfd_, tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) throw Error(cat("cannot create bridge live state temp file: ", std::strerror(errno)));
    try {
        if (::fchmod(fd, 0600) != 0) throw Error(cat("cannot chmod bridge live state: ", std::strerror(errno)));
        own_fd(fd);
        write_all_fd(fd, data, "bridge live state");
        if (::fsync(fd) != 0) throw Error(cat("cannot sync bridge live state: ", std::strerror(errno)));
        if (::close(fd) != 0) {
            fd = -1;
            throw Error(cat("cannot close bridge live state: ", std::strerror(errno)));
        }
        fd = -1;
    } catch (...) {
        if (fd >= 0) ::close(fd);
        (void)::unlinkat(dirfd_, tmp.c_str(), 0);
        throw;
    }
    if (::renameat(dirfd_, tmp.c_str(), dirfd_, kBridgeLive) != 0) {
        const int e = errno;
        (void)::unlinkat(dirfd_, tmp.c_str(), 0);
        throw Error(cat("cannot publish bridge live state: ", std::strerror(e)));
    }
    (void)::fsync(dirfd_);
}

BridgeExpose::~BridgeExpose() {
    {
        std::lock_guard<std::mutex> lk(publish_mu_);
        stop_publish_ = true;
    }
    publish_cv_.notify_all();
    if (publisher_.joinable()) publisher_.join();
    if (dirfd_ >= 0) {
        if (lock_fd_ >= 0) (void)::unlinkat(dirfd_, kBridgeLive, 0);
        if (lease_fd_ >= 0) {
            ::close(lease_fd_);                    // release the generation lease before removing its file
            lease_fd_ = -1;
        }
        if (!lease_name_.empty()) (void)::unlinkat(dirfd_, lease_name_.c_str(), 0);
        if (lock_fd_ >= 0) {
            ::close(lock_fd_);
            lock_fd_ = -1;
        }
        ::close(dirfd_);
        dirfd_ = -1;
    }
}

struct BridgeGuards::Impl {
    std::vector<std::unique_ptr<GuardEndpoint>> endpoints;
    std::vector<std::pair<int, int>> mappings;
};

BridgeGuards::BridgeGuards(const Strings& specs, const User& user, const Profile& source) : impl_(std::make_unique<Impl>()) {
    if (specs.empty()) return;
    std::set<int> source_ports(source.net_connect_ports.begin(), source.net_connect_ports.end());
    source_ports.insert(source.net_publish_ports.begin(), source.net_publish_ports.end());
    source_ports.insert(source.net_expose_ports.begin(), source.net_expose_ports.end());
    std::set<int> host_ports(source.net_connect_ports.begin(), source.net_connect_ports.end());
    host_ports.insert(source.net_publish_ports.begin(), source.net_publish_ports.end());
    host_ports.insert(source.net_expose_ports.begin(), source.net_expose_ports.end());
    for (const auto& raw : specs) {
        const BridgeSpec spec = parse_bridge_spec(raw);
        if (source_ports.find(spec.port) != source_ports.end())
            throw Error(cat("--bridge ", raw, ": source sandbox port ", spec.port,
                            " is already used by another bridge, connect_ports, publish or expose"));
        source_ports.insert(spec.port);
        Profile target = load_profile_file(find_profile(spec.target, user.home.string()));
        int lease_fd = -1;
        const TargetLease live = lookup_live_bridge(spec, user, target, lease_fd);
        try {
            auto endpoint = std::make_unique<GuardEndpoint>(lease_fd, live.host_port, live.inode, host_ports);
            lease_fd = -1;   // owned by GuardEndpoint now
            impl_->mappings.emplace_back(spec.port, endpoint->port());
            impl_->endpoints.push_back(std::move(endpoint));
            log::info(cat("net: bridge ", raw, " -> guarded host 127.0.0.1:", impl_->mappings.back().second,
                          " -> target 127.0.0.1:", live.host_port, " (sandbox 127.0.0.1:", live.target_port, ")"));
        } catch (...) {
            if (lease_fd >= 0) ::close(lease_fd);
            throw;
        }
    }
}

BridgeGuards::~BridgeGuards() = default;

const std::vector<std::pair<int, int>>& BridgeGuards::mappings() const { return impl_->mappings; }

}  // namespace hf

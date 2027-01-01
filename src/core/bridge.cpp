#include "core/bridge.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <set>
#include <sstream>

#include "util/log.hpp"
#include "util/sys.hpp"

namespace hf {

namespace {

constexpr const char* kLiveHeader = "holdfast-bridge-v1";

bool parse_port(const std::string& s, int& port) {
    if (s.empty() || s.size() > 5 || s.find_first_not_of("0123456789") != std::string::npos) return false;
    const int v = std::stoi(s);
    if (v < 1 || v > 65535) return false;
    port = v;
    return true;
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

void write_all(int fd, const std::string& data) {
    size_t off = 0;
    while (off < data.size()) {
        const ssize_t n = ::write(fd, data.data() + off, data.size() - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            throw Error(cat("cannot write bridge live state: ", std::strerror(errno)));
        }
        off += static_cast<size_t>(n);
    }
}

struct LiveState {
    std::string profile, instance;
    long pid = 0;
    std::vector<std::pair<int, int>> ports;   // {target port, host port}
};

LiveState read_live_state(int fd, const fs::path& path) {
    std::string text;
    char buf[4096];
    for (;;) {
        const ssize_t n = ::read(fd, buf, sizeof buf);
        if (n < 0) {
            if (errno == EINTR) continue;
            throw Error(cat("cannot read bridge live state ", path.string(), ": ", std::strerror(errno)));
        }
        if (n == 0) break;
        text.append(buf, static_cast<size_t>(n));
        if (text.size() > 65536) throw Error(cat("bridge live state ", path.string(), " is too large"));
    }
    auto bad = [&](const std::string& why) -> Error {
        return Error(cat("bridge live state ", path.string(), " is invalid (", why, "); stop the target and restart it"));
    };
    std::istringstream in(text);
    std::string line;
    if (!std::getline(in, line) || trim(line) != kLiveHeader) throw bad("missing header");
    LiveState st;
    bool have_profile = false, have_instance = false, have_pid = false;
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
            if (have_pid || val.empty() || val.find_first_not_of("0123456789") != std::string::npos) throw bad("bad pid line");
            st.pid = std::stol(val);
            have_pid = true;
        } else if (key == "port") {
            const Strings w = split_ws(val);
            int target = 0, host = 0;
            if (w.size() != 2 || !parse_port(w[0], target) || !parse_port(w[1], host)) throw bad("bad port line");
            for (const auto& p : st.ports)
                if (p.first == target || p.second == host) throw bad("duplicate port");
            st.ports.emplace_back(target, host);
        } else {
            throw bad("unknown key '" + key + "'");
        }
    }
    if (!have_profile || !have_instance || !have_pid || st.pid <= 0 || st.ports.empty())
        throw bad("incomplete state");
    return st;
}

std::pair<int, int> lookup_live_bridge(const BridgeSpec& spec, const User& user, const Profile& target_profile) {
    const std::string target_label = spec.instance == "default" ? target_profile.name : cat(target_profile.name, "@", spec.instance);
    Paths paths = make_paths(user, target_profile.name, "", spec.instance);
    const fs::path file = bridge_live_path(paths);
    const int fd = ::open(file.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) {
        if (errno == ENOENT)
            throw Error(cat("--bridge ", spec.target, ":", spec.port, ": target '", target_label,
                            "' is not running with [network] expose = ", spec.port, " (start it first)"));
        throw Error(cat("--bridge: cannot open ", file.string(), ": ", std::strerror(errno)));
    }
    // The target holds an exclusive lock for its lifetime. If a shared lock can be taken here, the file is stale.
    if (::flock(fd, LOCK_SH | LOCK_NB) == 0) {
        ::close(fd);
        throw Error(cat("--bridge ", spec.target, ":", spec.port, ": target '", target_label,
                        "' is not running (stale bridge state at ", file.string(), "); start it first"));
    }
    if (errno != EWOULDBLOCK) {
        const int e = errno;
        ::close(fd);
        throw Error(cat("--bridge: cannot verify target bridge lock on ", file.string(), ": ", std::strerror(e)));
    }
    LiveState st;
    try {
        st = read_live_state(fd, file);
    } catch (...) {
        ::close(fd);
        throw;
    }
    ::close(fd);
    if (st.profile != target_profile.name || st.instance != spec.instance)
        throw Error(cat("--bridge: live bridge state at ", file.string(), " belongs to '", st.profile, "@", st.instance,
                        "', not '", target_profile.name, "@", spec.instance, "'"));
    for (const auto& [target_port, host_port] : st.ports)
        if (target_port == spec.port) return {target_port, host_port};
    throw Error(cat("--bridge ", spec.target, ":", spec.port, ": target '", target_label,
                    "' is running but does not expose port ", spec.port,
                    " for bridges; add `expose = ", spec.port, "` under [network] and restart it (publish = ... only grants host access)"));
}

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

fs::path bridge_live_path(const Paths& paths) { return paths.state / "bridge.live"; }

BridgeExpose::BridgeExpose(const Paths& paths, const Profile& p, const std::vector<int>& exclude_host_ports) {
    make_private_dir(paths.state);
    path_ = bridge_live_path(paths);
    const int fd = ::open(path_.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) throw Error(cat("cannot create bridge live state ", path_.string(), ": ", std::strerror(errno)));
    if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
        const int e = errno;
        ::close(fd);
        if (e == EWOULDBLOCK)
            throw Error(cat("another run of '", state_label(p), "' is already exposing bridge ports; only one live bridge target per instance is supported"));
        throw Error(cat("cannot lock bridge live state ", path_.string(), ": ", std::strerror(e)));
    }
    fd_ = fd;
    try {
        std::set<int> exclude(exclude_host_ports.begin(), exclude_host_ports.end());
        exclude.insert(p.net_publish_ports.begin(), p.net_publish_ports.end());
        exclude.insert(p.net_connect_ports.begin(), p.net_connect_ports.end());
        for (int target_port : p.net_expose_ports) {
            const int host_port = pick_free_loopback_port(exclude);
            mappings_.emplace_back(host_port, target_port);
        }
        if (mappings_.empty()) throw Error("no [network] expose ports to publish");
        std::string data = cat(kLiveHeader, "\nprofile=", p.name, "\ninstance=", p.instance, "\npid=", ::getpid(), "\n");
        for (const auto& [host_port, target_port] : mappings_)
            data += cat("port=", target_port, " ", host_port, "\n");
        if (::ftruncate(fd_, 0) != 0 || ::lseek(fd_, 0, SEEK_SET) < 0)
            throw Error(cat("cannot reset bridge live state ", path_.string(), ": ", std::strerror(errno)));
        write_all(fd_, data);
    } catch (...) {
        ::close(fd_);
        fd_ = -1;
        std::error_code ec;
        fs::remove(path_, ec);
        throw;
    }
}

BridgeExpose::~BridgeExpose() {
    if (fd_ < 0) return;
    std::error_code ec;
    fs::remove(path_, ec);
    ::close(fd_);
    fd_ = -1;
}

std::vector<std::pair<int, int>> resolve_bridges(const Strings& specs, const User& user, const Profile& source) {
    std::vector<std::pair<int, int>> out;
    if (specs.empty()) return out;
    std::set<int> source_ports(source.net_connect_ports.begin(), source.net_connect_ports.end());
    source_ports.insert(source.net_publish_ports.begin(), source.net_publish_ports.end());
    source_ports.insert(source.net_expose_ports.begin(), source.net_expose_ports.end());
    for (const auto& raw : specs) {
        const BridgeSpec spec = parse_bridge_spec(raw);
        if (source_ports.find(spec.port) != source_ports.end())
            throw Error(cat("--bridge ", raw, ": source sandbox port ", spec.port,
                            " is already used by another bridge, connect_ports, publish or expose"));
        source_ports.insert(spec.port);
        Profile target = load_profile_file(find_profile(spec.target, user.home.string()));
        const auto [target_port, host_port] = lookup_live_bridge(spec, user, target);
        out.emplace_back(target_port, host_port);
        log::info(cat("net: bridge ", raw, " -> host 127.0.0.1:", host_port,
                      " (sandbox 127.0.0.1:", target_port, ")"));
    }
    return out;
}

}  // namespace hf

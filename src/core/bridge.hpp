// holdfast - per-run bridge between two pasta sandboxes (no daemon, no persistent host state)
#pragma once
#include <utility>
#include <vector>

#include "core/paths.hpp"
#include "core/profile.hpp"

namespace hf {

// --bridge TARGET[@INSTANCE]:PORT: reach TARGET's loopback PORT from the source sandbox on the same port.
struct BridgeSpec {
    std::string target;
    std::string instance = "default";
    int port = 0;
};
BridgeSpec parse_bridge_spec(const std::string& s);

// <profile state>/bridge.live: while a target with [network] expose = PORT runs, it holds an exclusive flock on this
// file and records the random host-loopback endpoint chosen for each exposed port. The destructor removes it.
fs::path bridge_live_path(const Paths& paths);

class BridgeExpose {
public:
    // exclude_host_ports: extra host ports not to pick for an expose endpoint (publish/connect ports are always excluded).
    BridgeExpose(const Paths& paths, const Profile& p, const std::vector<int>& exclude_host_ports = {});
    ~BridgeExpose();
    BridgeExpose(const BridgeExpose&) = delete;
    BridgeExpose& operator=(const BridgeExpose&) = delete;
    // {host loopback port, target sandbox loopback port}
    const std::vector<std::pair<int, int>>& mappings() const { return mappings_; }

private:
    fs::path path_;
    int fd_ = -1;
    std::vector<std::pair<int, int>> mappings_;
};

// Resolves --bridge specs against live target bridge.live files. Only [network] expose ports count; publish does not.
// Returns pasta -T mappings {source local port, target host endpoint port}.
std::vector<std::pair<int, int>> resolve_bridges(const Strings& specs, const User& user, const Profile& source);

}  // namespace hf

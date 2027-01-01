// holdfast - per-run bridge between two pasta sandboxes (no daemon, no persistent host state)
#pragma once
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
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

// <profile state>/bridge.live: while a target with [network] expose = PORT is ready, it records the random
// host-loopback endpoints and their verified listener inodes. <state>/bridge.lock is the persistent single-owner
// lock and is never unlinked; each live generation also owns a generation-specific lease file. The destructor removes
// the live state and its lease while still holding the owner lock.
fs::path bridge_live_path(const Paths& paths);

class BridgeExpose {
public:
    // exclude_host_ports: extra host ports not to pick for an expose endpoint (publish/connect ports are always excluded).
    // listener_uid: the user pasta runs as. The live state is published only after each exposed host endpoint is a
    // listening socket of that user, so a source never accepts a stale endpoint or a port another user grabbed first.
    BridgeExpose(const Paths& paths, const Profile& p, uid_t listener_uid, const std::vector<int>& exclude_host_ports = {});
    ~BridgeExpose();
    BridgeExpose(const BridgeExpose&) = delete;
    BridgeExpose& operator=(const BridgeExpose&) = delete;
    // {host loopback port, target sandbox loopback port}
    const std::vector<std::pair<int, int>>& mappings() const { return mappings_; }

private:
    void publish_loop();
    void write_live_state(const std::vector<unsigned long long>& inodes);

    uid_t listener_uid_;
    int dirfd_ = -1;
    int lock_fd_ = -1;
    int lease_fd_ = -1;
    std::string profile_name_, instance_;
    std::string generation_, lease_name_;
    std::vector<std::pair<int, int>> mappings_;   // {host port, target port}
    std::thread publisher_;
    std::mutex publish_mu_;
    std::condition_variable publish_cv_;
    bool stop_publish_ = false;
};

// Source-side bridge guards. Each --bridge gets a host-loopback listener owned by the source process for its whole
// run and a guarded proxy to the target's host endpoint. The proxy verifies the target generation lease and the
// exact target listener inode before and after connecting, and stops forwarding as soon as that target exits; the
// guard listener stays bound until the source exits, so a reused target port can never reach another service.
class BridgeGuards {
public:
    BridgeGuards(const Strings& specs, const User& user, const Profile& source);
    ~BridgeGuards();
    BridgeGuards(const BridgeGuards&) = delete;
    BridgeGuards& operator=(const BridgeGuards&) = delete;
    // pasta -T mappings {source sandbox local port, source guard host endpoint port}
    const std::vector<std::pair<int, int>>& mappings() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace hf

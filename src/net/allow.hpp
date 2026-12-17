// holdfast - what net = pasta may reach: internet without the LAN by default, or only an allow list.
// pasta itself cannot filter, and removing routes is not a boundary (a socket bound to the interface with
// SO_BINDTODEVICE is sent "on link" without a route), so both are enforced by an nftables output filter inside
// pasta's network namespace. See docs/DEFERRED.md for why this is not (yet) a proxy.
#pragma once
#include <ctime>
#include <functional>
#include <map>

#include "util/common.hpp"

namespace hf {

inline constexpr std::time_t kIpListTtl = 3600;      // seconds a looked-up address list is reused

// A lowercase DNS name with at least one dot. No IP literals, wildcards or ports.
bool valid_allow_host(const std::string& h);
// A globally routable unicast IPv4/IPv6 literal. Loopback, LAN, link-local, CGNAT, multicast, documentation and
// IPv4-embedding IPv6 ranges are not: a DNS answer must never open a path into your network.
bool is_public_address(const std::string& a);

struct IpEntry {
    std::time_t resolved = 0, expires = 0;
    Strings addresses;
};
using IpList = std::map<std::string, IpEntry>;       // host -> entry

IpList parse_ip_list(const std::string& text);       // unreadable entries are dropped (they are looked up again)
std::string render_ip_list(const IpList& l);

using Resolver = std::function<Strings(const std::string&)>;   // host -> address literals; empty = failed
Strings system_resolve(const std::string& host);

// Host -> public addresses, from `cache` while fresh (unless `force`), else from `resolve`. Throws Error when a host has
// no usable address: an expired entry is never reused.
std::map<std::string, Strings> resolve_allow(const Strings& hosts, const fs::path& cache, std::time_t now, bool force,
                                             const Resolver& resolve);

// Default-drop output ruleset: loopback, plus tcp to these addresses on these ports. No addresses = only loopback
// (what `[network] internet = no` uses so connect_ports via pasta -T still work).
std::string nft_ruleset(const std::map<std::string, Strings>& addrs, const std::vector<int>& ports);
// Default pasta filter: everything except private ranges and `local` (the host's own subnets, "addr/bits").
std::string nft_lan_block(const Strings& local);
// "192.168.1.7" + "255.255.255.0" -> "192.168.1.0/24"; empty for a /0 mask or bad input.
std::string network_prefix(const std::string& addr, const std::string& mask);
Strings local_prefixes();                            // network_prefix of every non-loopback interface address

// Whether the host has an IPv6 default route. Without one pasta cannot carry IPv6, and a client that tries the AAAA
// address first sees a reset ("Connection refused") instead of falling back quickly.
bool host_has_ipv6_route();
// The same map without IPv6 addresses; throws Error when a host would be left with none.
std::map<std::string, Strings> without_ipv6(const std::map<std::string, Strings>& addrs);

// /etc/hosts lines pinning each name to the addresses the filter lets through.
std::string pinned_hosts(const std::map<std::string, Strings>& addrs);

}  // namespace hf

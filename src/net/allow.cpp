#include "net/allow.hpp"

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netdb.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cstdint>
#include <regex>
#include <set>
#include <sstream>

#include "core/launch.hpp"
#include "util/log.hpp"
#include "util/sys.hpp"

namespace hf {

bool valid_allow_host(const std::string& h) {
    // The last label must start with a letter, which also rules out IPv4 literals.
    static const std::regex ok("^([a-z0-9]([a-z0-9-]{0,61}[a-z0-9])?\\.)+[a-z]([a-z0-9-]{0,61}[a-z0-9])?$");
    return h.size() <= 253 && std::regex_match(h, ok);
}

bool is_public_address(const std::string& a) {
    in_addr v4{};
    if (inet_pton(AF_INET, a.c_str(), &v4) == 1) {
        const uint32_t x = ntohl(v4.s_addr);
        auto in = [x](uint32_t net, int bits) { return (x >> (32 - bits)) == (net >> (32 - bits)); };
        return !(in(0x00000000, 8) || in(0x0A000000, 8) || in(0x64400000, 10) || in(0x7F000000, 8) || in(0xA9FE0000, 16) ||
                 in(0xAC100000, 12) || in(0xC0000000, 24) || in(0xC0000200, 24) || in(0xC0A80000, 16) ||
                 in(0xC6120000, 15) || in(0xC6336400, 24) || in(0xCB007100, 24) || x >= 0xE0000000);
    }
    in6_addr v6{};
    if (inet_pton(AF_INET6, a.c_str(), &v6) != 1) return false;
    const uint8_t* b = v6.s6_addr;
    if ((b[0] & 0xE0) != 0x20) return false;                                   // only global unicast, 2000::/3
    if (b[0] == 0x20 && b[1] == 0x02) return false;                            // 6to4 embeds an IPv4 address
    if (b[0] == 0x20 && b[1] == 0x01 && b[2] == 0 && b[3] == 0) return false;  // Teredo
    return !(b[0] == 0x20 && b[1] == 0x01 && b[2] == 0x0D && b[3] == 0xB8);    // documentation
}

IpList parse_ip_list(const std::string& text) {
    static const std::regex head(R"re(^\["([^"]+)"\]$)re");
    static const std::regex stamp(R"(^(resolved|expires) = ([0-9]{1,12})$)");
    static const std::regex list(R"(^addresses = \[(.*)\]$)");
    static const std::regex item(R"re("([0-9a-f.:]+)")re");
    IpList out;
    std::string line, host;
    std::istringstream in(text);
    std::smatch m;
    while (std::getline(in, line)) {
        if (std::regex_match(line, m, head)) {
            host = valid_allow_host(m[1]) ? m[1].str() : "";
        } else if (host.empty()) {
            continue;
        } else if (std::regex_match(line, m, stamp)) {
            (m[1] == "resolved" ? out[host].resolved : out[host].expires) = static_cast<std::time_t>(std::stoll(m[2]));
        } else if (std::regex_match(line, m, list)) {
            const std::string body = m[1];
            for (std::sregex_iterator it(body.begin(), body.end(), item), end; it != end; ++it) {
                const std::string a = (*it)[1];
                if (is_public_address(a)) out[host].addresses.push_back(a);    // these end up in a firewall rule
            }
        }
    }
    return out;
}

std::string render_ip_list(const IpList& l) {
    std::string s = "# Written by holdfast: addresses looked up for [network] allow. Safe to delete.\n";
    for (const auto& [host, e] : l) {
        Strings quoted;
        for (const auto& a : e.addresses) quoted.push_back("\"" + a + "\"");
        s += cat("\n[\"", host, "\"]\nresolved = ", static_cast<long long>(e.resolved), "\nexpires = ",
                 static_cast<long long>(e.expires), "\naddresses = [", join(quoted, ", "), "]\n");
    }
    return s;
}

Strings system_resolve(const std::string& host) {
    addrinfo hints{};
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_ADDRCONFIG;
    addrinfo* res = nullptr;
    if (getaddrinfo(host.c_str(), nullptr, &hints, &res) != 0) return {};
    Strings out;
    for (const addrinfo* i = res; i; i = i->ai_next) {
        char buf[NI_MAXHOST];
        if (getnameinfo(i->ai_addr, i->ai_addrlen, buf, sizeof buf, nullptr, 0, NI_NUMERICHOST) == 0) out.emplace_back(buf);
    }
    freeaddrinfo(res);
    return out;
}

std::map<std::string, Strings> resolve_allow(const Strings& hosts, const fs::path& cache, std::time_t now, bool force,
                                             const Resolver& resolve) {
    IpList list;
    std::error_code ec;
    if (fs::exists(cache, ec)) list = parse_ip_list(read_file(cache));
    std::map<std::string, Strings> out;
    bool changed = false;
    for (const auto& host : hosts) {
        const auto it = list.find(host);
        // `resolved <= now` also expires entries stamped by a clock that has since moved back.
        if (!force && it != list.end() && !it->second.addresses.empty() && it->second.resolved <= now &&
            now < it->second.expires && it->second.expires - it->second.resolved <= kIpListTtl) {
            out[host] = it->second.addresses;
            continue;
        }
        std::set<std::string> found;
        for (const auto& a : resolve(host)) {
            if (is_public_address(a)) found.insert(a);
            else log::warn(cat("net allow: ignoring non-public address ", a, " for ", host));
        }
        if (found.empty())
            throw Error(cat("net allow: no usable address for '", host, "'; check the name and your connection, "
                            "remove it from [network] allow, or run with --net=none"));
        const Strings addrs(found.begin(), found.end());
        list[host] = IpEntry{now, now + kIpListTtl, addrs};
        out[host] = addrs;
        changed = true;
    }
    if (changed) {
        make_private_dir(cache.parent_path());
        const fs::path tmp = cat(cache.string(), ".", getpid());               // rename: concurrent runs see whole files
        write_file(tmp, render_ip_list(list), 0600);
        fs::rename(tmp, cache);
    }
    return out;
}

std::string nft_ruleset(const std::map<std::string, Strings>& addrs, const std::vector<int>& ports) {
    std::set<std::string> v4, v6;
    for (const auto& [host, list] : addrs)
        for (const auto& a : list) (a.find(':') == std::string::npos ? v4 : v6).insert(a);
    Strings port_words;
    for (int p : ports) port_words.push_back(std::to_string(p));
    const std::string dport = cat(" tcp dport { ", join(port_words, ", "), " } accept\n");
    auto set = [](const std::set<std::string>& s) { return join(Strings(s.begin(), s.end()), ", "); };

    std::string r = "table inet holdfast {\n  chain output {\n    type filter hook output priority 0; policy drop;\n"
                    "    oifname \"lo\" accept\n";
    if (!v4.empty()) r += cat("    ip daddr { ", set(v4), " }", dport);
    if (!v6.empty()) {
        // Neighbour discovery never leaves the link (hop limit 255), and IPv6 does not work without it.
        r += "    icmpv6 type { nd-neighbor-solicit, nd-neighbor-advert, nd-router-solicit } ip6 hoplimit 255 accept\n";
        r += cat("    ip6 daddr { ", set(v6), " }", dport);
    }
    r += "    meta l4proto tcp reject with tcp reset\n    reject\n  }\n}\n";   // fail fast instead of hanging
    return r;
}

std::string nft_lan_block(const Strings& local) {
    // Private, link-local, CGNAT, multicast and reserved ranges.
    Strings blocked = {"0.0.0.0/8", "10.0.0.0/8", "100.64.0.0/10", "127.0.0.0/8", "169.254.0.0/16", "172.16.0.0/12",
                       "192.0.0.0/24", "192.168.0.0/16", "198.18.0.0/15", "224.0.0.0/4", "240.0.0.0/4",
                       "fc00::/7", "fe80::/10", "ff00::/8"};
    blocked.insert(blocked.end(), local.begin(), local.end());
    std::string r = cat("table inet holdfast {\n  chain output {\n    type filter hook output priority 0; policy accept;\n"
                        "    oifname \"lo\" accept\n"
                        // pasta's DNS forwarder: the lookup itself is made by pasta, on the host side.
                        "    ip daddr ", kPastaDns, " udp dport 53 accept\n"
                        "    ip daddr ", kPastaDns, " tcp dport 53 accept\n"
                        "    icmpv6 type { nd-neighbor-solicit, nd-neighbor-advert, nd-router-solicit } ip6 hoplimit 255 accept\n");
    // One rule per prefix: nft refuses overlapping intervals inside one set.
    for (const auto& p : blocked) r += cat("    ", p.find(':') == std::string::npos ? "ip" : "ip6", " daddr ", p, " reject\n");
    return r + "  }\n}\n";
}

std::string network_prefix(const std::string& addr, const std::string& mask) {
    for (const int family : {AF_INET, AF_INET6}) {
        unsigned char a[16] = {}, m[16] = {};
        if (inet_pton(family, addr.c_str(), a) != 1 || inet_pton(family, mask.c_str(), m) != 1) continue;
        int bits = 0;
        for (int i = 0; i < (family == AF_INET ? 4 : 16); ++i) {
            a[i] = static_cast<unsigned char>(a[i] & m[i]);
            for (int b = 7; b >= 0; --b) bits += (m[i] >> b) & 1;
        }
        char out[INET6_ADDRSTRLEN];
        if (bits == 0 || !inet_ntop(family, a, out, sizeof out)) return "";   // /0 would block the whole internet
        return cat(out, "/", bits);
    }
    return "";
}

Strings local_prefixes() {
    ifaddrs* all = nullptr;
    if (getifaddrs(&all) != 0) throw Error("cannot list network interfaces to block your LAN; use --net=none, or --lan to allow it");
    auto text = [](const sockaddr* s) -> std::string {
        char buf[INET6_ADDRSTRLEN];
        const void* a = s->sa_family == AF_INET ? static_cast<const void*>(&reinterpret_cast<const sockaddr_in*>(s)->sin_addr)
                                                : static_cast<const void*>(&reinterpret_cast<const sockaddr_in6*>(s)->sin6_addr);
        return inet_ntop(s->sa_family, a, buf, sizeof buf) ? buf : "";
    };
    std::set<std::string> out;
    for (const ifaddrs* i = all; i; i = i->ifa_next) {
        if (!i->ifa_addr || !i->ifa_netmask || (i->ifa_flags & IFF_LOOPBACK)) continue;
        if (i->ifa_addr->sa_family != AF_INET && i->ifa_addr->sa_family != AF_INET6) continue;
        const std::string p = network_prefix(text(i->ifa_addr), text(i->ifa_netmask));
        if (!p.empty()) out.insert(p);
    }
    freeifaddrs(all);
    return {out.begin(), out.end()};
}

bool host_has_ipv6_route() {
    // A default route (destination ::/0) on a non-loopback interface; /proc/net/ipv6_route columns: dest, dest-plen, ... , device.
    std::error_code ec;
    if (!fs::exists("/proc/net/ipv6_route", ec)) return false;
    std::istringstream in(read_file("/proc/net/ipv6_route"));
    std::string line;
    while (std::getline(in, line)) {
        std::istringstream f(line);
        std::string dest, plen, skip, dev;
        f >> dest >> plen;
        for (int i = 0; i < 8; ++i) f >> skip;                 // next hop plen, next hop, metric, refcnt, use, flags
        f >> dev;
        if (dest == "00000000000000000000000000000000" && plen == "00" && !dev.empty() && dev != "lo") return true;
    }
    return false;
}

std::map<std::string, Strings> without_ipv6(const std::map<std::string, Strings>& addrs) {
    std::map<std::string, Strings> out;
    for (const auto& [host, list] : addrs) {
        for (const auto& a : list)
            if (a.find(':') == std::string::npos) out[host].push_back(a);
        // Fail closed with a clear message rather than pin a name that can never connect.
        if (out[host].empty())
            throw Error(cat("net allow: '", host, "' only has IPv6 addresses and this host has no IPv6 route; "
                            "remove it from [network] allow or run with --net=none"));
    }
    return out;
}

std::string pinned_hosts(const std::map<std::string, Strings>& addrs) {
    std::string s;
    for (const auto& [host, list] : addrs)
        for (const auto& a : list) s += cat(a, " ", host, "\n");
    return s;
}

}  // namespace hf

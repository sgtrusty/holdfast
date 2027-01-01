#include "core/profile.hpp"

#include <algorithm>
#include <regex>

#include "core/datadefs.hpp"
#include "core/ini.hpp"
#include "net/allow.hpp"
#include "util/log.hpp"
#include "util/sys.hpp"

namespace hf {

namespace {

using Line = IniLine;

bool as_bool(const Line& l, const std::string& origin) {
    std::string v = lower(l.value);
    if (v == "true" || v == "yes" || v == "1" || v == "on") return true;
    if (v == "false" || v == "no" || v == "0" || v == "off") return false;
    throw ProfileError(cat(origin, ":", l.no, ": '", l.key, "' expects a boolean"));
}

[[noreturn]] void bad(const Line& l, const std::string& origin, const std::string& why) {
    throw ProfileError(cat(origin, ":", l.no, ": [", l.section, "] ", l.key, ": ", why));
}

MountSpec parse_mount(const Line& l, bool rw, bool optional) {
    MountSpec m;
    m.rw = rw; m.optional = optional;
    auto pos = l.value.find("=>");
    if (pos == std::string::npos) {
        m.src = trim(l.value);
    } else {
        m.src = trim(l.value.substr(0, pos));
        m.dst = trim(l.value.substr(pos + 2));
    }
    if (m.src.empty()) throw ProfileError(cat("line ", l.no, ": empty mount source"));
    return m;
}

void append_words(Strings& dst, const std::string& v) { for (auto& w : split_ws(v)) dst.push_back(w); }

unsigned parse_positive_uint(const Line& l, const std::string& origin, const char* key, unsigned max) {
    if (l.value.empty() || l.value.find_first_not_of("0123456789") != std::string::npos)
        bad(l, origin, std::string("expected a positive integer for ") + key);
    unsigned long long v = 0;
    for (char c : l.value) {
        v = v * 10 + static_cast<unsigned>(c - '0');
        if (v > max) bad(l, origin, cat(key, " must be at most ", max));
    }
    if (v == 0) bad(l, origin, cat(key, " must be at least 1"));
    return static_cast<unsigned>(v);
}

// An empty list means "every instance", so a key that names nothing must not silently widen the grant.
void append_instances(Strings& dst, const Line& l, const std::string& origin) {
    const Strings names = split_ws(l.value);
    if (names.empty()) bad(l, origin, "name at least one instance (or remove the key to allow all of them)");
    for (const auto& n : names) {
        if (!valid_instance_name(n)) bad(l, origin, "invalid instance name: " + n);
        dst.push_back(n);
    }
}

}  // namespace

bool valid_instance_name(const std::string& name) {
    static const std::regex ok("^[a-z0-9][a-z0-9_-]{0,31}$");
    return std::regex_match(name, ok);
}

void check_network_rules(const Profile& p, const std::string& o) {
    const bool outside_pasta = p.net == NetMode::Host || p.net == NetMode::Wireguard;
    if (p.net_lan && !p.net_allow.empty()) throw ProfileError(o + ": [network] lan = yes does not combine with allow");
    if (p.net_lan && outside_pasta) throw ProfileError(o + ": [network] lan only applies to mode = pasta");
    if (!p.net_internet && p.net_lan) throw ProfileError(o + ": [network] internet = no does not combine with lan");
    if (!p.net_internet && !p.net_allow.empty()) throw ProfileError(o + ": [network] internet = no does not combine with allow");
    if (!p.net_internet && outside_pasta) throw ProfileError(o + ": [network] internet = no only works with mode = pasta (or none)");
    if (!p.net_allow.empty() && outside_pasta)
        throw ProfileError(o + ": [network] allow only works with mode = pasta (or none, for --net=pasta)");
    if (!p.net_connect_ports.empty() && outside_pasta)
        throw ProfileError(o + ": [network] connect_ports only works with mode = pasta (or none, for --net=pasta)");
}

Profile parse_profile(const std::string& text, const std::string& o) {
    Profile p;
    for (const Line& l : parse_ini(text, o)) {
        const std::string &s = l.section, &k = l.key, &v = l.value;
        if (s == "profile") {
            if (k == "name") { p.name = v; p.name_set = true; }
            else if (k == "description") p.description = v;
            else if (k == "instance" || k == "harness")
                // An instance is a *run* choice, not a property of the profile: one file serves `claude` and `claude@work`.
                bad(l, o, "instances are chosen per run: holdfast run PROFILE@NAME (or --instance=NAME); "
                          "a profile file describes the app once");
            else if (k == "mode") {
                if (lower(v) == "host") p.root = RootMode::Host;
                else if (lower(v) == "bundle") p.root = RootMode::Bundle;
                else bad(l, o, "expected host|bundle");
            }
            else if (k == "command") p.command = split_words(v);
            else if (k == "hostname") p.hostname = v;
            else if (k == "os") {
                if (!valid_data_name(v)) bad(l, o, "expected an os name (data/os/NAME.profile)");
                p.os = v;
            }
            else if (k == "concurrent") p.concurrent = as_bool(l, o);
            else if (k == "new_session") p.new_session = as_bool(l, o);
            else if (k == "disable_userns") p.disable_userns = as_bool(l, o);
            else if (k == "terminal") {
                std::string x = lower(v);
                if (x == "filter") p.terminal = TermMode::Filter;
                else if (x == "passthrough") p.terminal = TermMode::Passthrough;
                else bad(l, o, "expected filter|passthrough");
            }
            else if (k == "seccomp") {
                if (v.empty()) bad(l, o, "expected default|none|/path/to/filter.bpf");
                p.seccomp = v;
            }
            else if (k == "cwd") {
                std::string x = lower(v);
                if (x == "none") p.cwd = CwdMode::None;
                else if (x == "ask") p.cwd = CwdMode::Ask;
                else if (x == "yes") p.cwd = CwdMode::Yes;
                else bad(l, o, "expected none|ask|yes");
            }
            else if (k == "cwd_dest") p.cwd_dest = v;
            else bad(l, o, "unknown key");
        } else if (s == "bin") {
            if (k == "allow") append_words(p.bins, v); else bad(l, o, "unknown key");
        } else if (s == "fs") {
            if (k == "ro") p.mounts.push_back(parse_mount(l, false, false));
            else if (k == "ro_try") p.mounts.push_back(parse_mount(l, false, true));
            else if (k == "rw") p.mounts.push_back(parse_mount(l, true, false));
            else if (k == "rw_try") p.mounts.push_back(parse_mount(l, true, true));
            else if (k == "tmpfs") p.tmpfs.push_back(v);
            else if (k == "deny") p.extra_deny.push_back(v);
            else if (k == "defaults") p.fs_defaults = as_bool(l, o);
            else if (k == "libs") {
                std::string x = lower(v);
                if (x == "minimal") p.libs = LibsMode::Minimal;
                else if (x == "full") p.libs = LibsMode::Full;
                else bad(l, o, "expected minimal|full (the old yes|no is gone)");
            }
            else bad(l, o, "unknown key");
        } else if (s == "libs") {
            if (k == "use") {
                Strings names;
                append_words(names, v);
                for (auto& n : names) if (!valid_data_name(n)) bad(l, o, "invalid lib name: " + n);
                p.lib_use.insert(p.lib_use.end(), names.begin(), names.end());
            }
            else if (k == "bind") bad(l, o, "concrete paths no longer live in profiles: name the libs you need with `use = ...`; "
                                            "the per-OS paths are generated into data/os/*.profile by `holdfast libs`");
            else bad(l, o, "unknown key");
        } else if (s == "home") {
            if (k == "user") p.fake_user = v;
            else if (k == "dirs") append_words(p.home_dirs, v);
            else if (k == "bind") p.home_binds.push_back(parse_mount(l, true, false));
            else if (k == "bind_try") p.home_binds.push_back(parse_mount(l, true, true));
            else if (k == "ro_bind") p.home_binds.push_back(parse_mount(l, false, false));
            else if (k == "ro_bind_try") p.home_binds.push_back(parse_mount(l, false, true));
            else bad(l, o, "unknown key");
        } else if (s == "env") {
            if (k == "set") {
                auto eq = v.find('=');
                if (eq == std::string::npos || eq == 0) bad(l, o, "expected NAME=VALUE");
                p.env_set.emplace_back(trim(v.substr(0, eq)), v.substr(eq + 1));
            }
            else if (k == "pass") append_words(p.env_pass, v);
            else if (k == "unset") append_words(p.env_unset, v);
            else bad(l, o, "unknown key");
        } else if (s == "network") {
            if (k == "mode") {
                std::string x = lower(v);
                if (x == "none") p.net = NetMode::None;
                else if (x == "host") p.net = NetMode::Host;
                else if (x == "pasta") p.net = NetMode::Pasta;
                else if (x == "wireguard") p.net = NetMode::Wireguard;
                else bad(l, o, "expected none|pasta|host|wireguard");
            }
            else if (k == "allow") {
                for (const auto& h : split_ws(lower(v))) {
                    if (!valid_allow_host(h)) bad(l, o, "expected host names (no IPs, wildcards or ports): " + h);
                    p.net_allow.push_back(h);
                }
            }
            else if (k == "lan") p.net_lan = as_bool(l, o);
            else if (k == "internet") p.net_internet = as_bool(l, o);
            else if (k == "ports") {
                p.net_ports.clear();
                for (const auto& w : split_ws(v)) {
                    if (w.size() > 5 || w.find_first_not_of("0123456789") != std::string::npos || std::stoi(w) < 1 || std::stoi(w) > 65535)
                        bad(l, o, "expected TCP ports 1..65535");
                    p.net_ports.push_back(std::stoi(w));
                }
                if (p.net_ports.empty()) bad(l, o, "expected at least one port");
            }
            else if (k == "connect_ports") {
                const Strings words = split_ws(v);
                if (words.empty()) bad(l, o, "expected at least one PORT[:R] (TCP port 1..65535)");
                for (const auto& w : words) {
                    const auto colon = w.find(':');
                    const std::string port_text = w.substr(0, colon);
                    const std::string access = colon == std::string::npos ? "r" : lower(w.substr(colon + 1));
                    if (port_text.empty() || port_text.size() > 5 ||
                        port_text.find_first_not_of("0123456789") != std::string::npos ||
                        std::stoi(port_text) < 1 || std::stoi(port_text) > 65535)
                        bad(l, o, "expected TCP port 1..65535 in " + w);
                    // R = sandbox initiates to host 127.0.0.1 (never inbound publishing). W/RW are reserved for a future
                    // publish mode; fail closed until the host->sandbox forwarding and its policy exist.
                    if (access != "r")
                        bad(l, o, "only :R (outbound connect to host 127.0.0.1) is implemented; :W/:RW publishing is not: " + w);
                    p.net_connect_ports.push_back(std::stoi(port_text));
                }
            }
            else if (k == "publish") {
                const Strings words = split_ws(v);
                if (words.empty()) bad(l, o, "expected at least one TCP port (host 127.0.0.1:PORT -> sandbox 127.0.0.1:PORT)");
                for (const auto& w : words) {
                    if (w.size() > 5 || w.find_first_not_of("0123456789") != std::string::npos || std::stoi(w) < 1 || std::stoi(w) > 65535)
                        bad(l, o, "expected TCP ports 1..65535");
                    const int port = std::stoi(w);
                    if (std::find(p.net_publish_ports.begin(), p.net_publish_ports.end(), port) == p.net_publish_ports.end())
                        p.net_publish_ports.push_back(port);
                }
            }
            else if (k == "expose") {
                const Strings words = split_ws(v);
                if (words.empty()) bad(l, o, "expected at least one TCP port (bridge access to sandbox 127.0.0.1:PORT)");
                for (const auto& w : words) {
                    if (w.size() > 5 || w.find_first_not_of("0123456789") != std::string::npos || std::stoi(w) < 1 || std::stoi(w) > 65535)
                        bad(l, o, "expected TCP ports 1..65535");
                    const int port = std::stoi(w);
                    if (std::find(p.net_expose_ports.begin(), p.net_expose_ports.end(), port) == p.net_expose_ports.end())
                        p.net_expose_ports.push_back(port);
                }
            }
            else if (k == "wg_conf") p.wg_conf = v;
            else if (k == "ns_name") p.ns_name = v;
            else if (k == "verify") p.net_verify = as_bool(l, o);
            else if (k == "subnet") {
                try { p.subnet_octet = std::stoi(v); } catch (...) { bad(l, o, "expected 1..254"); }
                if (p.subnet_octet < 1 || p.subnet_octet > 254) bad(l, o, "expected 1..254");
            }
            else bad(l, o, "unknown key");
        } else if (s == "ssh") {
            if (k == "allow_key") p.ssh_allow_key = as_bool(l, o);
            else if (k == "hosts") {
                for (const auto& h : split_ws(lower(v))) {
                    if (!valid_allow_host(h)) bad(l, o, "expected host names (no IPs, wildcards or ports): " + h);
                    p.ssh_hosts.push_back(h);
                }
            }
            else bad(l, o, "unknown key");
        } else if (s == "display") {
            if (k == "use") {
                if (!valid_data_name(v)) bad(l, o, "expected a display profile name (data/display/NAME.profile)");
                p.display_use = v;
            }
            else if (k == "allow_host") p.allow_host_display = as_bool(l, o);
            else if (k == "protocol" || k == "mode" || k == "size" || k == "wm" || k == "xauth" || k == "allow_host_x11" || k == "allow_host_wayland")
                bad(l, o, "moved out of profiles: describe the display once in data/display/NAME.profile (protocol, mode, size, wm, xauth) "
                          "and write `use = NAME` here; host access is now `allow_host = yes`");
            else bad(l, o, "unknown key");
        } else if (s == "audio") {
            if (k == "mode") {
                std::string x = lower(v);
                if (x == "none") p.audio = AudioMode::None;
                else if (x == "pulse") p.audio = AudioMode::Pulse;
                else if (x == "pipewire") p.audio = AudioMode::Pipewire;
                else bad(l, o, "expected none|pulse|pipewire");
            } else bad(l, o, "unknown key");
        } else if (s == "camera") {
            if (k == "mode") {
                std::string x = lower(v);
                if (x == "none") p.camera = CameraMode::None;
                else if (x == "v4l2") p.camera = CameraMode::V4l2;
                else bad(l, o, "expected none|v4l2");
            } else if (k == "instances") append_instances(p.camera_instances, l, o);
            else bad(l, o, "unknown key");
        } else if (s == "gpu") {
            if (k == "mode") {
                std::string x = lower(v);
                if (x == "none") p.gpu = GpuMode::None;
                else if (x == "amdgpu") p.gpu = GpuMode::Amdgpu;
                else bad(l, o, "expected none|amdgpu");
            } else if (k == "instances") append_instances(p.gpu_instances, l, o);
            else if (k == "allow_host_network") p.gpu_allow_host_network = as_bool(l, o);
            else if (k == "require_compaction_off") p.gpu_require_compaction_off = as_bool(l, o);
            else if (k == "select") {
                if (!p.gpu_select.empty()) bad(l, o, "give select once");
                const Strings words = split_ws(v);
                if (words.empty()) bad(l, o, "expected default|all, or one or more GPU indices (0 = highest)");
                for (const auto& w : words) {
                    const std::string x = lower(w);
                    if (x == "default" || x == "all") {
                        if (words.size() != 1) bad(l, o, "default|all cannot be combined with other selections");
                    } else if (w.empty() || w.size() > 5 || w.find_first_not_of("0123456789") != std::string::npos) {
                        bad(l, o, "expected default|all, or GPU indices (0 = highest), not: " + w);
                    }
                }
                p.gpu_select = words;
            } else bad(l, o, "unknown key");
        } else if (s == "limits") {
            if (k == "memory") {
                if (p.limits.memory_bytes != 0) bad(l, o, "give memory once");
                std::string err;
                if (!parse_memory_size(v, p.limits.memory_bytes, err)) bad(l, o, err);
            } else if (k == "cpus") {
                if (p.limits.cpus != 0) bad(l, o, "give cpus once");
                p.limits.cpus = parse_positive_uint(l, o, "cpus", 1024);
            } else if (k == "pids") {
                if (p.limits.pids != 0) bad(l, o, "give pids once");
                p.limits.pids = parse_positive_uint(l, o, "pids", 4194304);
            } else if (k == "memlock") {
                if (p.limits.memlock_bytes != 0) bad(l, o, "give memlock once");
                std::string err;
                if (!parse_memory_size(v, p.limits.memlock_bytes, err)) bad(l, o, err);
            } else bad(l, o, "unknown key");
        } else if (s == "screencast") {
            if (k == "mode") {
                std::string x = lower(v);
                if (x == "none") p.screencast = ScreencastMode::None;
                else if (x == "portal") p.screencast = ScreencastMode::Portal;
                else bad(l, o, "expected none|portal");
            } else if (k == "instances") append_instances(p.screencast_instances, l, o);
            else bad(l, o, "unknown key");
        } else if (s == "clipboard") {
            if (k == "mode") {
                std::string x = lower(v);
                if (x == "none") { p.clipboard_out = false; p.clipboard_image = false; }
                else if (x == "text" || x == "out") { p.clipboard_out = true; p.clipboard_image = false; }   // "out" is the old name
                else if (x == "image") { p.clipboard_out = true; p.clipboard_image = true; }   // text out + image in
                else bad(l, o, "expected none|text|image");
            }
            else if (k == "path") p.clipboard_path = v;
            else if (k == "sanitize") p.clipboard_sanitize = as_bool(l, o);
            else bad(l, o, "unknown key");
        } else if (s == "git") {
            if (k == "protect") p.git_protect = as_bool(l, o); else bad(l, o, "unknown key");
        } else if (s == "desktop") {
            if (k == "launcher") p.desktop_launcher = as_bool(l, o);
            else if (k == "terminal") p.desktop_terminal = as_bool(l, o);
            else if (k == "open_mount") {
                const std::string x = lower(v);
                if (x == "file") p.desktop_open_dir = false;
                else if (x == "dir") p.desktop_open_dir = true;   // wider: the whole directory of an opened file is writable
                else bad(l, o, "expected file|dir");
            }
            else if (k == "mime") {
                // Lands in MimeType=, where ';' separates entries: only plain type/subtype words get through.
                static const std::regex mime_ok("^[a-z0-9][a-z0-9.+-]*/[a-z0-9][a-z0-9.+-]*$");
                Strings words;
                append_words(words, v);
                if (words.empty()) bad(l, o, "expected one or more MIME types, e.g. text/markdown");
                for (auto& w : words) {
                    if (!std::regex_match(w, mime_ok)) bad(l, o, "invalid MIME type: " + w);
                    p.desktop_mime.push_back(w);
                }
            }
            else if (k == "icon") {
                // A data/icon file name, never a path: it is looked up under the data roots, not opened as given.
                static const std::regex icon_ok("^[a-z0-9][a-z0-9_-]{0,31}$");
                if (!std::regex_match(v, icon_ok)) bad(l, o, "icon must be the name of a file in data/icon (a-z, 0-9, _ -), no path");
                p.desktop_icon = v;
            }
            else if (k == "title") {
                // It lands in a .desktop file, where a newline would start a new key (e.g. Exec=).
                if (v.empty() || v.size() > 64) bad(l, o, "title must be 1-64 characters");
                for (unsigned char c : v)
                    if (c < 0x20 || c == 0x7f) bad(l, o, "title must not contain control characters");
                p.desktop_title = v;
            } else bad(l, o, "unknown key");
        } else if (s == "fonts") {
            if (k == "allow") append_words(p.font_families, v);
            else if (k == "fallback") {
                const std::string x = lower(v);
                if (x == "error" || x == "strict") p.font_fallback_any = false;
                else if (x == "any") p.font_fallback_any = true;
                else bad(l, o, "expected error|any");
            } else bad(l, o, "unknown key");
        } else if (s == "bundle") {
            if (k == "provision")
                bad(l, o, "moved out of profiles: write each install step as data/recipe/NAME.profile and list it under [recipes] use = NAME");
            else if (k == "id" || k == "alpine_version" || k == "alpine_mirror" || k == "alpine_sha256" || k == "packages")
                bad(l, o, "moved out of profiles: declare the OS setup once in data/os/NAME.profile (kind = bundle) and set [profile] os = NAME");
            else bad(l, o, "unknown key");
        } else if (s == "recipes") {
            if (k == "use") {
                Strings names;
                append_words(names, v);
                for (auto& n : names) if (!valid_data_name(n)) bad(l, o, "invalid recipe name: " + n);
                p.recipe_use.insert(p.recipe_use.end(), names.begin(), names.end());
            } else bad(l, o, "unknown key");
        } else if (s == "deps" || s == "artifacts") {
            throw ProfileError(cat(o, ":", l.no, ": [", s, "] was replaced by [recipes] use = NAME; data/recipe recipes declare "
                              "shared = yes|no"));
        } else {
            throw ProfileError(cat(o, ":", l.no, ": unknown section [", s, "]"));
        }
    }
    if (p.net_allow.empty() && p.net_ports != std::vector<int>{443}) throw ProfileError(o + ": [network] ports only limits an allow list");
    check_network_rules(p, o);
    if (p.gpu != GpuMode::Amdgpu && !p.gpu_select.empty())
        throw ProfileError(o + ": [gpu] select needs [gpu] mode = amdgpu (selection never turns GPU access on by itself)");
    if (p.gpu != GpuMode::Amdgpu && p.gpu_allow_host_network)
        throw ProfileError(o + ": [gpu] allow_host_network needs [gpu] mode = amdgpu");
    if (p.gpu != GpuMode::Amdgpu && p.gpu_require_compaction_off)
        throw ProfileError(o + ": [gpu] require_compaction_off needs [gpu] mode = amdgpu");
    if (p.gpu == GpuMode::Amdgpu && p.net == NetMode::Host && !p.gpu_allow_host_network)
        throw ProfileError(o + ": [gpu] mode = amdgpu does not combine with [network] mode = host (host networking exposes "
                           "host abstract sockets such as X11/D-Bus beside the GPU); use mode = pasta (with publish = PORT "
                           "for a local page), or set [gpu] allow_host_network = yes if this is a trusted-code profile");
    if (!p.net_publish_ports.empty() && p.net != NetMode::Pasta)
        throw ProfileError(o + ": [network] publish = PORT needs mode = pasta (it forwards host 127.0.0.1:PORT to sandbox 127.0.0.1:PORT only)");
    if (!p.net_expose_ports.empty() && p.net != NetMode::Pasta)
        throw ProfileError(o + ": [network] expose = PORT needs mode = pasta (bridge endpoints use private pasta loopback forwards)");
    // Pasta -T installs a namespace-side TCP forward on the same port; combining it with a host->sandbox forward on
    // that port makes the sandbox server and the bridge/publish listener collide while still advertising the port.
    for (int port : p.net_connect_ports) {
        if (std::find(p.net_publish_ports.begin(), p.net_publish_ports.end(), port) != p.net_publish_ports.end())
            throw ProfileError(o + ": [network] connect_ports = " + std::to_string(port) +
                               " conflicts with publish = " + std::to_string(port) + " (same sandbox loopback port)");
        if (std::find(p.net_expose_ports.begin(), p.net_expose_ports.end(), port) != p.net_expose_ports.end())
            throw ProfileError(o + ": [network] connect_ports = " + std::to_string(port) +
                               " conflicts with expose = " + std::to_string(port) + " (same sandbox loopback port)");
    }
    return p;
}

Profile load_profile_file(const fs::path& path) {
    const std::string text = read_file(path);
    static const std::regex ok("^[a-z0-9][a-z0-9_-]{0,31}$");
    Profile p = parse_profile(text, path.string());
    if (p.name.empty()) p.name = path.stem().string();
    if (!std::regex_match(p.name, ok))
        throw ProfileError(path.string() + ": profile name must match [a-z0-9][a-z0-9_-]{0,31}");
    // A copied profile that keeps `name = ` pointed at another profile shares that profile's home, netns and dep stamps.
    if (p.name_set && p.name != path.stem().string())
        log::warn(cat(path.string(), ": name = '", p.name, "' differs from the file name; its state lives under profile '", p.name,
                      "' (two profiles with one name share the same home and dep stamps). Rename the copy and its `name` if you "
                      "wanted separate state, or run one of them as PROFILE@INSTANCE."));
    return p;
}

std::string state_label(const Profile& p) {
    return p.instance == "default" ? p.name : cat(p.name, "@", p.instance);
}

fs::path find_profile(const std::string& n, const std::string& home) {
    if (n.find('/') != std::string::npos || (n.size() > 8 && n.substr(n.size() - 8) == ".profile")) {
        if (!fs::is_regular_file(n)) throw Error("profile not found: " + n);
        return n;
    }
    Strings cands;
    if (const char* e = std::getenv("HOLDFAST_PROFILES")) cands.push_back(cat(e, "/", n, ".profile"));
    cands.push_back(cat(home, "/.config/holdfast/profiles/", n, ".profile"));
    cands.push_back(cat("/etc/holdfast/profiles/", n, ".profile"));
    for (const auto& r : data_roots(home)) cands.push_back(cat(r, "/profile/", n, ".profile"));   // shipped/shared data dirs
    for (auto& c : cands) if (fs::is_regular_file(c)) return c;
    throw Error(cat("profile '", n, "' not found; searched:\n  ", join(cands, "\n  ")));
}


Strings profile_dirs(const std::string& home) {
    Strings dirs;
    if (const char* e = std::getenv("HOLDFAST_PROFILES")) dirs.push_back(e);
    if (!home.empty()) dirs.push_back(home + "/.config/holdfast/profiles");
    dirs.push_back("/etc/holdfast/profiles");
    for (const auto& r : data_roots(home)) dirs.push_back(r + "/profile");
    return dirs;
}

}  // namespace hf

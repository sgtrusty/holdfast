// holdfast - declarative sandbox profile (INI-style, strict: unknown keys fail)
#pragma once
#include <utility>
#include <vector>

#include "core/limits.hpp"
#include "util/common.hpp"

namespace hf {

enum class RootMode { Host, Bundle };
enum class Distro { Alpine, Debian };             // what a bundle userland is built from (musl/apk or glibc/apt)
enum class NetMode { None, Host, Pasta, Wireguard };
enum class LibsMode { Minimal, Full };
enum class TermMode { Filter, Passthrough };
enum class DisplayProtocol { X11, Wayland };       // which display protocol the sandboxed program speaks
// Host: the host's display server (explicit opt-in) | Nested: a private one (X11: Xephyr) | Auto: follow the session
// (host Wayland when one is running, else a private nested X11 server).
enum class DisplayMode { Host, Nested, Auto };
enum class CwdMode { None, Ask, Yes };
enum class AudioMode { None, Pulse, Pipewire };   // which host sound server socket the sandbox may reach
enum class CameraMode { None, V4l2 };             // whether the host's /dev/video* nodes enter the sandbox
enum class GpuMode { None, Amdgpu };               // opt-in host GPU device nodes (/dev/kfd and /dev/dri/renderD*)
enum class ScreencastMode { None, Portal };       // may programs ask your desktop's portal to share the screen (Wayland)

struct MountSpec {
    std::string src;       // may contain $VARS / globs, expanded at plan time
    std::string dst;       // empty => same as (expanded) src
    bool rw = false;
    bool optional = false; // skip silently when src is missing
};

// data/recipe/NAME.profile: one recipe, two output scopes controlled by `shared = yes|no`.
//   shared = no   [build] run runs as an ordinary run of the profile that uses it ($HOME install); `packages = ...`
//                 instead layers apk/apt packages over the userland; `tool = ...` marks $HOME dirs for the shared
//                 squashfs tool image.
//   shared = yes  [build] run runs in a clean sandbox of its own userland and publishes $ARTIFACT_DIR read-only at
//                 /artifacts/NAME for every consuming profile; `cache = yes` enables the persistent /cache build cache.
struct Recipe {
    std::string name, description;
    std::string os;                // bundle userland the recipe runs in
    NetMode net = NetMode::None;   // [network] mode: none (default) or pasta
    bool shared = false;           // [recipe] shared: read-only /artifacts/NAME vs profile-local install
    bool cache = false;            // [recipe] cache: persistent /cache for shared recipes
    Strings needs;                 // commands that must already exist in the userland
    Strings packages;              // local only: apk/apt names installed into a COPY of the userland
    Strings files;                 // shared only: regular files in data/recipe/NAME/, copied into build $HOME
    std::vector<std::pair<std::string, std::string>> assets;   // loaded by load_recipe(): file name -> exact bytes (digest)
    Strings run;                   // shell lines, run once in order
    Strings tool;                  // local home installs: $HOME-relative dirs packed into the shared squashfs image
    std::string digest;            // hash of the recipe's build inputs: changed recipes are detected, never re-run silently
    std::string os_spec;           // shared recipes: bundle_spec() of the build OS, filled by resolve_profile_data()
};

// data/display/NAME.profile: what a display IS. A sandbox profile only says `[display] use = NAME`; X11 specifics (Xephyr, its
// size and cookie, the window manager) and Wayland specifics live here, so the sandbox profile does not care which protocol it gets.

struct DisplayDef {
    std::string name, description;
    DisplayProtocol protocol = DisplayProtocol::X11;
    DisplayMode mode = DisplayMode::Nested;
    // x11 + nested only (the parser rejects them elsewhere): Wayland has no server/window-manager split and no cookie file.
    std::string size = "1280x800";
    bool xauth = true;
    std::string wm;                // shell snippet started in the sandbox before the program; X needs a separate window manager
};

struct Profile {
    // [profile]
    std::string name, description;
    // NOT profile data: chosen per run (PROFILE@NAME / --instance=NAME) and applied by apply_instance(). Every name,
    // including `default`, gets its own state under <data>/profiles/<name>/instances/.
    std::string instance = "default";
    bool name_set = false;              // NOT profile data: [profile] name was present (copied-profile warning)
    RootMode root = RootMode::Host;
    Strings command;
    std::string hostname = "holdfast";
    bool concurrent = false;       // several sandboxes of one instance may share its home (like several host processes)
    bool new_session = true;       // only used when the terminal is not proxied (see `terminal`)
    TermMode terminal = TermMode::Filter;   // pty proxy that strips dangerous escape sequences
    bool disable_userns = true;
    std::string os;                // data/os/NAME.os: bundle profiles (required) name their shared userland; host profiles may pin a lock
    std::string seccomp = "default";   // "default" (built-in filter) | "none" | path to a compiled BPF file
    CwdMode cwd = CwdMode::Ask;
    std::string cwd_dest = "/shared";

    // [bin] (host mode)
    Strings bins;                  // "name" or "name=/abs/path"

    // [fs]
    bool fs_defaults = true;
    LibsMode libs = LibsMode::Minimal;
    std::vector<MountSpec> mounts;
    Strings lib_use;               // [libs] use: data/lib/*.lib names this profile needs (libs = minimal)
    Strings lib_binds;             // NOT parsed: filled by resolve_profile_data() from lib_use + the OS lock
    Strings tmpfs;
    Strings extra_deny;

    // [home]
    std::string fake_user = "sandbox";
    Strings home_dirs;
    std::vector<MountSpec> home_binds; // src relative to real $HOME, dst relative to fake home

    // [env]
    std::vector<std::pair<std::string, std::string>> env_set;
    Strings env_pass, env_unset;

    // [network]
    NetMode net = NetMode::None;
    Strings net_allow;             // [network] allow (pasta): only these hosts; empty = any internet host
    bool net_lan = false;          // [network] lan (pasta): also reach the local network
    bool net_internet = true;      // [network] internet (pasta): no = only connect_ports on host 127.0.0.1, no internet/LAN
    std::vector<int> net_ports = {443};   // [network] ports: TCP ports open to the allowed hosts
    std::vector<int> net_connect_ports;   // [network] connect_ports (pasta): outbound TCP ports on host 127.0.0.1 (PORT[:R])
    std::vector<int> net_publish_ports;   // [network] publish (pasta): host 127.0.0.1:PORT -> sandbox 127.0.0.1:PORT
    std::vector<int> net_expose_ports;    // [network] expose (pasta): loopback ports other sandboxes may reach via --bridge
    std::string wg_conf, ns_name;
    bool net_verify = true;
    int subnet_octet = 0;          // 0 => derived from ns name

    // [display]
    std::string display_use;       // [display] use = NAME: a data/display profile; empty = no display
    bool allow_host_display = false;   // [display] allow_host: consent when that display is mode = host (it hands over your real session)
    std::optional<DisplayDef> display;   // NOT parsed: resolve_profile_data() fills it from display_use

    // [ssh]
    bool ssh_allow_key = false;    // [ssh] allow_key: this profile accepts --ssh-key=NAME
    Strings ssh_hosts;             // [ssh] hosts: the only servers a supplied key may sign in to

    // [audio] [camera] [gpu] [screencast] [clipboard] [git] [fonts]
    AudioMode audio = AudioMode::None;
    CameraMode camera = CameraMode::None;
    GpuMode gpu = GpuMode::None;
    Strings gpu_select;            // [gpu] select = default | all | INDEX... (ranked, 0 = highest)
    bool gpu_allow_host_network = false;   // [gpu] allow_host_network: explicit override for network = host + GPU
    bool gpu_require_compaction_off = false;   // [gpu] require_compaction_off: refuse to start unless the vm.compact* sysctls are 0
    ScreencastMode screencast = ScreencastMode::None;
    Strings camera_instances, gpu_instances, screencast_instances;   // `instances =`: only these get it; empty = every instance
    ResourceLimits limits;         // [limits] caps for the sandbox process tree (memory/cpus/pids cgroup, memlock rlimit)
    bool clipboard_out = false;
    bool clipboard_image = false;     // mode = image: the sandbox may also read an IMAGE (never text) from the host clipboard
    bool clipboard_sanitize = true;   // strip control chars before the text reaches the host clipboard
    std::string clipboard_path = "/tmp/clip_pipe";
    bool git_protect = true;
    // [desktop]: opt-in application-menu entry, written by premake5 (see premake5.lua) and installed by predep
    bool desktop_launcher = false;
    std::string desktop_title;        // empty = "Holdfast: <name>"
    std::string desktop_icon;         // NAME of data/icon/NAME.png (or .svg); empty = the shipped "holdfast" icon
    bool desktop_terminal = false;    // Terminal=true: the launcher opens a terminal for a profile with no window of its own
    Strings desktop_mime;             // MimeType=: also turns on `--open=%f` in Exec (the file the desktop hands over is mounted)
    bool desktop_open_dir = false;    // `open_mount = dir`: --open makes the opened directory (or the opened file's) the working tree; default: that one file only
    Strings font_families;            // [fonts] allow: substring match on font file paths
    bool font_fallback_any = false;   // [fonts] fallback = any: use every installed font when none of `allow` exists

    // [recipes] use: data/recipe recipes. A recipe with shared = no is installed into this profile's persistent
    // $HOME (bundle mode only); shared = yes publishes a read-only directory at /artifacts/NAME. Resolved by
    // resolve_profile_data() into `recipes` in use order.
    Strings recipe_use;
    std::vector<Recipe> recipes;
    fs::path internal_cache_root;            // NOT parsed: recipe build only; holdfast-generated writable cache root

    // Everything below is NOT parsed from the profile: resolve_profile_data() fills it from the profile's data/os file
    // (bundle kind) and its data/recipe recipes, so one OS setup and each recipe are declared exactly once.
    std::string bundle_id;         // = the os name; every profile naming the same os shares one userland
    Distro distro = Distro::Alpine;
    std::string alpine_version;
    std::string alpine_mirror = "https://dl-cdn.alpinelinux.org/alpine";
    std::string alpine_sha256;     // optional pin of the minirootfs tarball
    std::string debian_url;        // Debian: https URL of one exact rootfs tarball
    std::string debian_sha256;     // and its required pin
    Strings os_packages;           // installed with the userland's own package manager
};

Profile parse_profile(const std::string& text, const std::string& origin);
// [network] combinations that contradict each other. The parser checks the file; run_profile checks again after --net,
// --lan and --allow, so a flag can never silently drop a limit the profile sets.
void check_network_rules(const Profile& p, const std::string& origin);
Profile load_profile_file(const fs::path& p);
// An instance name becomes a directory and part of a netns name: [a-z0-9][a-z0-9_-]{0,31}.
bool valid_instance_name(const std::string& name);
// "claude" for instance "default", "claude@work" otherwise: what to show in logs and refresh hints.
std::string state_label(const Profile& p);
// Resolve "name" or a path to a profile file.
fs::path find_profile(const std::string& name_or_path, const std::string& home);
// Every directory profiles are looked up in, in search order (first match wins): what `list` and `desktop` walk.
Strings profile_dirs(const std::string& home);

}  // namespace hf

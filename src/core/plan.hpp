// holdfast - turns (Profile + runtime Context) into a bwrap argument vector
#pragma once
#include "core/argbuilder.hpp"
#include "core/paths.hpp"
#include "core/profile.hpp"
#include "protocol/display/display.hpp"

namespace hf {

struct PlanCtx {
    User user;
    Paths paths;
    const Policy* policy = nullptr;
    fs::path session;                 // per-run private dir (0700)
    fs::path cwd;                     // resolved working tree
    bool mount_cwd = false;
    std::optional<hf::display::Setup> display;   // what the display backend gives the sandbox (X11, Wayland, ...); none = no display
    std::vector<fs::path> cameras;    // device nodes offered to a `camera = v4l2` profile (see find_cameras)
    std::vector<fs::path> gpu_devices;   // device nodes offered to a `gpu = amdgpu` profile (see find_amd_gpu_devices)
    fs::path portal_bus;              // the filtered session bus of `screencast = portal`; empty = none
    Strings command_override;
    std::vector<fs::path> open_files;  // --open (single-file mode): bound read-write at their own path, canonical, checked again here
    Strings open_args;                // ... and appended to the command, in the order given
    bool expand_command = true;       // expand $VAR/~/ in the command words; false for profile-author shell (dep `run` lines)
    bool userns_disable_supported = false;
    bool network = false;             // sandbox shares a (possibly netns-restricted) network
    bool pty_proxy = false;           // the terminal is proxied through a pty: bwrap must NOT also setsid (--new-session)
    bool pasta = false;               // that network is a pasta namespace (own resolv.conf, uid mapping)
    bool net_filtered = false;        // pasta with an allow list: no DNS, allowed names are pinned in /etc/hosts
    std::string pinned_hosts;         // the lines added to /etc/hosts then
    fs::path ssh_agent;               // --ssh-key: socket of the private agent; empty = none
    fs::path ssh_known_hosts;         // with it: the trusted host keys, mounted as the system known_hosts
    fs::path tool_mnt;                // named instance: host-side mount of the shared tool squashfs; empty = none
    Strings tool_dirs;                // with it: the $HOME-relative dirs ro-bound from the image (e.g. .local/bin)
    bool dry = false;                 // print/check: build the argv but create no directories (a dry run must change nothing)
};

struct Plan {
    ArgBuilder b;
    fs::path seccomp;                 // optional BPF file for the launcher
};

Plan build_plan(const Profile& p, const PlanCtx& c);

// The usr-merge symlinks (/lib, /lib64) every ELF's loader path goes through, and with `whole` also the host's
// /usr/lib, /usr/lib64 (and real /lib dirs) read-only. Shared by `libs = full` profiles and the bundle bootstrap sandbox.
void bind_host_library_dirs(ArgBuilder& b, bool whole);

// The V4L2 device nodes under `dev` (videoN character devices of the video4linux major); anything else is ignored.
std::vector<fs::path> find_cameras(const fs::path& dev = "/dev");

// Every `.git` (directory OR file, as in worktrees/submodules) below root.
// Does not descend into matches.
std::vector<fs::path> find_git_entries(const fs::path& root, size_t cap = 100000);

// DejaVu/Liberation-style font subsetting: returns matching font files.
Strings match_font_files(const fs::path& fonts_root, const Strings& families, size_t cap = 600);


}  // namespace hf

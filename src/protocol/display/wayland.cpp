#include "protocol/display/wayland.hpp"

#include <sys/stat.h>

#include <regex>

#include "util/log.hpp"

namespace hf::display {

namespace {

class WaylandHost final : public Backend {
public:
    WaylandHost(const Profile& p, const User& u, bool dry) {
        // WAYLAND_DISPLAY is a socket name inside $XDG_RUNTIME_DIR, or an absolute path.
        std::string name = "wayland-0";
        if (const char* w = std::getenv("WAYLAND_DISPLAY"); w && *w) name = w;
        fs::path host;
        if (name.find('/') != std::string::npos) {
            host = name;
            name = host.filename().string();
        } else {
            const char* xr = std::getenv("XDG_RUNTIME_DIR");
            host = fs::path(xr && *xr ? std::string(xr) : u.runtime_dir.string()) / name;
        }
        static const std::regex name_ok("^[A-Za-z0-9._-]{1,64}$");       // becomes a path component and an environment value
        if (!std::regex_match(name, name_ok)) throw Error("unusable WAYLAND_DISPLAY: " + name);
        if (!dry) {
            struct stat st{};
            if (stat(host.c_str(), &st) != 0 || !S_ISSOCK(st.st_mode))
                throw Error(cat("no Wayland socket at ", host.string(), "; is a Wayland session running? (WAYLAND_DISPLAY=", name, ")"));
        }
        setup_.backend = "wayland-host";
        // rw: connecting to a socket needs write access to its node; there is no file content to protect
        setup_.binds.push_back({host, fs::path("/run/user") / std::to_string(u.uid) / name, true});
        // A Wayland client compiles the keymap itself via libxkbcommon (it reads XKB_CONFIG_ROOT); X11 clients ask their server
        // instead, which is why the X11 branch worked without these. Host-mode browsers (librewolf-ivpn) link the HOST's
        // libxkbcommon, whose root is the host's /usr/share/X11/xkb — a path `libs = full` never binds (only /lib, /usr/lib),
        // so without these binds the keymap compile fails and the browser aborts. Bundle userlands already ship the data
        // (libxkbcommon depends on it) and their /usr is read-only, so bwrap cannot even create a missing mount point there:
        // host binds are for host userlands only. Note: "X11" in the paths is just where XKB data has always lived
        // (the format predates Wayland); the files are keyboard layouts, not X11-specific.
        for (const auto& d : xkb_data_dirs(p.root)) setup_.binds.push_back({fs::path(d), d, false});
        setup_.env.emplace_back("WAYLAND_DISPLAY", name);               // XDG_RUNTIME_DIR inside is already /run/user/<uid>
        // Electron (38+) and WebRTC screen capture choose Wayland from this, not from WAYLAND_DISPLAY.
        setup_.env.emplace_back("XDG_SESSION_TYPE", "wayland");
        // Firefox-family browsers (waterfox, librewolf) only use Wayland natively when asked; otherwise they go through
        // XWayland, where image clipboard transfers are unreliable. Other toolkits ignore this variable.
        setup_.env.emplace_back("MOZ_ENABLE_WAYLAND", "1");
        log::warn("host Wayland session shared with the sandbox: your compositor may offer it privileged extensions (screen capture, "
                  "virtual input); holdfast does not restrict that yet");
    }
    const Setup& setup() const override { return setup_; }

private:
    Setup setup_;
};

}  // namespace

void validate_wayland(const Profile& p) {
    (void)p;                                            // host only; a private compositor (cage/weston) would be a new `server =` value
}

Strings xkb_data_dirs(RootMode userland, const fs::path& root) {
    Strings out;
    if (userland != RootMode::Host) return out;
    // /usr/share/X11/xkb is the traditional location; newer xkeyboard-config installs to /usr/share/xkeyboard-config-2
    // (often with the X11 path as a symlink), and /etc/xkb holds local overrides. Bind what is actually there.
    for (const char* d : {"usr/share/X11/xkb", "usr/share/xkeyboard-config-2", "etc/xkb"}) {
        std::error_code ec;
        if (fs::is_directory(root / d, ec)) out.emplace_back("/" + std::string(d));
    }
    return out;
}

std::unique_ptr<Backend> open_wayland(const Profile& p, const User& u, bool dry) {
    return std::make_unique<WaylandHost>(p, u, dry);
}

}  // namespace hf::display

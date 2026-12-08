// holdfast - screen sharing through your desktop's portal (Wayland)
//
// A Wayland client cannot see the screen. It asks xdg-desktop-portal over the D-Bus SESSION bus, the portal asks you,
// and hands back a PipeWire connection limited to what you picked. The session bus itself must never enter the sandbox
// (your service manager alone would start any program on the host), so xdg-dbus-proxy sits in between and passes the
// portal's ScreenCast calls and nothing else.
#pragma once
#include <sys/types.h>

#include "util/sys.hpp"

namespace hf::portal {

// The bus to proxy: DBUS_SESSION_BUS_ADDRESS, else $XDG_RUNTIME_DIR/bus. Throws Error when there is neither.
std::string session_bus_address(const User& u);

// The complete xdg-dbus-proxy command line. This is the whole security boundary: change it with care.
Strings proxy_argv(const std::string& address, const fs::path& socket, int ready_fd);

// A running proxy listening on `socket`. Stopped by the destructor; it also exits by itself if holdfast dies.
class ScreenCastProxy {
public:
    ScreenCastProxy(const User& u, const fs::path& socket);
    ~ScreenCastProxy() { stop(); }
    ScreenCastProxy(const ScreenCastProxy&) = delete;
    ScreenCastProxy& operator=(const ScreenCastProxy&) = delete;

private:
    void stop();
    pid_t pid_ = -1;
    int fd_ = -1;   // our end of the --fd pipe: closing it tells the proxy to exit
};

}  // namespace hf::portal

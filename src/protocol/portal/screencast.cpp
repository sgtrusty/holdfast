#include "protocol/portal/screencast.hpp"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <thread>

namespace hf::portal {

std::string session_bus_address(const User& u) {
    std::string address;
    if (const char* a = std::getenv("DBUS_SESSION_BUS_ADDRESS"); a && *a) {
        address = a;
    } else {
        const fs::path sock = u.runtime_dir / "bus";
        std::error_code ec;
        if (!fs::exists(sock, ec))
            throw Error(cat("[screencast] mode = portal needs your D-Bus session bus, but DBUS_SESSION_BUS_ADDRESS is unset and ",
                            sock.string(), " does not exist: start your session with dbus-run-session, or set [screencast] mode = none"));
        address = "unix:path=" + sock.string();
    }
    // It becomes an argument of the proxy: anything shaped like an option (--talk=...) would rewrite the filter.
    if (address[0] == '-' || address.find(':') == std::string::npos)
        throw Error("unusable DBUS_SESSION_BUS_ADDRESS: " + address);
    return address;
}

Strings proxy_argv(const std::string& address, const fs::path& socket, int ready_fd) {
    const std::string name = "org.freedesktop.portal.Desktop=";
    const std::string root = "/org/freedesktop/portal/desktop";
    // --filter is what makes the rules apply: without it the proxy forwards everything.
    Strings v = {"xdg-dbus-proxy", cat("--fd=", ready_fd), address, socket.string(), "--filter"};
    for (const std::string& rule : {"org.freedesktop.portal.ScreenCast.*@" + root,
                                    "org.freedesktop.DBus.Properties.Get@" + root,
                                    "org.freedesktop.DBus.Properties.GetAll@" + root,
                                    "org.freedesktop.portal.Request.Close@" + root + "/request/*",
                                    "org.freedesktop.portal.Session.Close@" + root + "/session/*"})
        v.push_back("--call=" + name + rule);
    for (const std::string& rule : {"org.freedesktop.portal.Request.Response@" + root + "/request/*",
                                    "org.freedesktop.portal.Session.Closed@" + root + "/session/*"})
        v.push_back("--broadcast=" + name + rule);
    return v;
}

ScreenCastProxy::ScreenCastProxy(const User& u, const fs::path& socket) {
    if (!which("xdg-dbus-proxy"))
        throw Error("[screencast] mode = portal needs xdg-dbus-proxy on your host (package xdg-dbus-proxy): install it, "
                    "or set [screencast] mode = none");
    const std::string address = session_bus_address(u);
    int ends[2];
    if (::pipe(ends) != 0) throw Error(cat("pipe: ", std::strerror(errno)));
    ::fcntl(ends[0], F_SETFD, FD_CLOEXEC);          // bwrap must not inherit our end, or the proxy would outlive us
    fd_ = ends[0];
    try {
        pid_ = spawn(as_user(u, proxy_argv(address, socket, ends[1])), true);
    } catch (...) {
        ::close(ends[1]);
        stop();
        throw;
    }
    ::close(ends[1]);
    pollfd pf{fd_, POLLIN, 0};
    int n = 0;
    do n = ::poll(&pf, 1, 5000); while (n < 0 && errno == EINTR);
    char byte = 0;
    if (n <= 0 || ::read(fd_, &byte, 1) != 1) {     // EOF: it exited before it was listening
        stop();
        throw Error("xdg-dbus-proxy did not start: check that it runs on your host, or set [screencast] mode = none");
    }
}

void ScreenCastProxy::stop() {
    if (fd_ >= 0) { ::close(fd_); fd_ = -1; }
    if (pid_ <= 0) return;
    for (int i = 0; i < 20 && child_alive(pid_); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    if (child_alive(pid_)) ::kill(pid_, SIGKILL);
    wait_child(pid_);
    pid_ = -1;
}

}  // namespace hf::portal

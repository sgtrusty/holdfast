#include "ui/clipboard.hpp"

#include <sys/inotify.h>
#include <poll.h>
#include <unistd.h>

#include "util/log.hpp"

namespace hf {

std::string sanitize_clipboard(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        const auto c = static_cast<unsigned char>(s[i]);
        const auto at = [&](size_t k) { return i + k < s.size() ? static_cast<unsigned char>(s[i + k]) : 0u; };
        if (c < 0x20 && c != '\n' && c != '\t') continue;
        if (c == 0x7f) continue;
        if (c == 0xC2 && at(1) >= 0x80 && at(1) <= 0x9F) { ++i; continue; }
        if (c == 0xE2 && at(1) == 0x80 && at(2) >= 0xAA && at(2) <= 0xAE) { i += 2; continue; }
        if (c == 0xE2 && at(1) == 0x81 && at(2) >= 0xA6 && at(2) <= 0xA9) { i += 2; continue; }
        out.push_back(static_cast<char>(c));
    }
    const size_t last = out.find_last_not_of(" \t\n");
    const size_t tail = last == std::string::npos ? 0 : last + 1;
    if (const size_t nl = out.find('\n', tail); nl != std::string::npos) out.erase(tail);
    return out;
}

std::string CopyLimiter::take(Clock::time_point now) {
    if (pending_.empty() || (last_ && now - *last_ < kInterval)) return {};
    last_ = now;
    return drain();
}

Strings copy_argv(bool wayland) {
    if (wayland) return {"wl-copy", "--type", "text/plain;charset=utf-8"};
    return {"xclip", "-selection", "clipboard"};
}

namespace {

void copy_to_host(const User& u, const std::string& text) {
    const bool wl = std::getenv("WAYLAND_DISPLAY") != nullptr && which("wl-copy");
    if (!wl && !which("xclip")) { log::warn("clipboard: neither wl-copy nor xclip found; copy dropped"); return; }
    RunOpts o;
    o.argv = as_user(u, copy_argv(wl));
    o.stdin_data = text;
    o.quiet = true;
    try { run(o); } catch (const std::exception& e) { log::warn(std::string("clipboard: copy failed: ") + e.what()); }
}

}  // namespace

ClipboardBridge::ClipboardBridge(const User& u, fs::path file, bool sanitize)
    : user_(u), file_(std::move(file)), sanitize_(sanitize) {
    th_ = std::thread([this] { loop(); });
}
ClipboardBridge::~ClipboardBridge() { stop_ = true; if (th_.joinable()) th_.join(); }

void ClipboardBridge::offer(const std::string& raw) {
    std::string text = sanitize_ ? sanitize_clipboard(raw) : raw;
    if (text.empty()) return;
    const std::lock_guard<std::mutex> lock(mu_);
    limiter_.offer(std::move(text));
}

void ClipboardBridge::loop() {
    // Without the file watch the loop still runs: OSC 52 copies arrive through offer().
    const int ifd = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
    if (ifd < 0 || inotify_add_watch(ifd, file_.c_str(), IN_CLOSE_WRITE) < 0)
        log::warn("clipboard bridge: cannot watch " + file_.string() + "; copies written to that file will be dropped");
    while (!stop_) {
        pollfd pf{ifd, POLLIN, 0};                       // a negative fd is ignored: then this is just the 200 ms tick
        if (poll(&pf, 1, 200) > 0) {
            char buf[4096];
            while (read(ifd, buf, sizeof buf) > 0) {}
            try {
                const std::string text = read_file(file_, 1u << 20);
                if (!text.empty()) {
                    if (truncate(file_.c_str(), 0) != 0) {}
                    offer(text);
                }
            } catch (...) {}
        }
        std::string due;
        {
            const std::lock_guard<std::mutex> lock(mu_);
            due = limiter_.take(CopyLimiter::Clock::now());
        }
        if (!due.empty()) copy_to_host(user_, due);      // outside the lock: a slow wl-copy must not stall the terminal
    }
    std::string rest;                                    // copied just before the program exited
    {
        const std::lock_guard<std::mutex> lock(mu_);
        rest = limiter_.drain();
    }
    if (!rest.empty()) copy_to_host(user_, rest);
    if (ifd >= 0) close(ifd);
}

}  // namespace hf

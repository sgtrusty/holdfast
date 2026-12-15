#include "ui/clipboard.hpp"

#include <sys/inotify.h>
#include <algorithm>
#include <cctype>
#include <cstdlib>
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

Strings paste_argv(bool wayland) {
    if (wayland) return {"wl-paste", "--no-newline", "--type", "image/png"};
    return {"xclip", "-selection", "clipboard", "-t", "image/png", "-o"};
}

bool is_png(const std::string& s) {
    static const char sig[] = "\x89PNG\r\n\x1a\n";
    return s.size() > sizeof sig && s.compare(0, 8, sig, 8) == 0;
}

std::string clip_shim(const std::string& tool, const std::string& dir, const std::string& copy_file) {
    // Single-quoted by the caller's contract: both strings are holdfast-built absolute paths without quotes.
    std::string s = "#!/bin/sh\n# holdfast clipboard stand-in (clipboard = image): offers image/png only, never text.\n";
    s += "D='" + dir + "'\nCOPY='" + copy_file + "'\n";
    s += R"SH(fetch() {   # ask the host for the clipboard image; 0 = $D/img/img.png is ready
  n="$$-$(date +%s)"
  printf '%s' "$n" > "$D/req" 2>/dev/null || return 1
  i=0
  while [ "$i" -lt 100 ]; do
    case "$(cat "$D/img/status" 2>/dev/null)" in
      "$n ok") return 0 ;;
      "$n none") return 1 ;;
    esac
    sleep 0.1 2>/dev/null || sleep 1
    i=$((i + 1))
  done
  return 1
}
refuse() { echo "holdfast: only image/png can be pasted from the host clipboard" >&2; exit 1; }
copy() { [ -w "$COPY" ] || { echo "holdfast: clipboard copy is not enabled" >&2; exit 1; }; cat > "$COPY"; exit $?; }
serve() {   # $1 = the requested target
  case "$1" in
    TARGETS) fetch && echo image/png; exit $? ;;
    image/png) fetch && cat "$D/img/img.png"; exit $? ;;
    *) refuse ;;
  esac
}
)SH";
    if (tool == "wl-copy") {
        s += "for a in \"$@\"; do case \"$a\" in -c|--clear) exit 0;; esac; done\ncopy\n";
    } else if (tool == "wl-paste") {
        s += R"SH(want=""; list=0
while [ $# -gt 0 ]; do
  case "$1" in
    -l|--list-types) list=1 ;;
    -t|--type) shift; want="$1" ;;
    --type=*) want="${1#--type=}" ;;
    -p|--primary|-w|--watch) refuse ;;
  esac
  shift
done
[ "$list" = 1 ] && serve TARGETS
serve "$want"
)SH";
    } else {   // xclip
        s += R"SH(out=0; tgt=""
while [ $# -gt 0 ]; do
  case "$1" in
    -o|-out) out=1 ;;
    -t|-target) shift; tgt="$1" ;;
    -selection|-sel|-display|-d|-loops|-l) shift ;;
  esac
  shift
done
[ "$out" = 1 ] || copy
serve "$tgt"
)SH";
    }
    return s;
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

ClipboardBridge::ClipboardBridge(const User& u, fs::path file, bool sanitize, std::optional<ImageServe> img)
    : img_(std::move(img)), user_(u), file_(std::move(file)), sanitize_(sanitize) {
    th_ = std::thread([this] { loop(); });
}
ClipboardBridge::~ClipboardBridge() { stop_ = true; if (th_.joinable()) th_.join(); }

void ClipboardBridge::offer(const std::string& raw) {
    std::string text = sanitize_ ? sanitize_clipboard(raw) : raw;
    if (text.empty()) return;
    const std::lock_guard<std::mutex> lock(mu_);
    limiter_.offer(std::move(text));
}

void ClipboardBridge::serve_image() {
    std::error_code ec;
    if (fs::file_size(img_->req, ec) == 0 || ec) return;
    std::string id;
    try { id = read_file(img_->req, 256); } catch (...) { id.clear(); }
    if (truncate(img_->req.c_str(), 0) != 0) {}
    const auto bad = [](unsigned char c) { return !(std::isalnum(c) || c == '.' || c == '-' || c == '_'); };
    if (id.empty() || id.size() > 64 || std::any_of(id.begin(), id.end(), bad)) return;   // never echo sandbox-chosen text

    // A burst of requests (a TUI probes the types, then reads) costs one host fetch.
    const auto now = std::chrono::steady_clock::now();
    if (!img_at_ || now - *img_at_ >= std::chrono::seconds(1)) {
        img_at_ = now;
        img_ok_ = false;
        const bool wl = std::getenv("WAYLAND_DISPLAY") != nullptr && which("wl-paste");
        if (!wl && !which("xclip")) {
            log::warn("clipboard=image: neither wl-paste nor xclip found; the sandbox sees no image");
        } else {
            RunOpts o;
            o.argv = as_user(user_, paste_argv(wl));
            o.capture = true;
            o.quiet = true;
            try {
                const RunResult r = run(o);
                if (r.ok() && r.out.size() <= kMaxClipImage && is_png(r.out)) {
                    write_file(img_->out / "img.tmp", r.out, 0600);
                    fs::rename(img_->out / "img.tmp", img_->out / "img.png", ec);
                    img_ok_ = !ec;
                }
            } catch (const std::exception& e) { log::warn(std::string("clipboard: image read failed: ") + e.what()); }
        }
        if (!img_ok_) fs::remove(img_->out / "img.png", ec);
    }
    try {
        write_file(img_->out / "status.tmp", id + (img_ok_ ? " ok\n" : " none\n"), 0600);
        fs::rename(img_->out / "status.tmp", img_->out / "status", ec);   // last: the sandbox waits for it
    } catch (const std::exception& e) { log::warn(std::string("clipboard: image answer failed: ") + e.what()); }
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
        if (img_) serve_image();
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

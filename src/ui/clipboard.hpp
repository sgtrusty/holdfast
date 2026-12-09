// holdfast - the one-way clipboard bridge (sandbox -> host); independent of the display protocol
#pragma once
#include <atomic>
#include <chrono>
#include <mutex>
#include <optional>
#include <thread>

#include "util/sys.hpp"

namespace hf {

// Removes what makes pasted text dangerous in a terminal: C0 controls except \n and \t (ESC, CR, ...),
// DEL, C1 controls (UTF-8 U+0080..U+009F) and bidi overrides/isolates (U+202A..202E, U+2066..2069).
// Trailing line breaks go too (with any blanks around them), so a pasted one-line command waits for your Enter.
std::string sanitize_clipboard(const std::string& s);

// At most one host copy per interval; what arrives in between replaces the waiting text (the latest wins).
class CopyLimiter {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr std::chrono::seconds kInterval{1};
    void offer(std::string text) { pending_ = std::move(text); }
    std::string take(Clock::time_point now);   // the waiting text if a copy is due, else empty
    std::string drain() { std::string t; t.swap(pending_); return t; }   // at shutdown: whatever still waits

private:
    std::string pending_;
    std::optional<Clock::time_point> last_;
};

// The wl-copy or xclip command line. wl-copy is told the type: left alone it guesses one from the bytes, which would
// let the sandbox choose how other programs interpret what you paste.
Strings copy_argv(bool wayland);

// A PNG is the only thing `clipboard = image` hands to the sandbox: the signature is checked, so a clipboard holding
// anything else is reported as "no image".
bool is_png(const std::string& s);
constexpr size_t kMaxClipImage = 16u << 20;

// The host command that prints the clipboard's image/png (the type is always named, never guessed).
Strings paste_argv(bool wayland);

// The sandbox-side stand-ins for `wl-paste`, `xclip` and `wl-copy` (POSIX sh). `dir` is where holdfast mounts the
// request file and the answer directory inside the sandbox, `copy_file` the text file of the one-way bridge. They only
// ever offer image/png; every other target is refused, so text on the host clipboard stays unreadable.
std::string clip_shim(const std::string& tool, const std::string& dir, const std::string& copy_file);

// Host -> sandbox image path. The sandbox writes a request id to `req` (a file bound read-write); the bridge answers
// by writing `out/img.png` and `out/status` ("ID ok" or "ID none"). `out` is bound READ-ONLY into the sandbox, so the
// sandbox cannot plant a symlink for the host to write through.
struct ImageServe {
    fs::path req;
    fs::path out;
};

// The sandbox writes text to a bound file (or prints OSC 52, see offer()); a thread copies it to the host clipboard.
// With `img` it also answers image requests (see ImageServe); text can never be read.
class ClipboardBridge {
public:
    ClipboardBridge(const User& u, fs::path file, bool sanitize, std::optional<ImageServe> img = std::nullopt);
    ~ClipboardBridge();
    void offer(const std::string& raw);   // thread-safe; sanitised and rate limited like the file

private:
    void loop();
    void serve_image();
    std::optional<ImageServe> img_;
    std::optional<std::chrono::steady_clock::time_point> img_at_;   // last host fetch: a burst of requests reuses it
    bool img_ok_ = false;
    User user_;
    fs::path file_;
    bool sanitize_;
    std::mutex mu_;
    CopyLimiter limiter_;                 // guarded by mu_
    std::atomic<bool> stop_{false};
    std::thread th_;
};

}  // namespace hf

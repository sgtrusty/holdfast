#include "core/desktop.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <regex>
#include <set>

#include <unistd.h>

#include "core/datadefs.hpp"
#include "util/log.hpp"
#include "util/sys.hpp"

namespace hf {
namespace {

// First line of every file we write: it is how install/remove know a file is ours and never touch anyone else's.
const char* kMarker = "# Written by `holdfast desktop`; do not edit (set [desktop] in the profile, then run it again).";
const char* kPrefix = "holdfast-";

bool has_control(const std::string& s) {
    return std::any_of(s.begin(), s.end(), [](unsigned char c) { return c < 0x20 || c == 0x7f; });
}

bool is_ours(const fs::path& f) {
    std::ifstream in(f);
    std::string first;
    return std::getline(in, first) && first == kMarker;
}

struct Entry { std::string name, title; fs::path file; std::string text; };

fs::path self_exe() {
    std::error_code ec;
    const fs::path exe = fs::read_symlink("/proc/self/exe", ec);
    if (ec) throw Error("cannot find the holdfast binary (/proc/self/exe): " + ec.message());
    return exe;
}

// data/icon/NAME.png or .svg under the first data root that has it. Absolute, so the entry needs no icon theme install.
// A missing file is an error (the entry is skipped with the reason), not a silently iconless launcher.
std::string find_icon(const std::string& home, const std::string& name) {
    for (const auto& root : data_roots(home))
        for (const char* ext : {".png", ".svg"}) {
            const fs::path f = fs::path(root) / "icon" / (name + ext);
            std::error_code ec;
            if (fs::is_regular_file(f, ec)) return fs::weakly_canonical(f, ec).string();
        }
    throw Error("icon '" + name + "' not found: add data/icon/" + name + ".png (or .svg)");
}

// Every opted-in profile, first match wins like `list` (a user copy hides a shipped one). A broken profile file is a
// warning, not a stop: one typo must not keep the rest of the menu from updating.
std::vector<Entry> collect(const std::string& home, const fs::path& dir, const std::string& exe) {
    std::vector<Entry> out;
    std::set<std::string> seen;
    for (const auto& d : profile_dirs(home)) {
        std::error_code ec;
        if (!fs::is_directory(d, ec)) continue;
        std::vector<fs::path> files;
        for (auto& e : fs::directory_iterator(d, ec)) if (e.path().extension() == ".profile") files.push_back(e.path());
        std::sort(files.begin(), files.end());
        for (const auto& f : files) {
            if (!seen.insert(f.stem().string()).second) continue;
            try {
                const Profile p = load_profile_file(f);
                if (!p.desktop_launcher) continue;
                out.push_back({p.name, p.desktop_title.empty() ? "Holdfast: " + p.name : p.desktop_title,
                               dir / (kPrefix + p.name + ".desktop"), render_desktop(p, exe, find_icon(home, p.desktop_icon.empty() ? "holdfast" : p.desktop_icon))});
            } catch (const Error& ex) {
                log::warn(cat(f.string(), ": skipped: ", ex.what()));
            }
        }
    }
    return out;
}

Strings our_files(const fs::path& dir) {
    Strings r;
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return r;
    for (auto& e : fs::directory_iterator(dir, ec)) {
        const std::string n = e.path().filename().string();
        if (n.rfind(kPrefix, 0) == 0 && e.path().extension() == ".desktop" && e.is_regular_file() && is_ours(e.path()))
            r.push_back(e.path().string());
    }
    std::sort(r.begin(), r.end());
    return r;
}

}  // namespace

std::string render_desktop(const Profile& p, const std::string& exe, const std::string& icon) {
    if (!p.desktop_launcher) throw Error("profile '" + p.name + "' has no [desktop] launcher = yes");
    static const std::regex name_ok("^[a-z0-9][a-z0-9_-]{0,31}$");
    if (!std::regex_match(p.name, name_ok)) throw Error("profile name '" + p.name + "' cannot be used in a launcher");
    // Exec= has its own quoting rules; a plain path needs none and anything else is refused rather than escaped.
    static const std::regex exe_ok("^/[A-Za-z0-9/._+-]+$");
    if (!std::regex_match(exe, exe_ok))
        throw Error("the holdfast binary path '" + exe + "' has characters a launcher cannot carry; install it under a plain path such as /opt/holdfast/bin");
    const std::string title = p.desktop_title.empty() ? "Holdfast: " + p.name : p.desktop_title;
    if (title.size() > 64 || has_control(title)) throw Error("bad [desktop] title in profile '" + p.name + "'");
    // Icon= is a plain path too: same rule as Exec=, so an odd file name cannot add a key or a field code.
    static const std::regex icon_path_ok("^/[A-Za-z0-9/._+-]+$");
    if (!icon.empty() && !std::regex_match(icon, icon_path_ok))
        throw Error("the icon path '" + icon + "' has characters a launcher cannot carry");
    std::string mime;
    for (const auto& m : p.desktop_mime) mime += m + ";";
    // --no-cwd: a launcher starts in $HOME, which is never offered as a working tree (it would fail the policy check).
    // %f is the file or directory the desktop picked (see --open). With none it expands to
    // nothing and `--open=` is ignored, so a click on the menu entry still just starts the profile.
    return cat(kMarker, "\n[Desktop Entry]\nType=Application\nName=", title, "\nComment=", p.name,
               " inside a holdfast sandbox\nExec=", exe, " run ", p.name, " --no-cwd", mime.empty() ? "" : " --open=%f",
               mime.empty() ? "" : "\nMimeType=" + mime, (icon.empty() ? "" : "\nIcon=" + icon), "\nTerminal=", p.desktop_terminal ? "true" : "false", "\nCategories=Utility;\n");
}

fs::path desktop_dir(const std::string& home) {
    if (const char* x = std::getenv("XDG_DATA_HOME"); x && x[0] == '/' && geteuid() != 0) return fs::path(x) / "applications";
    return fs::path(home) / ".local/share/applications";
}

int cmd_desktop(const Strings& args) {
    if (args.size() > 1 || (args.size() == 1 && args[0] != "install" && args[0] != "remove"))
        throw Error("usage: holdfast desktop [install|remove]");
    const std::string mode = args.empty() ? "" : args[0];
    const User u = resolve_user();
    const fs::path dir = desktop_dir(u.home.string());
    const std::string exe = self_exe().string();

    if (mode == "remove") {
        for (const auto& f : our_files(dir)) { fs::remove(f); log::info("removed " + f); }
        return 0;
    }
    const std::vector<Entry> entries = collect(u.home.string(), dir, exe);
    if (mode.empty()) {
        for (const auto& e : entries) std::printf("%s\t%s\t%s\n", e.name.c_str(), e.title.c_str(), e.file.c_str());
        return 0;
    }
    make_private_dir(dir);
    std::set<std::string> keep;
    for (const auto& e : entries) {
        write_file(e.file, e.text, 0644);
        keep.insert(e.file.string());
        log::info("wrote " + e.file.string());
    }
    for (const auto& f : our_files(dir))
        if (!keep.count(f)) { fs::remove(f); log::info("removed " + f + " (profile no longer opts in)"); }
    if (entries.empty()) log::info("no profile has `[desktop] launcher = yes`; nothing installed");
    return 0;
}

}  // namespace hf

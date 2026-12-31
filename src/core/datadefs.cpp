#include "core/datadefs.hpp"

#include <algorithm>
#include <functional>
#include <regex>
#include <set>

#include "core/bundle.hpp"
#include "core/ini.hpp"
#include "util/log.hpp"
#include "util/sys.hpp"

#ifndef HOLDFAST_SHARE_DIR
#define HOLDFAST_SHARE_DIR "/opt/holdfast"
#endif

namespace hf {

namespace {

[[noreturn]] void bad(const IniLine& l, const std::string& o, const std::string& why) {
    throw ProfileError(cat(o, ":", l.no, ": [", l.section, "] ", l.key, ": ", why));
}

void words(Strings& dst, const std::string& v) { for (auto& w : split_ws(v)) dst.push_back(w); }

bool recipe_bool(const IniLine& l, const std::string& origin, const std::string& v) {
    const std::string x = lower(v);
    if (x == "yes" || x == "true" || x == "1" || x == "on") return true;
    if (x == "no" || x == "false" || x == "0" || x == "off") return false;
    bad(l, origin, "expected yes|no");
}

std::string recipe_digest(const Recipe& r) {
    const std::string net = r.net == NetMode::Pasta ? "pasta" : "none";
    // Keep the stamp formulas stable for existing recipes: a local recipe hashes like the old dep recipe, a shared
    // recipe hashes like the old artifact recipe. cache is a build-environment convenience, not output identity.
    std::string s = r.shared
        ? cat("artifact-v1|", r.os, "|", net, "|", join(r.needs, " "), "|", join(r.run, "\n"))
        : cat(r.os, "|", net, "|", join(r.packages, " "), "|", join(r.needs, " "), "|", join(r.run, "\n"));
    // Append only when [build] files is non-empty, so recipes without assets keep their old digest.
    for (size_t i = 0; i < r.files.size(); ++i) {
        const std::string content = i < r.assets.size() ? r.assets[i].second : std::string();
        s += cat("|file:", r.files[i], ":", sha256_str(content));
    }
    return sha256_str(s);
}

}  // namespace

bool valid_data_name(const std::string& n) {
    static const std::regex ok("^[a-z0-9][a-z0-9._-]{0,63}$");
    return std::regex_match(n, ok);
}

bool is_exact_alpine_release(const std::string& v, std::string* branch) {
    static const std::regex re(R"(v?([0-9]+\.[0-9]+)\.[0-9]+)");
    std::smatch m;
    if (!std::regex_match(v, m, re)) return false;
    if (branch) *branch = "v" + m[1].str();
    return true;
}

Strings data_roots(const std::string& home) {
    Strings r;
    if (const char* e = std::getenv("HOLDFAST_DATA"); e && *e) r.push_back(e);
    if (const char* e = std::getenv("HOLDFAST_SHARE"); e && *e) r.push_back(std::string(e) + "/data");
    if (!home.empty()) r.push_back(home + "/.config/holdfast/data");
    r.push_back("/etc/holdfast/data");
    // The data that ships with holdfast sits next to the binary: <prefix>/bin/holdfast -> <prefix>/data. That is
    // /opt/holdfast after `predep install`, and the checkout itself when you run ./bin/holdfast from a clone. The path
    // comes from /proc/self/exe, so a symlink on PATH (e.g. /usr/local/bin/holdfast) still finds it.
    std::error_code ec;
    const fs::path exe = fs::read_symlink("/proc/self/exe", ec);
    if (!ec) {
        const fs::path shipped = exe.parent_path().parent_path() / "data";
        if (fs::is_directory(shipped, ec)) r.push_back(shipped.string());
    }
    const std::string installed = std::string(HOLDFAST_SHARE_DIR) + "/data";
    if (std::find(r.begin(), r.end(), installed) == r.end()) r.push_back(installed);
    return r;
}

LibDef parse_lib(const std::string& text, const std::string& origin, const std::string& name) {
    LibDef d;
    d.name = name;
    for (const IniLine& l : parse_ini(text, origin)) {
        if (l.section != "lib") throw ProfileError(cat(origin, ":", l.no, ": unknown section [", l.section, "]"));
        if (l.key == "name") {
            if (l.value != name) bad(l, origin, "must match the file name (" + name + ")");
        } else if (l.key == "description") {
            d.description = l.value;
        } else if (l.key == "commands") {
            Strings v; words(v, l.value);
            for (auto& c : v) if (c.find('/') != std::string::npos) bad(l, origin, "command names have no '/': " + c);
            d.commands.insert(d.commands.end(), v.begin(), v.end());
        } else if (l.key == "sonames") {
            Strings v; words(v, l.value);
            for (auto& c : v) if (c.find('/') != std::string::npos) bad(l, origin, "sonames have no '/': " + c);
            d.sonames.insert(d.sonames.end(), v.begin(), v.end());
        } else if (l.key == "paths") {
            Strings v; words(v, l.value);
            for (auto& c : v) if (!fs::path(c).is_absolute()) bad(l, origin, "paths must be absolute: " + c);
            d.paths.insert(d.paths.end(), v.begin(), v.end());
        } else if (l.key == "needs") {
            Strings v; words(v, l.value);
            for (auto& c : v) if (!valid_data_name(c)) bad(l, origin, "invalid lib name: " + c);
            d.needs.insert(d.needs.end(), v.begin(), v.end());
        } else {
            bad(l, origin, "unknown key");
        }
    }
    return d;
}

OsDef parse_os(const std::string& text, const std::string& origin, const std::string& name) {
    OsDef o;
    o.name = name;
    bool kind_seen = false;
    const std::vector<IniLine> lines = parse_ini(text, origin);
    for (const IniLine& l : lines)                                  // kind first: it decides which keys are legal
        if (l.section == "os" && l.key == "kind") {
            if (lower(l.value) == "host") o.kind = OsKind::Host;
            else if (lower(l.value) == "bundle") o.kind = OsKind::Bundle;
            else bad(l, origin, "expected host|bundle");
            kind_seen = true;
        }
    if (!kind_seen) throw ProfileError(origin + ": [os] kind = host|bundle is required");
    bool alpine_keys = false;
    for (const IniLine& l : lines) {
        if (l.section == "os") {
            if (l.key == "kind") continue;
            if (l.key == "name") {
                if (l.value != name) bad(l, origin, "must match the file name (" + name + ")");
            } else if (l.key == "description") {
                o.description = l.value;
            } else if (o.kind == OsKind::Host && l.key == "id") {
                o.id = lower(l.value);
            } else if (o.kind == OsKind::Host && l.key == "version") {
                o.version = l.value;
            } else if (o.kind == OsKind::Bundle && l.key == "alpine_version") {
                o.alpine_version = l.value;
                alpine_keys = true;
            } else if (o.kind == OsKind::Bundle && l.key == "alpine_mirror") {
                o.alpine_mirror = l.value;
                alpine_keys = true;
            } else if (o.kind == OsKind::Bundle && l.key == "alpine_sha256") {
                o.alpine_sha256 = lower(l.value);
                alpine_keys = true;
                if (!is_hex(o.alpine_sha256, 64)) bad(l, origin, "must be 64 hex chars");
            } else if (o.kind == OsKind::Bundle && l.key == "debian_url") {
                o.debian_url = l.value;
            } else if (o.kind == OsKind::Bundle && l.key == "debian_sha256") {
                o.debian_sha256 = lower(l.value);
                if (!is_hex(o.debian_sha256, 64)) bad(l, origin, "must be 64 hex chars");
            } else if (o.kind == OsKind::Bundle && l.key == "packages") {
                words(o.packages, l.value);
            } else {
                bad(l, origin, o.kind == OsKind::Host ? "unknown key for kind = host" : "unknown key for kind = bundle");
            }
        } else if (l.section.rfind("files.", 0) == 0) {
            if (o.kind != OsKind::Host) bad(l, origin, "[files.ARCH.LIB] sections belong to kind = host");
            const std::string rest = l.section.substr(6);
            const auto dot = rest.find('.');
            const std::string arch = rest.substr(0, dot), lib = dot == std::string::npos ? "" : rest.substr(dot + 1);
            static const std::regex arch_ok("^[a-z0-9_]{1,16}$");
            if (!std::regex_match(arch, arch_ok) || !valid_data_name(lib))
                throw ProfileError(cat(origin, ":", l.no, ": section must be [files.ARCH.LIB]"));
            if (l.key != "bind") bad(l, origin, "unknown key (expected bind)");
            if (!fs::path(l.value).is_absolute()) bad(l, origin, "bind must be an absolute path");
            o.files[arch][lib].push_back(l.value);
        } else {
            throw ProfileError(cat(origin, ":", l.no, ": unknown section [", l.section, "]"));
        }
    }
    if (o.kind == OsKind::Host && o.id.empty())
        throw ProfileError(origin + ": [os] id (the /etc/os-release ID) is required for kind = host");
    if (!o.debian_url.empty() || !o.debian_sha256.empty()) o.distro = Distro::Debian;   // only legal for kind = bundle
    if (o.kind == OsKind::Bundle && o.distro == Distro::Debian) {
        if (alpine_keys) throw ProfileError(origin + ": [os] alpine_* and debian_* describe different userlands; keep one family");
        if (o.debian_url.rfind("https://", 0) != 0) throw ProfileError(origin + ": [os] debian_url must be an https:// URL of a rootfs .tar.gz");
        // Unlike Alpine there is no mirror-side .sha256 to fall back on: the pin alone says what you meant to run.
        if (o.debian_sha256.empty()) throw ProfileError(origin + ": [os] debian_sha256 is required (sha256sum of the tarball)");
    } else if (o.kind == OsKind::Bundle) {
        if (!is_exact_alpine_release(o.alpine_version))
            throw ProfileError(origin + ": [os] alpine_version must be an exact release such as 3.24.3 "
                                        "(moving aliases like latest-stable cannot be pinned or shared)");
        if (o.alpine_mirror.rfind("https://", 0) != 0) throw ProfileError(origin + ": [os] alpine_mirror must be an https:// URL");
    }
    return o;
}

Recipe parse_recipe(const std::string& text, const std::string& origin, const std::string& name) {
    Recipe r;
    r.name = name;
    bool shared_set = false;
    for (const IniLine& l : parse_ini(text, origin)) {
        if (l.section == "recipe") {
            if (l.key == "name") {
                if (l.value != name) bad(l, origin, "must match the file name (" + name + ")");
            } else if (l.key == "description") {
                r.description = l.value;
            } else if (l.key == "os") {
                if (!valid_data_name(l.value)) bad(l, origin, "expected an os name (data/os/NAME.profile)");
                r.os = l.value;
            } else if (l.key == "needs") {
                Strings v; words(v, l.value);
                for (auto& c : v) if (c.find('/') != std::string::npos || c.empty()) bad(l, origin, "command names have no '/': " + c);
                r.needs.insert(r.needs.end(), v.begin(), v.end());
            } else if (l.key == "shared") {
                r.shared = recipe_bool(l, origin, l.value);
                shared_set = true;
            } else if (l.key == "cache") {
                r.cache = recipe_bool(l, origin, l.value);
            } else if (l.key == "packages") {
                Strings v; words(v, l.value);
                for (auto& c : v) if (c.find('/') != std::string::npos || c.empty()) bad(l, origin, "package names have no '/': " + c);
                r.packages.insert(r.packages.end(), v.begin(), v.end());
            } else if (l.key == "tool") {
                // $HOME-relative dirs the recipe writes, e.g. .local/bin or go. Only these are packed into the shared
                // squashfs image; everything else in $HOME stays writable per instance. Rejected: absolute or escaping.
                Strings v; words(v, l.value);
                for (const auto& t : v)
                    if (t.empty() || t.front() == '/' || t.front() == '~' || t.find("..") != std::string::npos)
                        bad(l, origin, "tool dirs are relative to $HOME, e.g. .local/bin or go");
                r.tool.insert(r.tool.end(), v.begin(), v.end());
            } else {
                bad(l, origin, "unknown key");
            }
        } else if (l.section == "network") {
            if (l.key != "mode") bad(l, origin, "unknown key (expected mode)");
            const std::string m = lower(l.value);
            if (m == "none") r.net = NetMode::None;
            else if (m == "pasta") r.net = NetMode::Pasta;
            else bad(l, origin, "a recipe may use none or pasta (host would share abstract sockets, wireguard needs root)");
        } else if (l.section == "build") {
            if (l.key == "run") {
                if (l.value.empty()) bad(l, origin, "empty command");
                r.run.push_back(l.value);
            } else if (l.key == "files") {
                Strings v; words(v, l.value);
                if (v.empty()) bad(l, origin, "empty file list");
                for (const auto& fn : v) {
                    static const std::regex file_ok("^[A-Za-z0-9_][A-Za-z0-9._-]{0,127}$");
                    if (!std::regex_match(fn, file_ok))
                        bad(l, origin, "files are plain names in data/recipe/" + name + "/ (no '/' or '..'): " + fn);
                    if (std::find(r.files.begin(), r.files.end(), fn) != r.files.end())
                        bad(l, origin, "duplicate file: " + fn);
                    r.files.push_back(fn);
                }
            } else {
                bad(l, origin, "unknown key (expected files or run)");
            }
        } else {
            throw ProfileError(cat(origin, ":", l.no, ": unknown section [", l.section, "]"));
        }
    }
    if (r.os.empty()) throw ProfileError(origin + ": [recipe] os = NAME is required: a recipe is built for one userland");
    if (!shared_set) throw ProfileError(origin + ": [recipe] shared = yes|no is required (yes: read-only /artifacts/NAME; no: profile-local)");
    if (r.cache && !r.shared)
        throw ProfileError(origin + ": [recipe] cache = yes only applies to shared = yes recipes (a local install has no shared cache)");
    if (!r.packages.empty()) {
        if (r.shared)
            throw ProfileError(origin + ": [recipe] packages = ... creates a profile-local userland layer; it needs shared = no");
        if (!r.run.empty())
            throw ProfileError(origin + ": [recipe] cannot combine packages = ... and [build] run = ...: packages installs into a copy of the userland, run installs into $HOME");
        // packages mode installs with apk or apt over the network into a copy of the userland; refuse a silent offline install.
        if (r.net != NetMode::Pasta)
            throw ProfileError(origin + ": [recipe] packages = ... installs over the network, so it needs [network] mode = pasta");
    } else if (r.run.empty()) {
        throw ProfileError(origin + ": [recipe] needs [build] run = ... (a shared build or a $HOME install) or packages = ... (a userland package install)");
    }
    if (!r.tool.empty()) {
        if (r.shared)
            throw ProfileError(origin + ": [recipe] tool = ... applies to shared = no $HOME installs, not shared = yes");
        if (!r.packages.empty())
            throw ProfileError(origin + ": [recipe] tool = ... cannot be combined with packages = ...");
    }
    if (!r.files.empty() && !r.shared)
        throw ProfileError(origin + ": [build] files = ... copies files into the clean build $HOME; it needs [recipe] shared = yes");
    // Keep the stamp formulas stable for existing recipes: a local recipe hashes like the old dep recipe, a shared
    // recipe hashes like the old artifact recipe. That way the recipe-schema migration does not invalidate installed
    // layers or huge model artifacts. cache is a build-environment convenience and is not part of the output identity.
    // File contents append only when [build] files is used, so recipes without files keep their old digest.
    r.digest = recipe_digest(r);
    return r;
}

DisplayDef parse_display(const std::string& text, const std::string& origin, const std::string& name) {
    DisplayDef d;
    d.name = name;
    bool have_server = false, size_set = false, xauth_set = false;
    for (const IniLine& l : parse_ini(text, origin)) {
        if (l.section != "display") throw ProfileError(cat(origin, ":", l.no, ": unknown section [", l.section, "]"));
        if (l.key == "name") {
            if (l.value != name) bad(l, origin, "must match the file name (" + name + ")");
        } else if (l.key == "description") {
            d.description = l.value;
        } else if (l.key == "server") {
            const std::string x = lower(l.value);
            if (x == "xephyr") { d.protocol = DisplayProtocol::X11; d.mode = DisplayMode::Nested; }
            else if (x == "host") d.mode = DisplayMode::Host;      // protocol follows your session: see display::effective_protocol
            else if (x == "auto") { d.protocol = DisplayProtocol::X11; d.mode = DisplayMode::Auto; }   // X11 fields are the fallback
            else bad(l, origin, "expected xephyr|host|auto (no display at all = leave `use` out of the profile)");
            have_server = true;
        } else if (l.key == "protocol" || l.key == "mode") {
            bad(l, origin, "replaced by `server = xephyr|host|auto`: Xephyr is X11, host uses whatever your session runs, and auto does too but keeps X11 private");
        } else if (l.key == "size") {
            d.size = l.value;
            size_set = true;
        } else if (l.key == "xauth") {
            const std::string x = lower(l.value);
            if (x == "yes" || x == "true" || x == "on" || x == "1") d.xauth = true;
            else if (x == "no" || x == "false" || x == "off" || x == "0") d.xauth = false;
            else bad(l, origin, "expected yes|no");
            xauth_set = true;
        } else if (l.key == "wm") {
            d.wm = l.value;
        } else {
            bad(l, origin, "unknown key");
        }
    }
    if (!have_server) throw ProfileError(origin + ": [display] server = xephyr|host|auto is required");
    // `auto` falls back to Xephyr on an X11 session, so the X11 keys describe that branch. `host` never uses them.
    const bool x11_nested = d.mode != DisplayMode::Host;
    if (!x11_nested && (size_set || xauth_set || !d.wm.empty()))
        throw ProfileError(origin + ": size, xauth and wm configure Xephyr (server = xephyr or auto); your host session has its own, and Wayland has no window manager to start");
    static const std::regex size_ok(R"(^\d{3,5}x\d{3,5}$)");
    if (x11_nested && !std::regex_match(d.size, size_ok)) throw ProfileError(origin + ": size must look like 1280x800");
    return d;
}

std::optional<fs::path> find_data(const Strings& roots, const std::string& kind, const std::string& name) {
    if (!valid_data_name(name)) return std::nullopt;
    for (const auto& r : roots) {                       // the directory (profile/ lib/ os/) says what a file is; the extension is always .profile
        fs::path f = fs::path(r) / kind / (name + ".profile");
        std::error_code ec;
        if (fs::is_regular_file(f, ec)) return f;
    }
    return std::nullopt;
}

LibDef load_lib(const std::string& name, const Strings& roots) {
    auto f = find_data(roots, "lib", name);
    if (!f) throw ProfileError(cat("lib '", name, "' not found; create data/lib/", name, ".profile (searched: ", join(roots, ", "), ")"));
    LibDef d = parse_lib(read_file(*f), f->string(), name);
    d.file = *f;
    return d;
}

Recipe load_recipe(const std::string& name, const Strings& roots) {
    auto f = find_data(roots, "recipe", name);
    if (!f) throw ProfileError(cat("recipe '", name, "' not found; create data/recipe/", name, ".profile (searched: ", join(roots, ", "), ")"));
    Recipe r = parse_recipe(read_file(*f), f->string(), name);
    if (!r.files.empty()) {
        const fs::path dir = f->parent_path() / name;
        std::error_code ec;
        if (fs::symlink_status(dir, ec).type() != fs::file_type::directory || ec)
            throw ProfileError(cat("recipe '", name, "' lists files = ", join(r.files, " "), " but ", dir.string(),
                                   " is not a directory (put the files in data/recipe/", name, "/)"));
        for (const auto& fn : r.files) {
            const fs::path p = dir / fn;
            std::error_code fec;
            if (fs::symlink_status(p, fec).type() != fs::file_type::regular || fec)
                throw ProfileError(cat("recipe '", name, "': files = ", fn, " must be a regular file at ", p.string(),
                                       " (symlinks and directories are not followed)"));
            r.assets.emplace_back(fn, read_file(p, 16u << 20));
        }
        r.digest = recipe_digest(r);
    }
    return r;
}

DisplayDef load_display(const std::string& name, const Strings& roots) {
    auto f = find_data(roots, "display", name);
    if (!f) throw ProfileError(cat("display '", name, "' not found; create data/display/", name, ".profile (searched: ", join(roots, ", "), ")"));
    return parse_display(read_file(*f), f->string(), name);
}

OsDef load_os(const std::string& name, const Strings& roots) {
    auto f = find_data(roots, "os", name);
    if (!f) throw ProfileError(cat("os '", name, "' not found; create data/os/", name, ".profile (searched: ", join(roots, ", "), ")"));
    OsDef o = parse_os(read_file(*f, 16u << 20), f->string(), name);
    o.file = *f;
    return o;
}

Strings list_data(const Strings& roots, const std::string& kind) {
    std::set<std::string> names;
    for (const auto& r : roots) {
        std::error_code ec;
        for (fs::directory_iterator it(fs::path(r) / kind, ec), end; !ec && it != end; it.increment(ec))
            if (it->path().extension() == ".profile" && valid_data_name(it->path().stem().string())) names.insert(it->path().stem().string());
    }
    return Strings(names.begin(), names.end());
}

HostId read_host_id(const fs::path& path) {
    HostId h;
    std::string text;
    try { text = read_file(path); }
    catch (const Error&) {
        // /etc/os-release is a symlink on many distros (the os-release(5) layout) and read_file refuses to
        // follow symlinks. Fall back to the real file rather than reporting an empty host id.
        if (path != "/etc/os-release") return h;
        try { text = read_file("/usr/lib/os-release"); } catch (const Error&) { return h; }
    }
    std::istringstream in(text);
    for (std::string raw; std::getline(in, raw);) {
        const auto eq = raw.find('=');
        if (eq == std::string::npos) continue;
        std::string k = trim(raw.substr(0, eq)), v = trim(raw.substr(eq + 1));
        if (v.size() >= 2 && (v.front() == '"' || v.front() == '\'') && v.back() == v.front()) v = v.substr(1, v.size() - 2);
        if (k == "ID") h.id = lower(v);
        else if (k == "VERSION_ID") h.version = v;
    }
    return h;
}

std::string suggest_os_name(const HostId& h) {
    std::string n = h.id.empty() ? "linux" : h.id;
    if (!h.version.empty()) n += "-" + h.version;
    for (char& c : n) if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '_')) c = '-';
    return lower(n);
}

std::optional<OsDef> match_host_os(const Strings& roots, const HostId& h) {
    std::optional<OsDef> best;
    for (const std::string& n : list_data(roots, "os")) {
        OsDef o;
        try { o = load_os(n, roots); } catch (const Error& e) { log::warn(cat("skipping os '", n, "': ", e.what())); continue; }
        if (o.kind != OsKind::Host || o.id != h.id) continue;
        const bool version_ok = o.version.empty() || h.version == o.version || h.version.rfind(o.version + ".", 0) == 0;
        if (!version_ok) continue;
        if (!best || o.version.size() > best->version.size()) best = o;     // most specific version wins
    }
    return best;
}

std::string render_os(const OsDef& o) {
    std::string s = "# Generated by `holdfast libs`; review before committing. Sections are per architecture and per lib;\n"
                    "# regenerate (or verify with `holdfast libs --check`) after OS upgrades.\n"
                    "[os]\nname = " + o.name + "\nkind = host\nid = " + o.id + "\n";
    if (!o.version.empty()) s += "version = " + o.version + "\n";
    if (!o.description.empty()) s += "description = " + o.description + "\n";
    for (const auto& [arch, libs] : o.files)
        for (const auto& [lib, files] : libs) {
            s += "\n[files." + arch + "." + lib + "]\n";
            for (const auto& f : files) s += "bind = " + f + "\n";
        }
    return s;
}

void resolve_profile_data(Profile& p, const Strings& roots) {
    // The display first: every profile has one (or none), and the paths below return early.
    if (p.display_use.empty()) p.display.reset();
    else p.display = load_display(p.display_use, roots);
    if (p.root == RootMode::Bundle) {
        if (p.os.empty())
            throw ProfileError(cat("bundle profile '", p.name, "' needs [profile] os = NAME (a kind = bundle file in data/os/)"));
        OsDef o = load_os(p.os, roots);
        if (o.kind != OsKind::Bundle) throw ProfileError(cat("os '", p.os, "' is a host OS definition; a bundle profile needs kind = bundle"));
        p.distro = o.distro;
        p.debian_url = o.debian_url;
        p.debian_sha256 = o.debian_sha256;
        p.alpine_version = o.alpine_version;
        p.alpine_mirror = o.alpine_mirror;
        p.alpine_sha256 = o.alpine_sha256;
        p.os_packages = o.packages;
        p.bundle_id = o.name;                       // every profile naming this os shares one userland
    }
    // Recipes are one data type; `shared = yes` publishes a read-only /artifacts/NAME directory and may be consumed from
    // any profile mode, while `shared = no` installs into this profile's userland or $HOME and therefore needs bundle mode
    // and the same OS. Fail closed here so a typo is caught by `check`, not after a long download.
    {
        std::set<std::string> seen;
        p.recipes.clear();
        for (const auto& n : p.recipe_use) {
            if (!seen.insert(n).second) continue;
            Recipe r = load_recipe(n, roots);
            const OsDef o = load_os(r.os, roots);
            if (o.kind != OsKind::Bundle)
                throw ProfileError(cat("recipe '", n, "' builds in os '", r.os, "', which is a host OS definition; recipes need kind = bundle"));
            if (r.shared) {
                r.os_spec = bundle_spec(o);
            } else {
                if (p.root != RootMode::Bundle)
                    throw ProfileError(cat("[recipes] use = ", n, " needs mode = bundle: a host-mode profile has no writable userland or $HOME to install into (profile '", p.name, "')"));
                if (r.os != p.os)                       // binaries built for another userland would not run here
                    throw ProfileError(cat("recipe '", n, "' is built for os '", r.os, "' but profile '", p.name, "' uses os '", p.os,
                                           "'; use a recipe for '", p.os, "' or change the profile's os"));
            }
            p.recipes.push_back(std::move(r));
        }
    }
    if (p.root == RootMode::Bundle) return;
    if (p.clipboard_image) {
        // The stand-ins are sh scripts, so the mode brings what they run on (data/lib/clip-image: sh cat date sleep) instead
        // of making every profile list it. Opt-in by the mode itself; the profile's own lists are only ever extended.
        const LibDef cl = load_lib("clip-image", roots);
        if (p.libs == LibsMode::Minimal && std::find(p.lib_use.begin(), p.lib_use.end(), cl.name) == p.lib_use.end())
            p.lib_use.push_back(cl.name);
        for (const std::string& cmd : cl.commands) {
            const auto named = [&](const std::string& t) { return t.substr(0, t.find('=')) == cmd; };
            if (std::none_of(p.bins.begin(), p.bins.end(), named)) p.bins.push_back(cmd);
        }
    }
    if (p.libs == LibsMode::Full) {
        if (!p.lib_use.empty()) log::warn("[libs] use is ignored with libs = full");
        return;
    }
    if (p.bins.empty()) return;

    // closure of [libs] use over `needs`; `base` (loader, libc, NSS, locales) is always part of it
    std::vector<LibDef> libs;
    std::set<std::string> seen;
    std::function<void(const std::string&)> add = [&](const std::string& n) {
        if (!seen.insert(n).second) return;
        libs.push_back(load_lib(n, roots));
        const Strings deps = libs.back().needs;     // copy: `libs` may reallocate during the recursion
        for (const auto& dep : deps) add(dep);
    };
    add("base");
    for (const auto& n : p.lib_use) add(n);

    std::set<std::string> provided;
    for (const auto& l : libs) provided.insert(l.commands.begin(), l.commands.end());
    for (const std::string& tok : p.bins) {
        const std::string name = tok.substr(0, tok.find('='));
        if (!provided.count(name))
            throw ProfileError(cat("[bin] allow '", name, "' is not provided by any lib in [libs] use (", join(p.lib_use, " "),
                                   "); add the lib that lists it (data/lib/*.profile), define one, or set `libs = full` in [fs]"));
    }

    OsDef os;
    if (!p.os.empty()) {
        os = load_os(p.os, roots);
        if (os.kind != OsKind::Host) throw ProfileError(cat("os '", p.os, "' is a bundle definition; host profiles need kind = host"));
    } else {
        const HostId h = read_host_id();
        auto m = match_host_os(roots, h);
        if (!m)
            throw ProfileError(cat("no data/os definition matches this host (", h.id, " ", h.version,
                                   "); create one with: HOLDFAST_DATA=<your data dir> holdfast libs --refresh ", suggest_os_name(h),
                                   "   (or set `libs = full` in [fs])"));
        os = *m;
    }
    const std::string arch = host_arch();
    auto by_arch = os.files.find(arch);
    Strings all;
    for (const auto& l : libs) {
        if (by_arch == os.files.end() || !by_arch->second.count(l.name))
            throw ProfileError(cat("os '", os.name, "' has no file list for lib '", l.name, "' on ", arch,
                                   "; scan this system and save it: holdfast libs --refresh ", os.name));
        const Strings& v = by_arch->second.at(l.name);
        all.insert(all.end(), v.begin(), v.end());
    }
    std::sort(all.begin(), all.end());
    all.erase(std::unique(all.begin(), all.end()), all.end());
    p.lib_binds = all;
}

}  // namespace hf

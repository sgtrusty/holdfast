#include "core/artifact.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <ctime>
#include <string>

#include "core/bundle.hpp"
#include "core/datadefs.hpp"
#include "core/session.hpp"
#include "util/log.hpp"
#include "util/sys.hpp"

namespace hf {

fs::path artifact_dir(const Paths& paths, const std::string& name) {
    return paths.data / "artifacts" / name;
}

std::string artifact_stamp(const Recipe& a) {
    return sha256_str(cat("artifact-v1|", a.digest, "|", a.os_spec));
}

std::string artifact_stamp(const Recipe& a, const OsDef& o) {
    return sha256_str(cat("artifact-v1|", a.digest, "|", bundle_spec(o)));
}

namespace {

std::string read_stamp(const fs::path& dir) {
    try { return trim(read_file(dir / kArtifactStamp)); }
    catch (...) { return ""; }
}

// Persistent per-artifact package/download cache, mounted as /cache in the build sandbox. It survives --refresh and
// recipe changes; only the build scratch (venvs, checkouts, build trees) is discarded. Pruned after 30 days unused.
constexpr long long kCacheTtlSeconds = 30ll * 24 * 60 * 60;
fs::path artifact_cache_dir(const Paths& paths, const std::string& name) {
    return paths.cache / "artifacts" / name;
}

void touch_artifact_cache(const fs::path& cache) {
    make_private_dir(cache.parent_path());
    make_secure_dir(cache);
    write_file(cache / ".used", std::to_string(static_cast<long long>(std::time(nullptr))) + "\n", 0600);
}

void prune_artifact_caches(const Paths& paths, const std::string& keep) {
    const fs::path root = paths.cache / "artifacts";
    const fs::path build_root = paths.data / "artifacts" / ".build";
    std::error_code ec;
    if (!fs::is_directory(root, ec)) return;
    const long long now = static_cast<long long>(std::time(nullptr));
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        const fs::path p = it->path();
        std::error_code e2;
        if (fs::symlink_status(p, e2).type() != fs::file_type::directory || e2) continue;
        const std::string name = p.filename().string();
        if (name == keep || !valid_data_name(name)) continue;
        struct stat st{};
        if (::lstat((p / ".used").c_str(), &st) != 0 || !S_ISREG(st.st_mode)) continue;
        if (now - static_cast<long long>(st.st_mtime) < kCacheTtlSeconds) continue;
        try {
            std::error_code b_ec;
            fs::create_directories(build_root, b_ec);
            FileLock lk;
            if (!lk.try_acquire(build_root / (name + ".lock"))) continue;   // an active build owns it
            std::error_code rm_ec;
            fs::remove_all(p, rm_ec);
            if (!rm_ec) log::info(cat("artifact cache '", name, "' was unused for 30 days and is removed"));
        } catch (...) {
            // Cache maintenance is best-effort; a failure must never block a build.
        }
    }
}

// Blocking exclusive lock so two profiles that consume the same artifact never build it at the same time.
class ArtifactLock {
public:
    explicit ArtifactLock(const fs::path& p) : path_(p) {
        fd_ = ::open(p.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
        if (fd_ < 0) throw Error(cat("cannot create the artifact lock ", p.string(), ": ", std::strerror(errno)));
        if (::flock(fd_, LOCK_EX) != 0) {
            ::close(fd_);
            fd_ = -1;
            throw Error(cat("cannot lock the artifact build ", p.string(), ": ", std::strerror(errno)));
        }
        std::error_code ec;
        fs::permissions(p, fs::perms::owner_read | fs::perms::owner_write, fs::perm_options::replace, ec);
    }
    ~ArtifactLock() { if (fd_ >= 0) ::close(fd_); }
    ArtifactLock(const ArtifactLock&) = delete;
    ArtifactLock& operator=(const ArtifactLock&) = delete;
private:
    fs::path path_;
    int fd_ = -1;
};

std::string artifact_script(const Recipe& a) {
    std::string script = "set -e\n";
    for (const auto& n : a.needs)
        script += cat("command -v ", shell_quote(n), " >/dev/null 2>&1 || { echo ",
                      shell_quote(cat("recipe '", a.name, "' needs '", n, "' in its build userland: add its package to data/os/",
                                      a.os, ".profile")),
                      " >&2; exit 5; }\n");
    for (const auto& l : a.run) script += l + "\n";
    return script;
}

void write_recipe_files(const Recipe& a, const fs::path& home) {
    if (a.assets.size() != a.files.size())
        throw Error(cat("recipe '", a.name, "' lists [build] files but they were not loaded; reload the recipe"));
    for (const auto& [name, content] : a.assets) {
        const fs::path dst = home / name;
        std::error_code ec;
        const fs::file_status st = fs::symlink_status(dst, ec);
        if (!ec && fs::exists(st)) {
            fs::remove_all(dst, ec);
            if (ec) throw Error(cat("cannot replace recipe file ", dst.string(), ": ", ec.message()));
        }
        write_file(dst, content, 0644);
    }
}

void build_artifact(const Profile& consumer, const Recipe& a,
                    const User& u, const Paths& paths, bool refresh) {
    (void)consumer;
    const std::string want = artifact_stamp(a);
    const fs::path build_root = paths.data / "artifacts" / ".build";
    make_private_dir(build_root);
    ArtifactLock lock(build_root / (a.name + ".lock"));

    // A persistent per-recipe cache for package managers and Hugging Face downloads (pip, cargo/rustup, HF), enabled
    // by `cache = yes`. Scratch is still discarded on success/changed recipe, so only verified caches are reused.
    const fs::path cache = a.cache ? artifact_cache_dir(paths, a.name) : fs::path();
    if (a.cache) {
        touch_artifact_cache(cache);
        prune_artifact_caches(paths, a.name);
    }

    // Another run may have finished the build while we waited for the lock.
    const fs::path final_dir = artifact_dir(paths, a.name);
    if (!refresh && fs::is_directory(final_dir) && read_stamp(final_dir) == want) return;

    const fs::path scratch = build_root / a.name;
    constexpr const char* kBuildStamp = ".holdfast-build";
    bool reuse = false;
    if (!refresh) {
        try {
            reuse = trim(read_file(scratch / kBuildStamp)) == want && fs::is_directory(scratch / "home");
        } catch (...) {
        }
    }
    if (reuse) {
        make_private_dir(scratch / "state");
        make_private_dir(scratch / "home");
        log::info(cat("recipe '", a.name, "': reusing the previous build scratch at ", scratch.string(),
                      " (kept downloads, venvs and build caches)"));
    } else {
        std::error_code ec;
        fs::remove_all(scratch, ec);
        make_private_dir(scratch);
        make_private_dir(scratch / "state");
        make_private_dir(scratch / "home");
        write_file(scratch / kBuildStamp, want + "\n", 0600);
        log::info(cat("recipe '", a.name, "': starting a fresh build scratch at ", scratch.string()));
    }

    Profile bp;
    bp.name = "recipe-" + a.name;
    bp.root = RootMode::Bundle;
    bp.os = a.os;
    bp.fake_user = "sandbox";
    bp.net = a.net;
    bp.net_allow.clear();
    bp.net_lan = false;
    bp.net_internet = true;
    bp.net_connect_ports.clear();
    bp.net_publish_ports.clear();
    bp.net_expose_ports.clear();
    bp.terminal = TermMode::Filter;
    bp.seccomp = "default";
    bp.cwd = CwdMode::None;
    // A clean identity and environment: a shared recipe build never inherits the consumer's [env] pass, mounts,
    // home binds, display, GPU, or recipes.
    resolve_profile_data(bp, data_roots(u.home));
    bp.env_set.emplace_back("ARTIFACT_DIR", "/home/" + bp.fake_user + "/artifact");
    bp.env_set.emplace_back("PATH", "/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin:/home/" +
                                        bp.fake_user + "/.local/bin:/home/" + bp.fake_user + "/go/bin");
    if (a.cache) {
        bp.internal_cache_root = cache;
        bp.mounts.push_back({cache.string(), "/cache", true, false});
        bp.env_set.emplace_back("HOLDFAST_CACHE", "/cache");
        bp.env_set.emplace_back("PIP_CACHE_DIR", "/cache/pip");
        bp.env_set.emplace_back("XDG_CACHE_HOME", "/cache/xdg");
        bp.env_set.emplace_back("CARGO_HOME", "/cache/cargo");
        bp.env_set.emplace_back("RUSTUP_HOME", "/cache/rustup");
        bp.env_set.emplace_back("HF_HOME", "/cache/huggingface");
        bp.env_set.emplace_back("HF_HUB_CACHE", "/cache/huggingface/hub");
        bp.env_set.emplace_back("PATH", "/cache/cargo/bin:/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin:/home/" +
                                            bp.fake_user + "/.local/bin:/home/" + bp.fake_user + "/go/bin");
    }

    Paths ap = paths;
    ap.data = paths.data;
    ap.cache = paths.cache;
    ap.state = scratch / "state";
    ap.bundle = paths.data / "bundles" / a.os;
    ap.rootfs = ap.bundle / "rootfs";
    ap.home = scratch / "home";
    ap.run_root = paths.run_root;

    log::info(cat("recipe '", a.name, "': building in a clean sandbox of os '", a.os, "' with network=",
                  a.net == NetMode::Pasta ? "pasta" : "none", "; outputs go to $ARTIFACT_DIR; cache ",
                  a.cache ? cache.string() : "disabled"));

    write_recipe_files(a, scratch / "home");

    RunOptions ro;
    ro.no_cwd = true;
    ro.yes = true;
    ro.expand_command = false;              // the recipe is shell: $ARTIFACT_DIR/$HOME belong to that shell
    ro.skip_memlock = true;                 // internal build: never prompt/require the consumer's memlock policy
    ro.refresh = refresh;
    ro.paths = ap;
    ro.command = {"/bin/sh", "-c", artifact_script(a)};
    const int rc = run_profile(bp, ro);
    if (rc != 0)
        throw Error(cat("recipe '", a.name, "' build failed (exit ", rc, "); fix data/recipe/", a.name,
                        ".profile and run again",
                        "\n  The build scratch (partial downloads, venvs, build caches) is kept at ", scratch.string(),
                        " and is reused by the next attempt; --refresh discards it."));

    const fs::path out = ap.home / "artifact";
    std::error_code ec;
    const fs::file_type out_type = fs::symlink_status(out, ec).type();
    if (ec || out_type != fs::file_type::directory)
        throw Error(cat("recipe '", a.name, "' build finished but did not create $ARTIFACT_DIR (a directory): ",
                        out.string(), "\n  The recipe must write its outputs under $ARTIFACT_DIR."));

    // Write the stamp inside the staged directory, then swap it into place. A stamp can therefore never describe
    // different bytes, and an interrupted build never leaves a half-published artifact under the final name.
    const fs::path marker = out / kArtifactStamp;
    fs::remove_all(marker, ec);
    write_file(marker, want + "\n", 0600);

    make_private_dir(paths.data / "artifacts");
    const fs::path new_dir = fs::path(final_dir.string() + ".new");
    const fs::path old_dir = fs::path(final_dir.string() + ".old");
    fs::remove_all(new_dir, ec);
    fs::rename(out, new_dir, ec);
    if (ec)
        throw Error(cat("cannot stage recipe output '", a.name, "' at ", new_dir.string(), ": ", ec.message(),
                        "\n  The data directory must be on one filesystem."));
    bool have_old = false;
    if (fs::symlink_status(final_dir, ec).type() != fs::file_type::not_found) {
        fs::remove_all(old_dir, ec);
        fs::rename(final_dir, old_dir, ec);
        if (ec) {
            fs::remove_all(new_dir, ec);
            throw Error(cat("cannot replace recipe output '", a.name, "' at ", final_dir.string(), ": ", ec.message()));
        }
        have_old = true;
    }
    fs::rename(new_dir, final_dir, ec);
    if (ec) {
        if (have_old) {
            std::error_code e2;
            fs::rename(old_dir, final_dir, e2);
        }
        throw Error(cat("cannot publish recipe output '", a.name, "' at ", final_dir.string(), ": ", ec.message()));
    }
    if (have_old) fs::remove_all(old_dir, ec);
    fs::remove_all(scratch, ec);            // only a completed build drops its scratch/caches
    log::info(cat("recipe '", a.name, "' built at ", final_dir.string(),
                  " (mounted read-only at /artifacts/", a.name, " in profiles that use it)"));
}

}  // namespace

void artifact_ensure(const Profile& p, const User& u, const Paths& paths, bool refresh, bool dry) {
    for (const auto& a : p.recipes) {
        if (!a.shared) continue;
        const std::string want = artifact_stamp(a);
        const fs::path dir = artifact_dir(paths, a.name);
        const std::string have = read_stamp(dir);
        std::error_code ec;
        const bool exists = fs::symlink_status(dir, ec).type() == fs::file_type::directory;
        if (dry) {
            if (!exists)
                throw Error(cat("shared recipe '", a.name, "' is not built yet: ", dir.string(),
                                "\n  Run 'holdfast run ", state_label(p), "' once (it is built in a sandbox), or build it from any profile that uses it."));
            if (have.empty())
                throw Error(cat("shared recipe '", a.name, "' at ", dir.string(), " has no holdfast stamp (not built by this holdfast or incomplete); rebuild it with: holdfast run --refresh ",
                                state_label(p)));
            if (have != want)
                throw Error(cat("shared recipe '", a.name, "' was built from a different data/recipe/", a.name, ".profile or data/os/",
                                a.os, ".profile; rebuild it with: holdfast run --refresh ", state_label(p)));
            continue;
        }
        if (exists && have == want) continue;          // --refresh does not rebuild unchanged outputs
        if (exists && have != want && !refresh)
            throw Error(cat("shared recipe '", a.name, "' changed since it was built (or has no stamp); rebuild it with: holdfast run --refresh ",
                            state_label(p), " (the recipe's build lines run again)"));
        build_artifact(p, a, u, paths, refresh);
    }
}

fs::path artifact_adopt(const std::string& name, const User& u, const Paths& paths, const Strings& roots) {
    (void)u;
    const Recipe a = load_recipe(name, roots);
    if (!a.shared)
        throw Error(cat("recipe '", name, "' has shared = no and installs into profiles; only shared = yes recipes publish <data>/artifacts/NAME"));
    const OsDef o = load_os(a.os, roots);
    if (o.kind != OsKind::Bundle)
        throw ProfileError(cat("recipe '", name, "' builds in os '", a.os, "', which is a host OS definition; recipes need kind = bundle"));
    const fs::path dir = artifact_dir(paths, name);
    std::error_code ec;
    if (fs::symlink_status(dir, ec).type() != fs::file_type::directory)
        throw Error(cat("artifact '", name, "' is not present at ", dir.string(),
                        "\n  Put its outputs there first, or build it with 'holdfast run --refresh PROFILE'."));

    const fs::path build_root = paths.data / "artifacts" / ".build";
    make_private_dir(build_root);
    FileLock lk;
    if (!lk.try_acquire(build_root / (name + ".lock")))
        throw Error(cat("artifact '", name, "' is currently being built; stop that build before adopting it"));

    bool has_content = false;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().filename() != kArtifactStamp) { has_content = true; break; }
    }
    if (ec) throw Error(cat("cannot inspect artifact '", name, "' at ", dir.string(), ": ", ec.message()));
    if (!has_content)
        throw Error(cat("artifact '", name, "' at ", dir.string(), " has no files to adopt; put its outputs there first"));

    const std::string stamp = artifact_stamp(a, o);
    const fs::path tmp = dir / ".holdfast-artifact.new";
    fs::remove(tmp, ec);
    write_file(tmp, stamp + "\n", 0600);
    fs::rename(tmp, dir / kArtifactStamp, ec);
    if (ec) {
        std::error_code rm_ec;
        fs::remove(tmp, rm_ec);
        throw Error(cat("cannot write the artifact stamp in ", dir.string(), ": ", ec.message()));
    }
    return dir;
}

fs::path artifact_rebuild(const std::string& name, const User& u, const Paths& paths, const Strings& roots) {
    Recipe a = load_recipe(name, roots);
    if (!a.shared)
        throw Error(cat("recipe '", name, "' has shared = no and installs into profiles; only shared = yes recipes publish <data>/artifacts/NAME"));
    const OsDef o = load_os(a.os, roots);
    if (o.kind != OsKind::Bundle)
        throw ProfileError(cat("recipe '", name, "' builds in os '", a.os, "', which is a host OS definition; recipes need kind = bundle"));
    a.os_spec = bundle_spec(o);
    build_artifact(Profile{}, a, u, paths, true);
    return artifact_dir(paths, name);
}

}  // namespace hf

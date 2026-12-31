#include "core/artifact.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

#include "core/bundle.hpp"
#include "core/datadefs.hpp"
#include "core/session.hpp"
#include "util/log.hpp"
#include "util/sys.hpp"

namespace hf {

fs::path artifact_dir(const Paths& paths, const std::string& name) {
    return paths.data / "artifacts" / name;
}

std::string artifact_stamp(const ArtifactRecipe& a) {
    return sha256_str(cat("artifact-v1|", a.digest, "|", a.os_spec));
}

std::string artifact_stamp(const ArtifactRecipe& a, const OsDef& o) {
    return sha256_str(cat("artifact-v1|", a.digest, "|", bundle_spec(o)));
}

namespace {

std::string read_stamp(const fs::path& dir) {
    try { return trim(read_file(dir / kArtifactStamp)); }
    catch (...) { return ""; }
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

std::string artifact_script(const ArtifactRecipe& a) {
    std::string script = "set -e\n";
    for (const auto& n : a.needs)
        script += cat("command -v ", shell_quote(n), " >/dev/null 2>&1 || { echo ",
                      shell_quote(cat("artifact '", a.name, "' needs '", n, "' in its build userland: add its package to data/os/",
                                      a.os, ".profile")),
                      " >&2; exit 5; }\n");
    for (const auto& l : a.run) script += l + "\n";
    return script;
}

void build_artifact(const Profile& consumer, const ArtifactRecipe& a, const User& u,
                    const Paths& paths, bool refresh) {
    (void)consumer;
    const std::string want = artifact_stamp(a);
    const fs::path build_root = paths.data / "artifacts" / ".build";
    make_private_dir(build_root);
    ArtifactLock lock(build_root / (a.name + ".lock"));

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
        log::info(cat("artifact '", a.name, "': reusing the previous build scratch at ", scratch.string(),
                      " (kept downloads, venvs and build caches)"));
    } else {
        std::error_code ec;
        fs::remove_all(scratch, ec);
        make_private_dir(scratch);
        make_private_dir(scratch / "state");
        make_private_dir(scratch / "home");
        write_file(scratch / kBuildStamp, want + "\n", 0600);
        log::info(cat("artifact '", a.name, "': starting a fresh build scratch at ", scratch.string()));
    }

    Profile bp;
    bp.name = "artifact-" + a.name;
    bp.root = RootMode::Bundle;
    bp.os = a.os;
    bp.fake_user = "sandbox";
    bp.net = a.net;
    bp.net_allow.clear();
    bp.net_lan = false;
    bp.net_internet = true;
    bp.net_connect_ports.clear();
    bp.terminal = TermMode::Filter;
    bp.seccomp = "default";
    bp.cwd = CwdMode::None;
    // A clean identity and environment: a shared artifact build never inherits the consumer's [env] pass, mounts,
    // home binds, display, GPU, artifacts or deps.
    resolve_profile_data(bp, data_roots(u.home));
    bp.env_set.emplace_back("ARTIFACT_DIR", "/home/" + bp.fake_user + "/artifact");

    Paths ap = paths;
    ap.data = paths.data;
    ap.cache = paths.cache;
    ap.state = scratch / "state";
    ap.bundle = paths.data / "bundles" / a.os;
    ap.rootfs = ap.bundle / "rootfs";
    ap.home = scratch / "home";
    ap.run_root = paths.run_root;

    log::info(cat("artifact '", a.name, "': building in a clean sandbox of os '", a.os, "' with network=",
                  a.net == NetMode::Pasta ? "pasta" : "none", "; outputs go to $ARTIFACT_DIR"));

    RunOptions ro;
    ro.no_cwd = true;
    ro.yes = true;
    ro.expand_command = false;              // the recipe is shell: $ARTIFACT_DIR/$HOME belong to that shell
    ro.refresh = refresh;
    ro.paths = ap;
    ro.command = {"/bin/sh", "-c", artifact_script(a)};
    const int rc = run_profile(bp, ro);
    if (rc != 0)
        throw Error(cat("artifact '", a.name, "' build failed (exit ", rc, "); fix data/artifact/", a.name,
                        ".profile and run again",
                        "\n  The build scratch (partial downloads, venvs, build caches) is kept at ", scratch.string(),
                        " and is reused by the next attempt; --refresh discards it."));

    const fs::path out = ap.home / "artifact";
    std::error_code ec;
    const fs::file_type out_type = fs::symlink_status(out, ec).type();
    if (ec || out_type != fs::file_type::directory)
        throw Error(cat("artifact '", a.name, "' build finished but did not create $ARTIFACT_DIR (a directory): ",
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
        throw Error(cat("cannot stage artifact '", a.name, "' at ", new_dir.string(), ": ", ec.message(),
                        "\n  The data directory must be on one filesystem."));
    bool have_old = false;
    if (fs::symlink_status(final_dir, ec).type() != fs::file_type::not_found) {
        fs::remove_all(old_dir, ec);
        fs::rename(final_dir, old_dir, ec);
        if (ec) {
            fs::remove_all(new_dir, ec);
            throw Error(cat("cannot replace artifact '", a.name, "' at ", final_dir.string(), ": ", ec.message()));
        }
        have_old = true;
    }
    fs::rename(new_dir, final_dir, ec);
    if (ec) {
        if (have_old) {
            std::error_code e2;
            fs::rename(old_dir, final_dir, e2);
        }
        throw Error(cat("cannot publish artifact '", a.name, "' at ", final_dir.string(), ": ", ec.message()));
    }
    if (have_old) fs::remove_all(old_dir, ec);
    fs::remove_all(scratch, ec);            // only a completed build drops its scratch/caches
    log::info(cat("artifact '", a.name, "' built at ", final_dir.string(),
                  " (mounted read-only at /artifacts/", a.name, " in profiles that use it)"));
}

}  // namespace

void artifact_ensure(const Profile& p, const User& u, const Paths& paths, bool refresh, bool dry) {
    if (p.artifacts.empty()) return;
    for (const auto& a : p.artifacts) {
        const std::string want = artifact_stamp(a);
        const fs::path dir = artifact_dir(paths, a.name);
        const std::string have = read_stamp(dir);
        std::error_code ec;
        const bool exists = fs::symlink_status(dir, ec).type() == fs::file_type::directory;
        if (dry) {
            if (!exists)
                throw Error(cat("artifact '", a.name, "' is not built yet: ", dir.string(),
                                "\n  Run 'holdfast run ", state_label(p), "' once (it is built in a sandbox), or build it from any profile that uses it."));
            if (have.empty())
                throw Error(cat("artifact '", a.name, "' at ", dir.string(), " has no holdfast stamp (not built by this holdfast or incomplete); rebuild it with: holdfast run --refresh ",
                                state_label(p)));
            if (have != want)
                throw Error(cat("artifact '", a.name, "' was built from a different data/artifact/", a.name, ".profile or data/os/",
                                a.os, ".profile; rebuild it with: holdfast run --refresh ", state_label(p)));
            continue;
        }
        if (!refresh && exists && have == want) continue;
        if (exists && have != want && !refresh)
            throw Error(cat("artifact '", a.name, "' changed since it was built (or has no stamp); rebuild it with: holdfast run --refresh ",
                            state_label(p), " (the recipe's build lines run again)"));
        build_artifact(p, a, u, paths, refresh);
    }
}

}  // namespace hf

#include "core/toolimg.hpp"

#include <algorithm>

#include "util/log.hpp"
#include "util/sys.hpp"

namespace hf {

bool toolimg_enabled() {
#ifdef HOLDFAST_SQUASHFS
    return true;
#else
    return false;
#endif
}

fs::path tool_image_path(const Paths& paths, const std::string& profile_name) {
    return paths.data / "profiles" / profile_name / "tool.squashfs";
}

// The local recipes whose output can live in the shared image: shared = no, non-empty `run` lines, not a packages
// layer, and declaring the dirs it writes (`[recipe] tool = ...`). A run-recipe without tool dirs stays per-instance.
bool is_tool_recipe(const Recipe& d) {
    return !d.shared && !d.run.empty() && d.packages.empty() && !d.tool.empty();
}

bool has_tool_recipes(const Profile& p) {
    return std::any_of(p.recipes.begin(), p.recipes.end(), [](const Recipe& d) { return is_tool_recipe(d); });
}

Strings tool_dirs(const Profile& p) {
    Strings out;
    for (const auto& d : p.recipes) {
        if (!is_tool_recipe(d)) continue;
        for (const auto& t : d.tool)
            if (std::find(out.begin(), out.end(), t) == out.end()) out.push_back(t);
    }
    return out;
}

std::optional<fs::path> find_mksquashfs() {
#ifdef HOLDFAST_SQUASHFS
    return which("mksquashfs");
#else
    return std::nullopt;
#endif
}

std::optional<fs::path> find_squashfuse() {
#ifdef HOLDFAST_SQUASHFS
    return which("squashfuse");
#else
    return std::nullopt;
#endif
}

std::optional<fs::path> find_fusermount() {
#ifdef HOLDFAST_SQUASHFS
    if (auto f = which("fusermount3")) return f;
    return which("fusermount");
#else
    return std::nullopt;
#endif
}

void require_tool_image(const Paths& paths, const std::string& profile_name, const std::string& instance,
                        bool has_tool) {
    if (!toolimg_enabled() || instance == "default" || !has_tool) return;
    std::error_code ec;
    if (fs::is_regular_file(tool_image_path(paths, profile_name), ec)) return;
    throw Error(cat("the shared tool image for '", profile_name, "' is not installed yet: ", tool_image_path(paths, profile_name).string(),
                    "\n  Run 'holdfast run ", instance == "default" ? profile_name : cat(profile_name, "@", instance),
                    "' once (the first run of any instance installs the tool and packs the image), then instances share it. "
                    "Or rebuild holdfast with HOLDFAST_SQUASHFS=OFF to keep a tool copy per instance."));
}

void build_tool_image(const Paths& paths, const std::string& profile_name, const fs::path& home,
                      const Strings& tool_dirs) {
#ifdef HOLDFAST_SQUASHFS
    std::error_code ec;
    // Stage the declared tool dirs (home-relative) into a tree that mirrors $HOME, so the squashfs root has the same
    // paths the plan ro-binds (e.g. .local/bin, go). Only these dirs: XDG state (.local/share, .config, ...) stays
    // writable per instance and never enters the image.
    const fs::path stage = home / ".." / ".toolimg-stage";              // sibling of home, inside the same state dir
    bool any = false;
    for (const auto& d : tool_dirs) {
        const fs::path src = home / d;
        refuse_symlinks_beneath(home, d);                               // or host files behind a planted link get packed
        if (!fs::is_directory(src, ec)) continue;
        any = true;
        const fs::path dst = stage / d;
        fs::remove_all(dst, ec);
        fs::create_directories(dst.parent_path(), ec);
        fs::copy(src, dst, fs::copy_options::recursive | fs::copy_options::copy_symlinks, ec);
        if (ec)
            throw Error(cat("cannot stage the tool dir ", src.string(), " for the image: ", ec.message()));
    }
    struct Cleanup { fs::path p; ~Cleanup() { std::error_code ec; fs::remove_all(p, ec); } } cl{stage};
    if (!any) return;
    const auto mks = find_mksquashfs();
    if (!mks)
        throw Error(cat("cannot pack the tool image for '", profile_name,
                        "': mksquashfs not found. Install squashfs-tools (apt/dnf/apk: squashfs-tools), or rebuild with "
                        "HOLDFAST_SQUASHFS=OFF to keep a tool copy per instance."));
    const fs::path img = tool_image_path(paths, profile_name);
    make_private_dir(img.parent_path());
    const fs::path tmp = img.string() + ".tmp";
    fs::remove(tmp, ec);
    const RunResult rr = run({mks->string(), stage.string(), tmp.string(), "-noappend", "-no-progress"}, true);
    if (!rr.ok() || !fs::is_regular_file(tmp, ec))
        throw Error(cat("cannot pack the tool image for '", profile_name, "' (mksquashfs exited ", rr.code,
                        "): ", tmp.string(), "\n  Fix or remove the tool dirs, or rebuild with HOLDFAST_SQUASHFS=OFF."));
    fs::rename(tmp, img, ec);
    if (ec)
        throw Error(cat("cannot move the packed tool image into place: ", img.string(), ": ", ec.message(),
                        "\n  Remove ", img.string(), " and run the default instance again."));
    log::info(cat("tool image for '", profile_name, "' packed at ", img.string(),
                  " (instances share it read-only; refresh the default instance to update the tool)"));
#else
    (void)paths; (void)profile_name; (void)home; (void)tool_dirs;
#endif
}

#ifdef HOLDFAST_SQUASHFS
ToolMount::ToolMount(const fs::path& image, const fs::path& mnt) {
    std::error_code ec;
    if (!fs::is_regular_file(image, ec))
        throw Error(cat("tool image missing: ", image.string(), "\n  Run the default instance once to install and pack it."));
    const fs::path fuse = find_squashfuse().value_or(fs::path());
    if (fuse.empty())
        throw Error("squashfuse not found: install it (apt/dnf/apk: squashfuse), or rebuild with "
                    "HOLDFAST_SQUASHFS=OFF to keep a tool copy per instance");
    make_private_dir(mnt);
    const RunResult rr = run({fuse.string(), image.string(), mnt.string()}, true);
    if (!rr.ok())
        throw Error(cat("cannot mount the tool image: squashfuse exited ", rr.code, "\n  Check ", image.string(),
                        " and that the host has /dev/fuse, or rebuild with HOLDFAST_SQUASHFS=OFF"));
    mnt_ = mnt;
}
ToolMount::~ToolMount() {
    if (mnt_.empty()) return;
    const auto fm = find_fusermount();
    const Strings argv = fm ? Strings{fm->string(), "-u", mnt_.string()} : Strings{"/bin/umount", mnt_.string()};
    if (!run(argv, true).ok()) log::warn(cat("could not unmount the tool image at ", mnt_.string()));
    mnt_.clear();
}
#endif

#ifndef HOLDFAST_SQUASHFS
ToolMount::ToolMount(const fs::path&, const fs::path&) {}     // built without squashfs: never mounts
ToolMount::~ToolMount() {}
#endif

}  // namespace hf

// holdfast - the dep-installed tool as a shared read-only squashfs image
//
// A run-dep recipe installs the tool into $HOME/.local. Without this, every named instance pays for its own copy
// (or reinstall) of that tree. With HOLDFAST_SQUASHFS (default ON at compile time) the *default* instance owns the
// install and it is packed once into <data>/profiles/<name>/tool.squashfs; named instances mount that image
// read-only at $HOME/.local and keep only their writable config/history state. Without the flag the behaviour is the
// plain one (each instance installs/copies its own tool) and all of this is compiled out.
#pragma once
#include "core/paths.hpp"
#include "core/profile.hpp"

namespace hf {

// True when this binary was built with squashfs tool images (HOLDFAST_SQUASHFS).
bool toolimg_enabled();

// A local run-recipe that declares `[recipe] tool = ...`: its output can live in the shared squashfs image.
bool is_tool_recipe(const Recipe& d);

// Whether the profile has at least one local tool recipe (shared = no with declared tool dirs).
bool has_tool_recipes(const Profile& p);

// The union of all declared tool dirs of the profile's local tool recipes, in `[recipes] use` order (deduplicated).
Strings tool_dirs(const Profile& p);

// <data>/profiles/<name>/tool.squashfs (built from the default instance's tool dirs).
fs::path tool_image_path(const Paths& paths, const std::string& profile_name);

// Squashfs helpers, or nullopt when this build does not use them (or the binary is missing).
std::optional<fs::path> find_mksquashfs();
std::optional<fs::path> find_squashfuse();
std::optional<fs::path> find_fusermount();

// Throws an actionable Error when a named instance needs the shared tool image but it is not there yet.
// A no-op when this build has no squashfs, the profile has no tool deps, or `instance` is "default".
void require_tool_image(const Paths& paths, const std::string& profile_name, const std::string& instance,
                        bool has_tool);

// Packs <home>/<dir> for each declared tool dir into <data>/profiles/<name>/tool.squashfs (atomically, via a .tmp +
// rename). No-op when built without squashfs or when nothing to pack. Throws Error with what to install/do on failure.
void build_tool_image(const Paths& paths, const std::string& profile_name, const fs::path& home,
                      const Strings& tool_dirs);

// RAII host-side FUSE mount of the image at `mnt` (squashfuse), unmounted in the destructor (fusermount, umount as
// fallback). Constructing throws Error on a missing image or a failed mount: a sandbox never silently runs without
// the tool it was built for.
class ToolMount {
public:
    ToolMount() = default;
    ToolMount(const fs::path& image, const fs::path& mnt);
    ~ToolMount();
    ToolMount(const ToolMount&) = delete;
    ToolMount& operator=(const ToolMount&) = delete;
    const fs::path& mount_point() const { return mnt_; }
private:
    fs::path mnt_;
};

}  // namespace hf

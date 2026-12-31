// holdfast - shared read-only outputs of `shared = yes` recipes (built from data/recipe/NAME.profile)
//
// A shared recipe publishes a directory under <data>/artifacts/<name>/ built once in a clean sandbox of the recipe's
// own bundle userland, then shared read-only with every profile that lists it under `[recipes] use = NAME` (mounted at
// /artifacts/NAME). Builds write under $ARTIFACT_DIR (the sandbox's ~/artifact); only that directory is published.
#pragma once
#include "core/datadefs.hpp"
#include "core/paths.hpp"
#include "core/profile.hpp"

namespace hf {

// <data>/artifacts/<name>: the published read-only directory (empty/absent until built).
fs::path artifact_dir(const Paths& paths, const std::string& name);

// Marker file inside the published directory; its content is artifact_stamp().
inline constexpr const char* kArtifactStamp = ".holdfast-artifact";

// A recipe change or a change to its build OS (release/URL/packages) invalidates the shared output.
std::string artifact_stamp(const Recipe& a);                 // uses a.os_spec (filled by resolve_profile_data)
std::string artifact_stamp(const Recipe& a, const OsDef& o);

// Makes every shared (`shared = yes`) recipe of `p` ready: missing outputs are built in sandboxes, a changed recipe/OS
// is an error unless `refresh` (then it is rebuilt; unchanged outputs are left alone). A persistent package/download
// cache lives under `<data>/cache/artifacts/<name>/` and survives rebuilds when the recipe says `cache = yes`. A failed
// build keeps `<data>/artifacts/.build/<name>/` so a retry with the same recipe reuses partial checkouts/build trees;
// `refresh` or a changed stamp discards that scratch. dry = true (print/check) never builds: it fails closed on a
// missing or stale output, and verifies the published stamp matches the current recipe/OS.
void artifact_ensure(const Profile& p, const User& u, const Paths& paths, bool refresh, bool dry);

// Explicitly mark an existing <data>/artifacts/<name> directory as built by the current shared recipe/OS (for example
// after restoring a backup or downloading its files yourself). Refuses a missing/empty directory, a live build, or a
// local (`shared = no`) recipe; does not run the recipe. Returns the artifact directory.
fs::path artifact_adopt(const std::string& name, const User& u, const Paths& paths, const Strings& roots);

// Force-run one shared recipe now, discarding its build scratch but keeping its persistent /cache, and atomically
// replace the published output and stamp (this also overrides a previous adopt). Returns the artifact directory.
fs::path artifact_rebuild(const std::string& name, const User& u, const Paths& paths, const Strings& roots);

}  // namespace hf

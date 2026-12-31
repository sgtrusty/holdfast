// holdfast - reusable read-only data artifacts (data/artifact/NAME.profile)
//
// An artifact is a directory under <data>/artifacts/<name>/ built once in a clean sandbox of the recipe's own bundle
// userland, then shared read-only with every profile that says `[artifacts] use = NAME` (mounted at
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

// A recipe change or a change to its build OS (release/URL/packages) invalidates the artifact.
std::string artifact_stamp(const ArtifactRecipe& a);                 // uses a.os_spec (filled by resolve_profile_data)
std::string artifact_stamp(const ArtifactRecipe& a, const OsDef& o);

// Makes every `[artifacts] use` of `p` ready: missing artifacts are built in sandboxes, a changed recipe/OS is an
// error unless `refresh` (then it is rebuilt). A failed build keeps `<data>/artifacts/.build/<name>/` so a retry with
// the same recipe reuses partial downloads/venvs/build caches; `refresh` or a changed stamp discards it.
// dry = true (print/check) never builds: it fails closed on a missing or stale artifact, and verifies the published
// stamp matches the current recipe/OS.
void artifact_ensure(const Profile& p, const User& u, const Paths& paths, bool refresh, bool dry);

}  // namespace hf

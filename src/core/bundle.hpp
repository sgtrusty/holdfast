// holdfast - "bundle" userland: a private Alpine or Debian rootfs, shared by every profile that names the same `os`
//
// There is no bundle command. Running a bundle profile sets the userland up on first use, and everything that
// touches the downloaded bytes (fetch, hash check, extraction, cleanup, `apk add`/`apt-get`, your local data/recipe
// recipes) runs inside sandboxes. The result is plain folders under the data dir (<data>/bundles/<os>/,
// <data>/profiles/<name>/) that you can open, edit or delete yourself.
#pragma once
#include "core/launch.hpp"
#include "core/paths.hpp"

namespace hf {

struct OsDef;

std::string alpine_arch();
std::string bundle_spec(const Profile& p);   // what must match for profiles that share an os: release or URL, sha256, packages
std::string bundle_spec(const OsDef& o);     // the same, from a data/os definition (for artifact stamps)

struct UserlandTarball { std::string url, name, sha256, cache_dir; };   // name: the file under <data>/cache/<cache_dir>/<arch>/
UserlandTarball userland_tarball(const Profile& p);                      // throws on a definition that cannot be fetched
const char* package_manager(const Profile& p);                           // "apk" or "apt"
// Shell lines installing `packages` (each quoted) in the writable install sandbox.
std::string package_install_script(const Profile& p, const Strings& packages);
std::string local_recipe_stamp(const Profile& p, const Recipe& d);   // recorded per profile and local recipe once it ran

// For a `packages` recipe: what installing into `installed` changed over `base`, written to `delta_root` in overlayfs
// upper-dir form (new and changed entries; a 0:0 character device for each removal). plan.cpp stacks it over the
// shared userland read-only. Throws on anything a layer cannot express.
void write_delta(const fs::path& base, const fs::path& installed, const fs::path& delta_root);

// A local recipe (shared = no) is an ordinary run of the profile that uses it: same userland (read-only), same
// persistent $HOME, same fake identity (your uid, not root), same seccomp filter and terminal filter, all produced by
// the normal profile code. What differs is exactly this, and nothing is added behind your back:
//   network = the recipe's [network] mode (none if it says nothing), not the profile's own
//   command = the recipe's script (passed through RunOptions by bundle_ensure)
//   no working tree, display, audio, clipboard, wm or nested recipes: an install step needs none of them
Profile local_recipe_profile(const Profile& p, const Recipe& d);
bool bundle_installed(const Paths& paths);
// Fail closed: the installed userland must have been built from exactly this profile's data/os definition (and the
// tarball it pins, if any). Throws Error telling you to re-run with --refresh otherwise.
void bundle_verify(const Profile& p, const Paths& paths);

// Makes the userland and the profile's local recipes (shared = no) ready for `run`, doing only what is out of date:
//   userland missing          -> download, verify, extract (sandboxed), then install the os packages (sandboxed)
//   definition changed        -> error; `refresh` (holdfast run --refresh) rebuilds it, discarding changes made inside
//   local recipe not installed -> run its recipe (sandboxed, writable userland, persistent $HOME, network via pasta)
//   local recipe changed      -> error; `refresh` runs every local recipe again
// dry = true (print/check) never downloads or installs: it only verifies what exists.
void bundle_ensure(const Profile& p, const User& u, const Paths& paths, bool refresh, bool dry);

}  // namespace hf

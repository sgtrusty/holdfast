// holdfast - `holdfast desktop`: application-menu entries for profiles that opt in with `[desktop] launcher = yes`
#pragma once
#include "core/profile.hpp"

namespace hf {

// The text of the .desktop file for one profile, running `exe run NAME`. Pure (no I/O) so it can be tested. Throws
// Error if the profile did not opt in, or if `exe` or the name could not be put into an Exec= line safely.
// `icon` is the absolute path of the resolved data/icon file ("" = none).
std::string render_desktop(const Profile& p, const std::string& exe, const std::string& icon = "");

// The directory the entries go to: $XDG_DATA_HOME/applications (when set, absolute and not root) or
// <home>/.local/share/applications.
fs::path desktop_dir(const std::string& home);

// `holdfast desktop [install|remove]`: no argument lists what `install` would write (stdout is data: NAME, title,
// file); `install` writes holdfast-NAME.desktop for every opted-in profile and removes entries of profiles that no
// longer opt in; `remove` deletes every entry holdfast wrote. Only files carrying holdfast's marker line are touched.
int cmd_desktop(const Strings& args);

}  // namespace hf

# Host Lapce editor: the binary and libraries come from the host read-only, offline by default,
# and the only project you can write to is the current directory.
#
#   cd ~/Projects/foo && holdfast run lapce            # offline editing
#   holdfast run --net=pasta lapce                      # plugin / language server downloads
#
# The tree is mounted at /shared with every .git READ-ONLY. There is no GPU device in the sandbox,
# so Lapce renders in software.
# Your host lapce config is not mounted; settings and plugins live in this profile's fake home.

[profile]
name        = lapce
description = Host Lapce editor, offline, .git read-only
mode        = host
# --wait keeps Lapce in the foreground: without it the launcher forks and exits, which ends the sandbox.
command     = lapce --wait /shared
hostname    = virtual-home-lapce
cwd         = ask             # confirm before mounting the current directory
new_session = yes

[bin]
# If your distro installs it under another name or outside PATH: allow = lapce=/absolute/path
allow = lapce git sh bash

[fs]
libs = full                   # the GUI stack is dlopen'ed, which a minimal lib list cannot see
ro_try = /usr/share/lapce
ro_try = /etc/fonts
ro_try = /usr/share/fonts
ro_try = /usr/share/fontconfig  # some distros symlink /etc/fonts/conf.d into here
ro_try = /usr/share/glib-2.0
ro_try = /usr/share/icons/hicolor
ro_try = /usr/share/icons/Adwaita
ro_try = /usr/share/mime
ro_try = /usr/share/X11/xkb   # keyboard layouts
ro_try = /usr/share/X11/locale # Compose tables (dead keys, accents)
# Driver manifests: without them EGL/Vulkan find no driver at all, not even Mesa's software one, and Lapce panics.
ro_try = /usr/share/glvnd
ro_try = /usr/share/vulkan
ro_try = /usr/share/drirc.d

[home]
user = lapce

[env]
set  = SHELL=/usr/bin/bash    # for the integrated terminal

[network]
mode = none                   # override per run with --net=pasta

[display]
use = host                    # data/display/host.profile: Wayland if available, else X11
# WARNING: consent to share your real session (X11: it could see and drive all your windows).
allow_host = yes

[git]
protect = yes                 # set no if you want to stage/commit from inside Lapce

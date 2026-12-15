# Host LibreOffice: the install, its libraries and fonts come from the host read-only, offline,
# and the only files it can touch are the current directory.
#
#   cd ~/Documents/taxes && holdfast run libreoffice                  # start center
#   cd ~/Documents/taxes && holdfast run libreoffice -- /usr/lib/libreoffice/program/soffice --writer report.odt
#
# The directory is mounted at /shared. Open and save documents there; nothing else of your home is visible.
# Your host LibreOffice profile (~/.config/libreoffice) is not mounted: settings and recent files live in this
# profile's fake home. Documents can carry macros: they stay on the default security level here, and with no
# network a hostile document has nowhere to send what it reads from /shared.
#
# The launcher is called by absolute path, not through [bin]: soffice finds oosplash/sofficerc next to itself,
# which a copy bound at /usr/bin/soffice would not have. Fedora/openSUSE use /usr/lib64/libreoffice (see
# `command` below); an /opt install needs an `ro_try` for it as well.

[profile]
name        = libreoffice
description = Host LibreOffice, offline, only the current directory writable
mode        = host
# --norestore: no crash-recovery prompt from an earlier session; --nologo: skip the splash.
command     = /usr/lib/libreoffice/program/soffice --norestore --nologo
hostname    = virtual-home-libreoffice
cwd         = ask             # confirm before mounting the current directory
new_session = yes

[bin]
# soffice is a /bin/sh script that calls these; java/python helpers are not provided (no Java macros, no scripting).
allow = sh bash sed grep cat uname dirname basename readlink mkdir rm ls id

[fs]
libs = full                   # the UI toolkit and filters are dlopen'ed, which a minimal lib list cannot see
ro_try = /usr/lib/libreoffice
ro_try = /usr/lib64/libreoffice
ro_try = /etc/libreoffice
ro_try = /usr/share/libreoffice
ro_try = /usr/share/hunspell  # spell check dictionaries
ro_try = /usr/share/myspell
ro_try = /usr/share/hyphen
ro_try = /usr/share/mythes    # thesaurus
ro_try = /etc/fonts
ro_try = /usr/share/fonts
ro_try = /usr/share/fontconfig
ro_try = /usr/share/glib-2.0
ro_try = /usr/share/icons/hicolor
ro_try = /usr/share/icons/Adwaita
ro_try = /usr/share/mime
ro_try = /usr/share/X11/xkb   # keyboard layouts
ro_try = /usr/share/X11/locale # Compose tables (dead keys, accents)
ro_try = /usr/share/glvnd     # EGL/Vulkan driver manifests, so rendering falls back to software
ro_try = /usr/share/vulkan
ro_try = /usr/share/drirc.d

[home]
user = sandbox

[env]
set  = LANG=C.UTF-8
set  = NO_AT_BRIDGE=1

[network]
mode = none

[display]
use = host                    # data/display/host.profile: Wayland if available, else X11
# WARNING: consent to share your real session (X11: it could see and drive all your windows).
allow_host = yes

[git]
protect = yes

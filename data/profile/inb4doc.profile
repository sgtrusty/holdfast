# inb4doc editor (github.com/10per5/inb4doc): the latest prebuilt musl release image, in a private Alpine GUI userland.
# Qt6 WebEngine comes from data/recipe/inb4doc-qt.profile (a package layer over alpine-3.24-gui); the app itself is
# downloaded by data/recipe/inb4doc.profile into $HOME/.local/opt/inb4doc.
#
#   holdfast run inb4doc                  # opens the editor in a window; works on a project dir if you confirm the mount
#   holdfast run --refresh inb4doc        # re-install: pick up a newer release
#   holdfast run inb4doc -- sh            # a shell in the same sandbox instead
#
# It uses your real desktop session (Wayland first, else X11): consent is `allow_host = yes` below. For a private nested
# X11 window instead, use `x11-xephyr-i3` and drop allow_host. No sound, no clipboard, network only for the editor's
# own needs (none by default).
#
# NOT verified: I have not run this. Qt WebEngine runs a Chromium sandbox of its own, which cannot nest inside
# bwrap's user namespace, so QTWEBENGINE_DISABLE_SANDBOX=1 is set below (the bwrap sandbox is the boundary here).
# If the window stays blank, try QT_QUICK_BACKEND=software or a missing package; `-- sh` then run `inb4doc` to see errors.

[profile]
name        = inb4doc
description = inb4doc editor (latest musl release image) in a private Alpine GUI userland, host display
mode        = bundle
os          = alpine-3.24-gui
command     = inb4doc --editor-root /home/sandbox/.local/opt/inb4doc/editor
hostname    = localhost
cwd         = ask
new_session = yes

[recipes]
use = inb4doc-qt inb4doc

[home]
user = sandbox
dirs = .local/share/inb4doc-data .config .cache Documents

[env]
set  = QTWEBENGINE_DISABLE_SANDBOX=1
set  = QT_QPA_PLATFORM=wayland;xcb
set  = NO_AT_BRIDGE=1
# The sandbox has no GPU (no /dev/dri), so Chromium's hardware path aborts at start (exit 134). Render in software.
set  = QTWEBENGINE_CHROMIUM_FLAGS=--disable-gpu --disable-gpu-compositing --disable-vulkan
set  = QT_QUICK_BACKEND=software
set  = LIBGL_ALWAYS_SOFTWARE=1
pass = LANG

[network]
mode = none                   # an offline editor; override per run with --net=pasta

[display]
use = host                    # data/display/host.profile: Wayland if available, else X11
allow_host = yes              # consent: shares your real session

[desktop]
launcher = yes
open_mount = dir
# Markdown files open in it from the file manager ("Open With"). Without a mime the entry has no %f, and some launchers
# then append the file anyway, which holdfast rejects ("expected exactly one PROFILE").
mime     = text/markdown
title    = Holdfast: inb4doc
# icon defaults to data/icon/holdfast.svg (holdfast's own); set `icon = NAME` to use another file from data/icon

[git]
protect = yes

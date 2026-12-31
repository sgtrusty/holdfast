# Pale Moon in a private Debian userland, in its own nested X window.
#
#   holdfast run palemoon
#   holdfast run palemoon@NAME        # a separate identity (own $HOME); a new one is copied from plain `palemoon`
#
# Pale Moon speaks X11 only, so it gets a private Xephyr server with i3 (your host needs Xephyr installed) rather
# than your real session. i3 may offer to write a config on the first run; either answer is fine.
# Its engine is older than current Firefox: heavy web apps (Discord and the like) may not work, use waterfox there.
[profile]
name        = palemoon
description = Pale Moon in a private Debian userland, nested X11 window
mode        = bundle
os          = debian-13-gui
command     = palemoon --no-remote
hostname    = localhost
cwd         = none
new_session = yes

[home]
user = sandbox
dirs = Downloads

[env]
set  = LANG=C.UTF-8
set  = NO_AT_BRIDGE=1

[network]
mode = pasta

[display]
use = x11-xephyr-i3           # data/display/: private Xephyr window with the i3 window manager

[audio]
# WARNING: your HOST's sound server, which also gives MICROPHONE access to everything in the sandbox.
mode = pulse

[recipes]
use = palemoon

[git]
protect = yes

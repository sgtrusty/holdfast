# Waterfox in a private Debian userland. One profile, one identity per instance:
#
#   holdfast run waterfox@work        # email, work
#   holdfast run waterfox@fun         # Discord, video, entertainment
#
# Each instance has its own $HOME (logins, history, extensions, downloads) under
# <data>/profiles/waterfox/instances/NAME/, and several can run at once. The names are yours; nothing declares them.
# CAREFUL: a NEW instance starts as a copy of the plain `holdfast run waterfox` home, logins included, if you ever
# ran that. Always give a name if your instances must stay unrelated.
#
# The browser uses your real desktop session (Wayland first, else X11: see [display]). Webcam and screen sharing are
# on for video calls in waterfox@work only (`instances` below). Sound and microphone are on in EVERY instance.
[profile]
name        = waterfox
description = Waterfox in a private Debian userland; run as waterfox@work, waterfox@fun, ...
mode        = bundle
os          = debian-13-gui
command     = waterfox --no-remote
hostname    = localhost
cwd         = none            # a browser needs no project directory
new_session = yes

[home]
user = sandbox
dirs = Downloads              # <data>/profiles/waterfox/instances/NAME/home/Downloads on your host

[env]
set  = LANG=C.UTF-8           # the userland generates no other locales
set  = NO_AT_BRIDGE=1         # no accessibility bus in the sandbox

[network]
mode = pasta

[display]
use = host                    # data/display/host.profile
# WARNING: consent to share your real session. On X11 the browser could see and drive all your windows; use
# x11-xephyr-i3 (remove allow_host, set [screencast] to none) for a private window instead.
allow_host = yes

[audio]
# WARNING: your HOST's sound server, which also gives MICROPHONE access to everything in the sandbox, in EVERY
# instance. Set to none if no instance should have sound or a microphone.
mode = pulse

[camera]
# WARNING: every process in the sandbox can switch your webcam on. Cameras plugged in after the start are not seen.
mode = v4l2
instances = work

[screencast]
# Screen sharing on Wayland, through your desktop's portal: it asks you what to share. Your host needs
# xdg-dbus-proxy, PipeWire and xdg-desktop-portal with the backend for your compositor. Only the portal's ScreenCast
# calls pass; the rest of your session bus stays out of reach. (On an X11 session capture already works through X.)
mode = portal
instances = work

[recipes]
use = waterfox

[git]
protect = yes

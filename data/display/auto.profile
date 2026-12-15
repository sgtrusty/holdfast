# Follow the session: your Wayland compositor when one is running (needs `allow_host = yes` in the sandbox profile, since that
# shares your real session), otherwise a private Xephyr server with the i3 window manager. The X11 keys below configure only the
# X11 branch; Wayland needs no window manager, cookie or size.
[display]
description = your Wayland compositor on Wayland, private Xephyr + i3 on X11
server = auto
size = 1920x1280
xauth = yes
wm = i3

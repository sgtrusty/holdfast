# Transmission and its app-specific packages, installed as a LAYER over the shared GUI userland
# (data/os/alpine-3.24-gui.profile) — never on the host, never in the shared alpine-3.24-dev base,
# and never by modifying the shared userland itself.
#
# `packages` mode: holdfast installs these with apk into a throwaway COPY of the userland (writable,
# userns-root, pasta — the same install sandbox as the os packages, still no host root), then keeps
# the files that changed as a read-only layer mounted over the userland on every run. The stamp also
# covers the os spec, so a changed data/os file or recipe needs `holdfast run --refresh transmission-vpn`.
#
# transmission-gtk is the GTK4 GUI (the profile's default command; Alpine builds Transmission 4.x with
# GTK4 on musl). The cli/daemon/remote binaries ride along so a `-- transmission-cli ...` override or a
# `--debug` shell can drive the same config and downloads without another install. i3wm provides the
# `i3` binary the auto display's nested-Xephyr (X11) branch starts inside the sandbox; unused on Wayland.
[recipe]
shared = no
description = Transmission (GTK4 GUI plus cli/daemon/remote) and i3 for the nested-X11 display branch
os = alpine-3.24-gui
packages = transmission-gtk transmission-cli transmission-daemon transmission-remote i3wm

[network]
mode = pasta

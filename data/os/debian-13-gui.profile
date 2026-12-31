# One Debian (glibc) userland for GUI apps that only ship glibc builds, shared by every profile with
# `os = debian-13-gui` (<data>/bundles/debian-13-gui/rootfs). The apps themselves are not here: each is a data/recipe
# recipe that installs the official build into the profile's $HOME (waterfox, palemoon, freetube, dbeaver).
# Use an alpine-* os for anything Alpine packages; this one exists for what it cannot run (musl).
#
# Updates: `holdfast run --refresh PROFILE` rebuilds only when this file changed. To pick up Debian security updates
# for the libraries without editing it, delete <data>/bundles/debian-13-gui and run any of its profiles.
[os]
kind = bundle
description = Debian 13 slim GUI platform (glibc, GTK3, audio, fonts, i3)
# The official debian:trixie-slim root filesystem (debuerreotype), addressed by git commit and pinned by hash.
# x86_64 only. About 30 MB to download; the packages below add roughly 600 MB once installed.
debian_url = https://raw.githubusercontent.com/debuerreotype/docker-debian-artifacts/865e49bb5782df1fa4b4c4d8d474e3583b67bfda/trixie/slim/oci/blobs/rootfs.tar.gz
debian_sha256 = 40748add9f4f6f944f334cbfc286590d6e93f60fb06f6ee7ffa1b894080ad861
# Fetching and unpacking the recipes' downloads.
packages = ca-certificates curl unzip xz-utils bzip2
# GTK3 and what Firefox-family browsers and Electron link against. dbus-x11 is listed so that apt satisfies GTK's
# session-bus dependency with it instead of pulling in systemd.
packages = dbus-x11 libgtk-3-0t64 libdbus-glib-1-2 libx11-xcb1 libxt6t64 libxtst6 libnss3 libgbm1 librsvg2-common
# Sound (PulseAudio client, also for PipeWire hosts) and H.264/AAC playback in the browsers.
packages = libasound2t64 libpulse0 libavcodec61
# The PipeWire client side of screen sharing ([screencast] mode = portal). pipewire-bin carries client.conf and the
# client modules that the library alone does not pull in; its daemons are never started.
packages = pipewire-bin
# Window manager for profiles on the private X display (data/display/x11-xephyr-i3.profile).
packages = i3-wm
packages = adwaita-icon-theme fonts-liberation fonts-dejavu-core fonts-noto-color-emoji

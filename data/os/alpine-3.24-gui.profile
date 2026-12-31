# One Alpine userland for GUI apps, shared by every profile with `os = alpine-3.24-gui`
# (<data>/bundles/alpine-3.24-gui/rootfs). Everything that defines the userland lives here and
# nowhere else: change a package or the pinned release once, then `holdfast run --refresh PROFILE`
# rebuilds it. Profiles keep their own install steps (data/recipe) for what is app-specific.
#
# This is deliberately NOT alpine-3.24-dev: the base OS stays a minimal toolchain userland. The GUI
# platform (GTK4, libadwaita, Clapper libs, GStreamer, Mesa, fonts) is sandbox-only: it is installed
# by apk into this bundle's rootfs, never on the host, never into the shared dev userland.
#
# A concrete app (Pipeline, ...) is a `packages` dep (data/recipe/pipeline.profile): its packages are
# installed into a COPY of this userland and kept as a read-only layer over it, so this shared file
# never grows app-specific packages.
#
# `packages` are installed with apk in the one special sandbox: writable rootfs, userns-root,
# network via pasta.
[os]
kind = bundle
description = Alpine 3.24 GUI platform (GTK4, libadwaita, Clapper libs, GStreamer, Mesa, fonts)
# Exact release + pinned hash: nothing moves under you (latest-stable and branch names are moving targets).
# Same minirootfs tarball as alpine-3.24-dev; only the packages installed afterwards differ.
alpine_version = 3.24.3
alpine_sha256 = f8e1cafba9b1b283b5d30d06f9885c8d2bc161ffe9083ade8e2e157813a53407
# clapper-libs brings libclapper(-gtk) and the Clapper GStreamer plugin; the app's own enhancers are
# pulled by the app package in data/recipe/pipeline.profile.
# gst-plugins-{base,good}: the format/codec platform Clapper loads at run time.
# mesa + mesa-dri-gallium: llvmpipe so GTK4/Clapper can render without a GPU.
# adwaita-icon-theme, ttf-liberation, fontconfig: a GUI app needs icons and fonts to be usable.
packages = ca-certificates gtk4.0 libadwaita clapper-libs gst-plugins-base gst-plugins-good mesa mesa-dri-gallium adwaita-icon-theme ttf-liberation fontconfig

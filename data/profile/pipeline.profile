# Pipeline (formerly Tubefeeder): watch YouTube and PeerTube videos.
# Replaces: running tubefeeder on the host.
#
#   holdfast run pipeline
#   holdfast run --net=none pipeline      # offline (local data only)
#
# Pipeline and every GUI dependency (GTK4, libadwaita, Clapper, GStreamer, PipeWire client, Mesa)
# live in this profile's private Alpine userland: data/os/alpine-3.24-gui.profile is the shared GUI
# platform and data/recipe/pipeline.profile layers the app + its codecs on top (packages mode). Nothing
# is installed on your host, the shared alpine-3.24-dev base is untouched, and the shared GUI
# userland itself is never modified.
#
# The player uses your real desktop session and is Wayland-first: the host display picks
# WAYLAND_DISPLAY when it is set and falls back to X11, and GDK_BACKEND spells that order out so
# GTK does not choose differently. A host display is consent-based (see [display]); for a private
# nested X11 window instead, use `x11-xephyr-i3` and drop `allow_host` (that is X11 only).

[profile]
name        = pipeline
description = Pipeline (tubefeeder) video player in a private Alpine userland, host display (Wayland first)
mode        = bundle
os          = alpine-3.24-gui
command     = tubefeeder
hostname    = localhost
cwd         = none            # a media app needs no project directory
new_session = yes

[home]
user = sandbox
# Pipeline keeps its database, cached thumbnails and downloaded videos in the profile's persistent
# fake home, never in your real ~:
#   <data>/profiles/pipeline/home/.local/share/tubefeeder   (db + rustypipe)
#   <data>/profiles/pipeline/home/Downloads                 (saved videos)
dirs = .local/share/tubefeeder .cache/tubefeeder .config/glib-2.0 Downloads

[env]
# Wayland first, X11 as the fallback (GDK tries the list in order).
set  = GDK_BACKEND=wayland,x11
# No D-Bus session in the sandbox: keep GSettings out of dconf and in the fake home.
set  = GSETTINGS_BACKEND=keyfile
# No accessibility bus either, so GTK falls back to its test backend, which crashes on screen-reader
# announcements (GTK 4.22, opening Search). Turn the accessibility backend off.
set  = GTK_A11Y=none
# Clapper's video-sink importers link against the sink plugin, which sits in the GStreamer plugin folder. musl only
# finds it by name on the library path (glibc would reuse the copy already loaded). Without this: no video.
set  = LD_LIBRARY_PATH=/usr/lib/gstreamer-1.0
pass = LANG

[network]
mode = pasta                  # fetch feeds/videos; override per run with --net=none

[display]
use = host                    # data/display/host.profile: Wayland if available, else X11
allow_host = yes              # consent: shares your real session (see the comment above)

[audio]
# The sandbox has no sound server of its own; this is your HOST's, through its PulseAudio socket (pipewire-pulse on a
# PipeWire host). Not `pipewire`: GStreamer's automatic sink never picks the PipeWire element, and then plays into
# nothing without an error.
# WARNING: audio also exposes your microphone to everything in the sandbox.
mode = pulse

[recipes]
# data/recipe/pipeline.profile: `packages` mode installs pipeline + yt-dlp + the extra GStreamer/PipeWire
# plugins into a copy of the userland and mounts the diff read-only over it (first run, and again
# after `holdfast run --refresh pipeline`).
use = pipeline

[git]
protect = yes

# Pipeline (formerly Tubefeeder) and its app-specific packages, installed as a LAYER over the shared
# GUI userland (data/os/alpine-3.24-gui.profile) — never on the host, never in the shared
# alpine-3.24-dev base, and never by modifying the shared userland itself.
#
# `packages` mode: holdfast installs these with apk into a throwaway COPY of the userland (writable,
# userns-root, pasta — the same install sandbox as the os packages, still no host root), then keeps
# the files that changed as a read-only layer mounted over the userland on every run. The stamp also
# covers the os spec, so a changed data/os file or recipe needs `holdfast run --refresh pipeline`.
#
# pipeline pulls GTK4/libadwaita/Clapper/glycin transitively (the platform provides those as os
# packages). yt-dlp pulls ffmpeg + python3. gst-plugins-bad adds HLS/DASH; gst-plugin-pipewire is the
# PipeWire sink used by [audio] mode = pipewire.
# libpeas2-python3 is the loader for Clapper's Python enhancer plugins; no package depends on it, so it is listed here.
[dep]
description = Pipeline (tubefeeder), yt-dlp and the app-specific GStreamer/PipeWire plugins
os = alpine-3.24-gui
packages = pipeline libpeas2-python3 yt-dlp gst-plugins-bad gst-plugin-pipewire

[network]
mode = pasta

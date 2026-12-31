# Qt6 WebEngine, the platform inb4doc-gui links against (libQt6WebEngineWidgets/Core, Widgets, Network...), as a package
# layer over the shared GUI userland (data/os/alpine-3.24-gui.profile).
# Listed before `inb4doc` in the profile's [recipes] so the layer exists when that recipe runs.
[recipe]
shared = no
description = Qt6 WebEngine runtime for the inb4doc GUI
os = alpine-3.24-gui
packages = qt6-qtwebengine

[network]
mode = pasta

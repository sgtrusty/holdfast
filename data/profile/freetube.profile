# FreeTube (private YouTube client) in a private Debian userland.
#
#   holdfast run freetube
#   holdfast run freetube@NAME        # separate subscriptions/history; a new one is copied from plain `freetube`
#
# --no-sandbox: Electron's own sandbox needs nested user namespaces, which holdfast forbids (disable_userns, the
# default). holdfast is the isolation layer, so code that breaks out of a FreeTube renderer reaches everything this
# sandbox has: FreeTube's own data, the network, your display session and the sound server (microphone).
[profile]
name        = freetube
description = FreeTube video client in a private Debian userland
mode        = bundle
os          = debian-13-gui
command     = freetube --no-sandbox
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
use = host                    # data/display/host.profile: Wayland if available, else X11
# WARNING: consent to share your real session (X11: it could see and drive all your windows).
allow_host = yes

[audio]
# WARNING: your HOST's sound server, which also gives MICROPHONE access to everything in the sandbox.
mode = pulse

[recipes]
use = freetube

[git]
protect = yes

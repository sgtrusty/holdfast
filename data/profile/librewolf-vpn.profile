# LibreWolf, amnesic, ALL traffic forced through a WireGuard VPN tunnel inside a network namespace with a fail-closed kill
# switch. On a Wayland session it runs natively on your compositor; on X11 it gets its own nested Xephyr server with i3.
# Replaces: run-ivpn-librewolf.sh
#
#   holdfast run librewolf-vpn
#   holdfast net-test librewolf-vpn      # verify the kill switch once after setup

# Startup messages you will see and can ignore:
#   Sandbox: CanCreateUserNamespace() ... ENOSPC   nested user namespaces are forbidden on purpose (see disable_userns below)
#   Failed to create DBus proxy for org.a11y.Bus  there is deliberately no /etc/machine-id (a stable host identifier); without it
#                                                 GLib/DBus cannot start the accessibility bus, so screen-reader support is off
#   Could not load a pixbuf from icon theme        only the minimal Adwaita/hicolor icon sets are mounted; some icons are missing
#   Lockstore error: DEK not found ... httpcache   LibreWolf looks for a cache encryption key that does not exist in the fresh,
#                                                  tmpfs-only profile; the cache disappears on exit anyway
[profile]
name        = librewolf-vpn
description = Amnesic LibreWolf behind a WireGuard VPN (netns + kill switch; native Wayland or nested Xephyr)
mode        = host
command     = librewolf --no-remote --profile /tmp/lw
hostname    = localhost
cwd         = none            # a browser needs no project directory
# Browsers are GUI apps with no tty: new-session is harmless and keeps TIOCSTI closed.
new_session = yes
# Nested user namespaces are forbidden here (disable_userns, the default): this sandbox is the isolation layer, LibreWolf does not
# get to build another one out of namespaces. It runs WITHOUT its namespace layer (and keeps its seccomp filter), and prints one
# harmless line about it at startup: "Sandbox: CanCreateUserNamespace() clone() failure: ENOSPC".

[bin]
# Host binaries that exist inside the sandbox. Nothing else is executable.
allow = librewolf i3 sh

[fs]
# A browser dlopens graphics/audio/GTK plugins that cannot be derived from ELF headers.
libs = full
# Browser runtime data. Missing paths are skipped silently (ro_try).
ro_try = /usr/lib/librewolf
ro_try = /usr/share/librewolf
ro_try = /usr/share/glib-2.0
ro_try = /usr/share/icons/hicolor
ro_try = /usr/share/icons/Adwaita
ro_try = /usr/share/mime
ro_try = /etc/fonts
ro_try = /etc/i3                # i3 refuses to start without a config; the distro default is enough here
tmpfs  = /tmp/lw              # ephemeral profile: gone when the sandbox exits

[home]
user = browser

[env]
# On Wayland the display backend sets MOZ_ENABLE_WAYLAND=1 (native Wayland); on the nested X11 branch no Wayland socket is
# bound, so LibreWolf stays on X11. Do not pin it here: the same profile serves both sessions.
# Optional and purely cosmetic: uncomment to silence that one startup line. It tells Firefox "no user namespaces here" so it skips
# its failing clone() probe (a cache variable in security/sandbox/linux/SandboxInfo.cpp). The sandbox behaves identically either way.
# set  = MOZ_ASSUME_USER_NS=0
pass = LANG

[network]
mode      = wireguard
# Download a WireGuard config from your VPN provider. Must contain exactly one
# Endpoint, as an IPv4 literal, and no PostUp/PreUp hooks (holdfast rejects those).
# Resolve the server once on this host, then put the address in Endpoint:
#   getent ahostsv4 vpn.example.com | awk 'NR==1{print $1}'
#   Endpoint = 203.0.113.10:51820
wg_conf   = $HOME/.config/holdfast/wireguard.conf
verify    = yes

[display]
# data/display/auto.profile: native Wayland when your session is Wayland, a private Xephyr + i3 window on X11.
# WARNING: the Wayland branch shares your real compositor (it may offer the sandbox privileged extensions such as screen
# capture or virtual input); on X11 the nested server stays private. Consent is required because auto can choose the host.
use = auto
allow_host = yes

[fonts]
# Only these families are visible (reduces font fingerprinting). If neither is installed, use the fonts this
# host does have instead of refusing to start; remove `fallback = any` (or install the families) for the smaller set.
allow = liberation dejavu
fallback = any

[audio]
# WARNING: pulse also exposes your microphone to everything in the sandbox.
mode = none

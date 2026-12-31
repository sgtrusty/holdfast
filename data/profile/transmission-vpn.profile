# Transmission (GTK4), ALL traffic forced through a WireGuard VPN tunnel inside a network namespace
# with a fail-closed kill switch: trackers and peers only ever see the VPN address, never your host IP.
# The GUI, its session and the downloaded files live in this profile's private Alpine (musl) userland
# and fake $HOME; nothing is installed on your host (shared GUI platform in
# data/os/alpine-3.24-gui.profile, app layer in data/recipe/transmission.profile — like pipeline).
# On a Wayland session it runs natively on your compositor; on X11 it gets its own nested Xephyr
# server with i3 (Xephyr must be installed on the host for that branch).
#
#   holdfast run transmission-vpn
#   holdfast net-test transmission-vpn        # verify the kill switch once after setup
#   holdfast run transmission-vpn -- transmission-cli --help
#                                              # headless one-shot mode in the same sandbox/config
#
# Downloads land in ~/Downloads inside the fake home — the directory `holdfast path transmission-vpn`
# prints. Copy .torrent files there (or paste a magnet link in the GUI); your real ~/Downloads is
# never touched. Settings/session persist in ~/.config/transmission inside that fake home.
#
# You may see and can ignore:
#   D-Bus errors            there is deliberately no session bus in the sandbox (notifications/a11y stay off)
#   UPnP/NAT-PMP failures   there is no router to map a port on inside the tunnel namespace; switch
#                           "Map port using UPnP or NAT-PMP" off in Preferences > Network to silence it.
#                           To accept inbound peer connections, get a forwarded port from your VPN provider and put it
#                           in Preferences > Network (Peer listening port); without forwarding, seeding
#                           relies on the outbound/uTP/DHT connections Transmission makes itself.
[profile]
name        = transmission-vpn
description = Transmission GTK client in a private Alpine userland, all traffic via a WireGuard VPN (netns + kill switch)
mode        = bundle
os          = alpine-3.24-gui
command     = transmission-gtk
hostname    = localhost
cwd         = none            # downloads go to the fake home (see above), not a mounted project tree
# GUI app with no tty: new-session is harmless and keeps TIOCSTI closed.
new_session = yes

[home]
user = sandbox
# Settings, resume data and downloads, persistent in the fake home:
#   <data>/profiles/transmission-vpn/home/.config/transmission   (settings.json, resume/, torrents/)
#   <data>/profiles/transmission-vpn/home/Downloads              (downloaded files)
dirs = Downloads .config/transmission .local/share/transmission .cache/transmission

[env]
# Wayland first, X11 as the fallback (GDK tries the list in order): on the nested-Xephyr branch no
# Wayland socket is bound, so GTK falls through to X11 by itself.
set  = GDK_BACKEND=wayland,x11
# No D-Bus session in the sandbox: keep GSettings out of dconf and in the fake home.
set  = GSETTINGS_BACKEND=keyfile
# GTK's built-in accessibility backend crashes on screen-reader announcements without an a11y bus.
set  = GTK_A11Y=none
pass = LANG

[network]
mode      = wireguard
# Download a WireGuard config from your VPN provider. Must contain exactly one
# Endpoint, as an IPv4 literal, and no PostUp/PreUp hooks (holdfast rejects those).
# Resolve the server once on this host, then put the address in Endpoint:
#   getent ahostsv4 vpn.example.com | awk 'NR==1{print $1}'
#   Endpoint = 203.0.113.10:51820
wg_conf   = $HOME/.config/holdfast/wireguard.conf   # same file as librewolf-vpn
verify    = yes

[display]
# data/display/auto.profile: native Wayland when your session is Wayland, a private Xephyr + i3
# window on X11 (i3 comes from the dep layer, transmission's i3wm package).
# WARNING: the Wayland branch shares your real compositor (it may offer the sandbox privileged
# extensions); on X11 the nested server stays private. Consent is required because auto can choose the host.
use = auto
allow_host = yes

[audio]
# A torrent client needs no sound — and no microphone.
mode = none

[recipes]
# data/recipe/transmission.profile: `packages` mode installs transmission-gtk (+ cli/daemon/remote)
# and i3wm into a copy of the userland and mounts the diff read-only over it (first run, and again
# after `holdfast run --refresh transmission-vpn`).
use = transmission

[git]
protect = yes

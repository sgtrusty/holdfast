# DBeaver Community database GUI in a private Debian (glibc) userland, with database CLI
# clients (psql, mariadb/mysql, redis-cli, sqlite3) available next to it.
#
#   holdfast run dbeaver                  # opens DBeaver; connections/credentials live in the fake home
#   holdfast run dbeaver -- psql --help   # a client from the same sandbox
#   holdfast run --refresh dbeaver        # re-install after editing a dep recipe
#
# DBeaver downloads JDBC drivers on first use (pasta allows internet, not your LAN).
# To reach a database on your LAN use `holdfast run --lan dbeaver`. For a database on the
# host's loopback, connect_ports below lets the sandbox connect out to exactly
# those TCP ports on 127.0.0.1 via pasta -T; `:R` (the default) is connect-only, never publish.
# `internet = no` additionally blocks internet and LAN for host-only operation.
# Connection profiles, saved passwords and downloaded drivers persist in the profile's
# fake home, never in your real ~/.local/share/DBeaverData or ~/.config/dbeaver.

[profile]
name        = dbeaver
description = DBeaver Community database GUI in a private Debian userland, with psql/mysql/redis-cli/sqlite3
mode        = bundle
os          = debian-13-gui
command     = dbeaver
hostname    = localhost
cwd         = none            # a database GUI needs no project directory
new_session = yes

[recipes]
# dbeaver-clients: packages layer with the CLI clients (no host install)
# dbeaver: official Linux build with its bundled JRE, unpacked into $HOME/.local/opt
use = dbeaver-clients dbeaver

[home]
user = sandbox
dirs = .local/share/DBeaverData .config/dbeaver .cache/dbeaver Downloads

[env]
set  = LANG=C.UTF-8           # the userland generates no other locales
set  = NO_AT_BRIDGE=1         # no accessibility bus in the sandbox
# Wayland first, X11 fallback for the Eclipse SWT/GTK3 toolkit.
set  = GDK_BACKEND=wayland,x11

[network]
mode = pasta                  # internet for DB servers and JDBC driver downloads; override with --net=none
connect_ports = 55432:R       # outbound to 127.0.0.1:55432 only (R = connect, no publish; default if no suffix)
# internet = no               # uncomment to block internet+LAN, leaving only connect_ports on host 127.0.0.1
# WARNING: the host service sees these connections as coming from 127.0.0.1, so a service
# that trusts localhost accepts the sandbox as local. List only ports you mean to expose.
# Also, anything in the sandbox can reach the database servers you can connect to and
# exfiltrate the credentials/queries stored in the sandbox. Restrict hosts with `allow` if needed.

[display]
use = host                    # data/display/host.profile: Wayland if available, else X11
# WARNING: consent to share your real session (on X11 it could see and drive all your windows).
allow_host = yes

[audio]
mode = none

[desktop]
launcher = yes
title    = Holdfast: DBeaver

[git]
protect = yes

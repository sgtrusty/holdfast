# Pale Moon, the official GTK3 Linux build, installed into the profile's $HOME. Version and hash are pinned and the
# built-in updater is off. To update: edit `ver` and `sum` below (upstream publishes a PGP signature, <tarball url>.sig:
# verify your download with it), then run `holdfast run --refresh palemoon[@NAME]` for each instance you use.
# The pin below is the hash of the 35.1.0 download over HTTPS; its PGP signature was NOT checked.
[recipe]
shared = no
tool = .local/opt .local/bin
description = Pale Moon 35.1.0 (official GTK3 build, pinned)
os = debian-13-gui
needs = curl sha256sum tar xz

[network]
mode = pasta

[build]
run = [ "$(uname -m)" = x86_64 ] || { echo "this recipe is x86_64 only" >&2; exit 1; }
run = ver=35.1.0
run = sum=f535ba10712eeb301f6f81c662ffeca21d21c854c54fe4308a53e3e5708ed290
run = tmp=$(mktemp -d)
run = curl -fsSL --proto =https --tlsv1.2 --retry 2 -o "$tmp/app.tar.xz" "https://rm-eu.palemoon.org/release/palemoon-$ver.linux-x86_64-gtk3.tar.xz"
run = echo "$sum  $tmp/app.tar.xz" | sha256sum -c -
run = rm -rf "$HOME/.local/opt/palemoon"
run = mkdir -p "$HOME/.local/opt" "$HOME/.local/bin"
run = tar -xJf "$tmp/app.tar.xz" -C "$HOME/.local/opt"
run = mkdir -p "$HOME/.local/opt/palemoon/defaults/pref"
run = printf '%s\n' 'pref("app.update.enabled", false);' > "$HOME/.local/opt/palemoon/defaults/pref/holdfast.js"
run = ln -sf ../opt/palemoon/palemoon "$HOME/.local/bin/palemoon"
run = rm -rf "$tmp"

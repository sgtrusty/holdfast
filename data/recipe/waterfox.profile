# Waterfox, the official Linux build, installed into the profile's $HOME. Version and hash are pinned and the built-in
# updater is off, so nothing changes under you. To update: edit `ver` and `sum` below (upstream publishes
# <tarball url>.sha512; take the sha256 of a download that matches it), then run `holdfast run --refresh waterfox@NAME`
# once for EACH instance you use. Browsers need security updates: check for new releases regularly.
[recipe]
shared = no
tool = .local/opt .local/bin
description = Waterfox 6.7.10 (official build, pinned)
os = debian-13-gui
needs = curl sha256sum tar bzip2

[network]
mode = pasta

[build]
run = [ "$(uname -m)" = x86_64 ] || { echo "this recipe is x86_64 only" >&2; exit 1; }
run = ver=6.7.10
run = sum=e22b00ec2c52b53d8d82791472a0e7d36c82ee8ef88f7aa6c112577453aaaeb7
run = tmp=$(mktemp -d)
run = curl -fsSL --proto =https --tlsv1.2 --retry 2 -o "$tmp/app.tar.bz2" "https://cdn.waterfox.com/waterfox/releases/$ver/Linux_x86_64/waterfox-$ver.tar.bz2"
run = echo "$sum  $tmp/app.tar.bz2" | sha256sum -c -
run = rm -rf "$HOME/.local/opt/waterfox"
run = mkdir -p "$HOME/.local/opt" "$HOME/.local/bin"
run = tar -xjf "$tmp/app.tar.bz2" -C "$HOME/.local/opt"
run = mkdir -p "$HOME/.local/opt/waterfox/distribution"
run = printf '%s\n' '{"policies":{"DisableAppUpdate":true}}' > "$HOME/.local/opt/waterfox/distribution/policies.json"
run = ln -sf ../opt/waterfox/waterfox "$HOME/.local/bin/waterfox"
run = rm -rf "$tmp"

# FreeTube, the official portable Linux build, installed into the profile's $HOME. Version and hash are pinned (the
# hash matches the digest GitHub publishes for the release asset). The portable build does not update itself.
# To update: edit `ver` and `sum` below, then `holdfast run --refresh freetube[@NAME]` for each instance you use.
[recipe]
shared = no
tool = .local/opt .local/bin
description = FreeTube 0.26.0 beta (official portable build, pinned)
os = debian-13-gui
needs = curl sha256sum unzip

[network]
mode = pasta

[build]
run = [ "$(uname -m)" = x86_64 ] || { echo "this recipe is x86_64 only" >&2; exit 1; }
run = ver=0.26.0-beta
run = sum=1fc96c7d3b7c7574e87f2549ba1686c3ddc04232f2ebae848be0b6763a6a741d
run = tmp=$(mktemp -d)
run = curl -fsSL --proto =https --tlsv1.2 --retry 2 -o "$tmp/app.zip" "https://github.com/FreeTubeApp/FreeTube/releases/download/v$ver/freetube-$ver-linux-x64-portable.zip"
run = echo "$sum  $tmp/app.zip" | sha256sum -c -
run = rm -rf "$HOME/.local/opt/freetube"
run = mkdir -p "$HOME/.local/opt/freetube" "$HOME/.local/bin"
run = unzip -q "$tmp/app.zip" -d "$HOME/.local/opt/freetube"
run = ln -sf ../opt/freetube/freetube "$HOME/.local/bin/freetube"
run = rm -rf "$tmp"

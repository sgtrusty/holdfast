# DBeaver Community, the official Linux x86_64 build, installed into the profile's $HOME.
# Version and hash are pinned (the digest is the sha256 GitHub publishes for the release
# asset). The build bundles its own JRE, so the userland needs no Java package.
# To update: edit `ver` and `sum` below, then `holdfast run --refresh dbeaver[@NAME]`.
[recipe]
shared = no
tool = .local/opt .local/bin
description = DBeaver Community 26.3.0 (official x86_64 build, pinned)
os = debian-13-gui
needs = curl tar sha256sum

[network]
mode = pasta

[build]
run = [ "$(uname -m)" = x86_64 ] || { echo "dbeaver: only the official x86_64 build is supported" >&2; exit 6; }
run = ver=26.3.0
run = sum=3d0653a4afbf0ffc7e7927ea793f1a59afb245c48702b5db757b83fd963a02d5
run = tmp=$(mktemp -d)
run = curl -fsSL --proto =https --tlsv1.2 --retry 2 -o "$tmp/dbeaver.tar.gz" "https://github.com/dbeaver/dbeaver/releases/download/$ver/dbeaver-ce-$ver-linux-x86_64.tar.gz"
run = echo "$sum  $tmp/dbeaver.tar.gz" | sha256sum -c -
run = rm -rf "$HOME/.local/opt/dbeaver"
run = mkdir -p "$HOME/.local/opt" "$HOME/.local/bin"
run = tar -xzf "$tmp/dbeaver.tar.gz" -C "$HOME/.local/opt"
run = ln -sf ../opt/dbeaver/dbeaver "$HOME/.local/bin/dbeaver"
run = rm -rf "$tmp"
run = test -x "$HOME/.local/bin/dbeaver"

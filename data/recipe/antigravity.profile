# Antigravity CLI requires glibc (the binary exits on musl/Alpine), so this
# uses the minimal Debian CLI userland (no GUI packages). Google's installer
# detects glibc, verifies the SHA-512 from the linux_<arch> manifest, and drops
# the native `agy` binary in ~/.local/bin. It also runs `agy install`, which
# only writes the profile's private config.
[recipe]
shared = no
tool = .local/bin
description = Antigravity CLI AI coding agent (Google)
os = debian-13-cli
needs = curl bash tar

[network]
mode = pasta

[build]
run = curl -fsSL --proto =https --tlsv1.2 -o /tmp/antigravity-install.sh https://antigravity.google/cli/install.sh
run = HOME="$HOME" bash /tmp/antigravity-install.sh --dir "$HOME/.local/bin"
run = rm -f /tmp/antigravity-install.sh
run = test -x "$HOME/.local/bin/agy"

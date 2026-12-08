# Google's installer picks the linux_<arch>_musl manifest, verifies the SHA-512
# from it, and drops the native `agy` binary in ~/.local/bin. It also runs
# `agy install`, which only writes the profile's private config.
[dep]
description = Antigravity CLI AI coding agent (Google)
os = alpine-3.24-dev
needs = curl bash tar

[network]
mode = pasta

[install]
run = curl -fsSL --proto =https --tlsv1.2 -o /tmp/antigravity-install.sh https://antigravity.google/cli/install.sh
run = HOME="$HOME" bash /tmp/antigravity-install.sh --dir "$HOME/.local/bin"
run = rm -f /tmp/antigravity-install.sh
run = test -x "$HOME/.local/bin/agy"
tool = .local/bin

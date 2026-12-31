# Anthropic's installer detects musl and downloads the linux-x64-musl build.
# It falls back to the uncompressed binary when zstd is absent (the bundle has
# no zstd), and verifies the SHA-256 from the release manifest.
[recipe]
shared = no
tool = .local/bin
description = Claude Code AI coding agent (Anthropic)
os = alpine-3.24-dev
needs = curl bash

[network]
mode = pasta

[build]
run = curl -fsSL --proto =https --tlsv1.2 -o /tmp/claude-install.sh https://claude.ai/install.sh
run = HOME="$HOME" bash /tmp/claude-install.sh stable
run = rm -f /tmp/claude-install.sh
run = test -x "$HOME/.local/bin/claude"

# OpenCode CLI. wssch's harness runs `opencode --standalone` (a private server
# instead of the shared background service); OpenCode 2 still accepts it, so
# track the latest release. Re-check that flag before moving to a new major.
[recipe]
shared = no
tool = .local/bin
description = OpenCode AI coding agent
os = alpine-3.24-dev
needs = curl tar

[network]
mode = pasta

[build]
run = case "$(uname -m)" in x86_64) a=x64 ;; aarch64) a=arm64 ;; *) echo "opencode: unsupported arch $(uname -m)" >&2; exit 6 ;; esac
run = ver=$(curl -fsSL --proto =https --tlsv1.2 https://api.github.com/repos/anomalyco/opencode/releases/latest | sed -n 's/.*"tag_name": *"\([^"]*\)".*/\1/p')
run = test -n "$ver"
run = mkdir -p "$HOME/.local/bin"
run = curl -fsSL --proto =https --tlsv1.2 -o /tmp/opencode.tar.gz "https://github.com/anomalyco/opencode/releases/download/$ver/opencode-linux-${a}-musl.tar.gz"
run = rm -rf /tmp/opencode && mkdir -p /tmp/opencode
run = tar -xzf /tmp/opencode.tar.gz -C /tmp/opencode
run = cp /tmp/opencode/opencode "$HOME/.local/bin/opencode"
run = chmod 0755 "$HOME/.local/bin/opencode"
run = rm -rf /tmp/opencode /tmp/opencode.tar.gz

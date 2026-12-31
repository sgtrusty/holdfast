[recipe]
shared = no
tool = .local/bin
description = ForgeCode AI coding agent
os = alpine-3.24-dev
needs = curl

[network]
mode = pasta

[build]
run = case "$(uname -m)" in x86_64|aarch64) arch=$(uname -m) ;; *) echo "forge: unsupported arch $(uname -m)" >&2; exit 6 ;; esac
run = ver=$(curl -fsSL --proto =https --tlsv1.2 https://api.github.com/repos/tailcallhq/forgecode/releases/latest | sed -n 's/.*"tag_name": *"\([^"]*\)".*/\1/p')
run = test -n "$ver"
run = mkdir -p "$HOME/.local/bin"
run = curl -fsSL --proto =https --tlsv1.2 -o "$HOME/.local/bin/forge" "https://github.com/tailcallhq/forgecode/releases/download/$ver/forge-${arch}-unknown-linux-musl"
run = chmod 0755 "$HOME/.local/bin/forge"

[recipe]
shared = no
tool = .local/bin
description = Crush AI coding agent (Charm)
os = alpine-3.24-dev
needs = curl tar

[network]
mode = pasta

[build]
run = case "$(uname -m)" in x86_64) a=x86_64 ;; aarch64) a=arm64 ;; *) echo "crush: unsupported arch $(uname -m)" >&2; exit 6 ;; esac
run = ver=$(curl -fsSL --proto =https --tlsv1.2 https://api.github.com/repos/charmbracelet/crush/releases/latest | sed -n 's/.*"tag_name": *"\([^"]*\)".*/\1/p')
run = test -n "$ver"
run = mkdir -p "$HOME/.local/bin"
run = curl -fsSL --proto =https --tlsv1.2 -o /tmp/crush.tar.gz "https://github.com/charmbracelet/crush/releases/download/$ver/crush_${ver#v}_Linux_${a}.tar.gz"
run = rm -rf /tmp/crush && mkdir -p /tmp/crush
run = tar -xzf /tmp/crush.tar.gz --strip-components=1 -C /tmp/crush
run = cp /tmp/crush/crush "$HOME/.local/bin/crush"
run = chmod 0755 "$HOME/.local/bin/crush"
run = rm -rf /tmp/crush /tmp/crush.tar.gz

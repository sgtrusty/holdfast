[recipe]
shared = no
tool = .local/bin
description = Kilo Code AI coding agent
os = alpine-3.24-dev
needs = curl tar

[network]
mode = pasta

[build]
run = case "$(uname -m)" in x86_64) a=x64 ;; aarch64) a=arm64 ;; *) echo "kilo: unsupported arch $(uname -m)" >&2; exit 6 ;; esac
run = ver=$(curl -fsSL --proto =https --tlsv1.2 https://api.github.com/repos/Kilo-Org/kilocode/releases/latest | sed -n 's/.*"tag_name": *"\([^"]*\)".*/\1/p')
run = test -n "$ver"
run = mkdir -p "$HOME/.local/bin"
run = base="https://github.com/Kilo-Org/kilocode/releases/download/$ver"
run = if ! curl -fsSL --proto =https --tlsv1.2 -o /tmp/kilo.tar.gz "$base/kilo-linux-${a}-musl.tar.gz"; then
run =   if [ "$a" = x64 ]; then curl -fsSL --proto =https --tlsv1.2 -o /tmp/kilo.tar.gz "$base/kilo-linux-x64-baseline-musl.tar.gz"; else echo "kilo: no musl asset for $a" >&2; exit 7; fi
run = fi
run = rm -rf /tmp/kilo && mkdir -p /tmp/kilo
run = tar -xzf /tmp/kilo.tar.gz -C /tmp/kilo
run = cp /tmp/kilo/kilo "$HOME/.local/bin/kilo"
run = chmod 0755 "$HOME/.local/bin/kilo"
run = rm -rf /tmp/kilo /tmp/kilo.tar.gz
